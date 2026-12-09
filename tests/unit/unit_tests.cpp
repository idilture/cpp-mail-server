#include <sys/socket.h>
#include <unistd.h>

#include <fstream>
#include <thread>

#include "mail/base64.hpp"
#include "mail/config.hpp"
#include "mail/message.hpp"
#include "mail/net.hpp"
#include "mail/protocols.hpp"
#include "mail/sha256.hpp"
#include "mail/spam_filter.hpp"
#include "mail/storage.hpp"
#include "mail/strings.hpp"
#include "mail/tls.hpp"
#include "test_support.hpp"

using namespace mail;

namespace {
std::string allBytes() {
    std::string s;
    for (int i = 0; i < 256; ++i) s += static_cast<char>(i);
    return s;
}

std::string deterministicBytes(size_t n, unsigned seed) {
    std::string s(n, '\0');
    unsigned x = seed;
    for (size_t i = 0; i < n; ++i) {
        x = x * 1103515245u + 12345u;
        s[i] = static_cast<char>((x >> 16) & 0xFF);
    }
    return s;
}

}

TEST(base64_rfc4648_vectors) {
    CHECK_EQ(encodeBase64(""), std::string(""));
    CHECK_EQ(encodeBase64("f"), std::string("Zg=="));
    CHECK_EQ(encodeBase64("fo"), std::string("Zm8="));
    CHECK_EQ(encodeBase64("foo"), std::string("Zm9v"));
    CHECK_EQ(encodeBase64("foob"), std::string("Zm9vYg=="));
    CHECK_EQ(encodeBase64("fooba"), std::string("Zm9vYmE="));
    CHECK_EQ(encodeBase64("foobar"), std::string("Zm9vYmFy"));
}

TEST(base64_round_trip_binary_all_lengths) {
    for (size_t n = 0; n <= 300; ++n) {
        std::string data = deterministicBytes(n, static_cast<unsigned>(n) + 7);
        std::string decoded;
        CHECK(decodeBase64(encodeBase64(data), decoded));
        CHECK(decoded == data);
        CHECK(decodeBase64(encodeBase64Lines(data, 76), decoded));
        CHECK(decoded == data);
    }
    std::string decoded;
    CHECK(decodeBase64(encodeBase64(allBytes()), decoded));
    CHECK(decoded == allBytes());
}

TEST(base64_rejects_invalid_input) {
    std::string out;
    CHECK(!decodeBase64("Zg=", out));
    CHECK(!decodeBase64("Zg==Zg==", out));
    CHECK(!decodeBase64("Z===", out));
    CHECK(!decodeBase64("Zm9v!A==", out));
    CHECK(!decodeBase64("Zm=v", out));
    CHECK(decodeBase64(" Zm9v\r\nYmFy ", out));
    CHECK_EQ(out, std::string("foobar"));
}

TEST(base64_expansion_is_about_one_third) {
    std::string data(300000, 'x');
    double ratio = static_cast<double>(encodeBase64(data).size()) / data.size();
    CHECK(ratio > 1.33 && ratio < 1.34);
}

TEST(mime_round_trip_with_binary_and_empty_attachments) {
    OutgoingMessage m;
    m.from = "test@mail.local";
    m.to = {"test1@mail.local", "test2@mail.local"};
    m.subject = "Report";
    m.body = "Line one\nLine two\n.starts with a dot\n--looks like a boundary";
    m.attachments.push_back({"data.bin", "application/octet-stream", allBytes()});
    m.attachments.push_back({"empty.txt", "text/plain", ""});
    m.attachments.push_back({"one.bin", "application/octet-stream", std::string(1, '\0')});
    m.attachments.push_back({"two.bin", "application/octet-stream", "ab"});
    std::string raw = composeMessage(m);

    ParsedMessage p;
    std::string error;
    CHECK(parseMessage(raw, p, error));
    CHECK_EQ(p.header("from"), std::string("test@mail.local"));
    CHECK_EQ(p.header("SUBJECT"), std::string("Report"));
    CHECK_EQ(p.body, normalizeLineEndings(m.body));
    CHECK_EQ(p.attachments.size(), static_cast<size_t>(4));
    for (size_t i = 0; i < 4; ++i) {
        CHECK_EQ(p.attachments[i].filename, m.attachments[i].filename);
        CHECK(p.attachments[i].data == m.attachments[i].data);
    }
    CHECK_EQ(p.attachments[1].data.size(), static_cast<size_t>(0));
}

TEST(mime_plain_message_and_folded_header) {
    std::string raw = "From: test <test@mail.local>\r\nSubject: a long\r\n  folded subject\r\n\r\nHello\r\nWorld\r\n";
    ParsedMessage p;
    std::string error;
    CHECK(parseMessage(raw, p, error));
    CHECK_EQ(p.header("Subject"), std::string("a long folded subject"));
    CHECK_EQ(extractAddress(p.header("From")), std::string("test@mail.local"));
    CHECK_EQ(p.body, std::string("Hello\r\nWorld"));
}

TEST(mime_validation_errors) {
    ParsedMessage p;
    std::string error;
    CHECK(!parseMessage("", p, error));
    CHECK(!parseMessage("this is not a header\r\n\r\nbody\r\n", p, error));
    CHECK_CONTAINS(error, "malformed header");
    CHECK(!parseMessage("From: a@b.c\r\nContent-Type: multipart/mixed\r\n\r\nx\r\n", p, error));
    CHECK_CONTAINS(error, "boundary");
    CHECK(!parseMessage("From: a@b.c\r\nContent-Type: multipart/mixed; boundary=\"XX\"\r\n\r\n--XX\r\n"
                        "Content-Type: text/plain\r\n\r\nhi\r\n",
                        p, error));
    CHECK_CONTAINS(error, "closing boundary");
    CHECK(!parseMessage("From: a@b.c\r\nContent-Type: multipart/mixed; boundary=XX\r\n\r\n--XX\r\n"
                        "Content-Disposition: attachment; filename=\"a.bin\"\r\nContent-Transfer-Encoding: base64\r\n"
                        "\r\n!!!notbase64\r\n--XX--\r\n",
                        p, error));
    CHECK_CONTAINS(error, "Base64");
}

TEST(header_parameters) {
    CHECK_EQ(headerParameter("multipart/mixed; boundary=\"abc def\"", "boundary"), std::string("abc def"));
    CHECK_EQ(headerParameter("attachment; filename=x.pdf; size=3", "filename"), std::string("x.pdf"));
    CHECK_EQ(headerParameter("text/plain; xname=bad; name=good", "name"), std::string("good"));
}

TEST(dot_stuffing) {
    CHECK_EQ(dotStuff(".a\r\nb\r\n..c\r\n."), std::string("..a\r\nb\r\n...c\r\n..\r\n"));
    CHECK_EQ(dotStuff("no newline"), std::string("no newline\r\n"));
}

TEST(spam_threshold_below_equal_above) {
    SpamConfig c;
    c.keywords = {"free", "prize"};
    c.keywordWeight = 1.0;
    c.linkWeight = 0;
    c.uppercaseWeight = 0;
    c.punctuationWeight = 0;
    c.threshold = 2.0;
    SpamFilter f(c);
    CHECK_EQ(f.calculateScore("free", ""), 1.0);
    CHECK(!f.isSpam("free", ""));
    CHECK_EQ(f.calculateScore("free prize", ""), 2.0);
    CHECK(f.isSpam("free prize", ""));
    CHECK(f.isSpam("free prize", "free"));
}

TEST(spam_keyword_word_boundaries) {
    SpamFilter f;
    CHECK_EQ(f.analyze("Freedom of speech", "").rules[0].points, 0.0);
    CHECK(f.analyze("FREE, free! Free.", "").rules[0].points > 0);
    CHECK_CONTAINS(f.analyze("", "please click   here").summary(), "click here x1");
}

TEST(spam_links_uppercase_punctuation) {
    SpamFilter f;
    SpamResult r = f.analyze("", "see http://a.test and https://b.test or www.c.test");
    CHECK_EQ(r.rules[1].points, 3.0);
    SpamResult upper = f.analyze("THIS IS AN AMAZING OPPORTUNITY FOR YOU", "");
    CHECK(upper.rules[2].points > 3.9);
    SpamResult shortUpper = f.analyze("OK TEST1", "");
    CHECK_EQ(shortUpper.rules[2].points, 0.0);
    SpamResult punct = f.analyze("Really?? Yes!!!", "");
    CHECK_EQ(punct.rules[3].points, 0.5 * 4);
}

TEST(spam_empty_text_scores_zero) {
    SpamFilter f;
    SpamResult r = f.analyze("", "");
    CHECK_EQ(r.score, 0.0);
    CHECK(!r.isSpam);
}

TEST(meta_serialization_round_trip) {
    MessageMeta m;
    m.id = 42;
    m.deliveryId = "123.4";
    m.owner = "test1";
    m.folder = "JUNK";
    m.sender = "test@mail.local";
    m.recipients = {"test1@mail.local", "test2@mail.local"};
    m.subject = "multi\nline subject with 7 spaces\nand MAILMETA/1 inside";
    m.isRead = true;
    m.spamScore = 7.25;
    m.isSpam = true;
    m.spamRules = "keywords=3.00 (x)";
    m.size = 999;
    m.attachments = {{"a.bin", "application/octet-stream", 256}, {"b.txt", "text/plain", 0}};
    MessageMeta back;
    std::string error;
    CHECK(parseMeta(serializeMeta(m), back, error));
    CHECK_EQ(back.id, m.id);
    CHECK_EQ(back.subject, m.subject);
    CHECK_EQ(back.folder, m.folder);
    CHECK_EQ(back.recipients.size(), static_cast<size_t>(2));
    CHECK_EQ(back.spamScore, 7.25);
    CHECK(back.isRead && back.isSpam);
    CHECK_EQ(back.attachments.size(), static_cast<size_t>(2));
    CHECK_EQ(back.attachments[0].size, static_cast<uint64_t>(256));
    CHECK_EQ(back.attachments[1].contentType, std::string("text/plain"));
}

TEST(meta_rejects_corrupt_records) {
    MessageMeta m;
    std::string error;
    CHECK(!parseMeta("garbage", m, error));
    CHECK(!parseMeta("MAILMETA/1\nid 5\n12\n", m, error));
    CHECK(!parseMeta("MAILMETA/1\nid x\n1\n", m, error));
    CHECK(!parseMeta("MAILMETA/1\nid 1\n7\nowner 3\ntest1\n", m, error));
    CHECK(!parseMeta("MAILMETA/1\nid 1\n7\nowner 5\n../..\nfolder 5\nINBOX\n", m, error));
}

TEST(mailbox_manager_persists_and_reloads) {
    testing::TempDir dir;
    uint64_t firstId = 0;
    {
        MailboxManager mm(dir.path(), {"test", "test1"});
        std::string error;
        CHECK(mm.load(error));
        MessageMeta m;
        m.owner = "test1";
        m.folder = "INBOX";
        m.subject = "hello";
        m.spamScore = 1.5;
        m.attachments = {{"x.bin", "application/octet-stream", 3}};
        CHECK(mm.storeMessage(m, "From: a@b.c\r\n\r\nbody\r\n", error));
        firstId = m.id;
        MessageMeta m2 = m;
        CHECK(mm.storeMessage(m2, "From: a@b.c\r\n\r\nsecond\r\n", error));
        CHECK(m2.id > m.id);
        CHECK(mm.setRead("test1", m.id, true, error));
        CHECK(mm.moveMessage("test1", m2.id, "JUNK", error));
        CHECK(!mm.moveMessage("test1", m2.id, "JUNK", error));
        CHECK(!mm.moveMessage("test1", m2.id, "ARCHIVE", error));
        CHECK(!mm.moveMessage("test1", m2.id, "TRASH", error, "INBOX"));
        CHECK(!mm.setRead("test", m.id, true, error));
    }

    std::ofstream(dir.path() / "users" / "test1" / "999.eml") << "uncommitted";
    std::ofstream(dir.path() / "users" / "test1" / "998.meta") << "MAILMETA/1\nbroken";
    {
        MailboxManager mm(dir.path(), {"test", "test1"});
        std::string error;
        CHECK(mm.load(error));
        auto inbox = mm.getMessages("test1", "INBOX");
        auto junk = mm.getMessages("test1", "JUNK");
        CHECK_EQ(inbox.size(), static_cast<size_t>(1));
        CHECK_EQ(junk.size(), static_cast<size_t>(1));
        CHECK(inbox[0].isRead);
        CHECK_EQ(inbox[0].spamScore, 1.5);
        CHECK_EQ(inbox[0].attachments.size(), static_cast<size_t>(1));
        MessageMeta meta;
        std::string raw;
        CHECK(mm.readMessage("test1", firstId, meta, raw, error));
        CHECK_EQ(raw, std::string("From: a@b.c\r\n\r\nbody\r\n"));
        MessageMeta m3;
        m3.owner = "test";
        CHECK(mm.storeMessage(m3, "From: a@b.c\r\n\r\nx\r\n", error));
        CHECK(m3.id > junk[0].id);
        size_t moved = 0;
        CHECK(mm.commitDeletions("test1", {firstId, junk[0].id}, moved, error));
        CHECK_EQ(moved, static_cast<size_t>(1));
        CHECK_EQ(mm.status("test1", "TRASH").total, static_cast<size_t>(1));
    }

}

TEST(sha256_known_vectors) {
    CHECK_EQ(sha256Hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(sha256Hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    CHECK_EQ(sha256Hex(std::string(1000000, 'a')),
             std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

TEST(account_store_checks_hashed_and_plain_passwords) {
    testing::TempDir dir;
    std::string line = makeAccountLine("Test", "secret42");
    CHECK_CONTAINS(line, "test:sha256:");
    CHECK(line.find("secret42") == std::string::npos);
    std::ofstream(dir.path() / "accounts.conf") << "# test\n" << line << "\ntest1:test1\n";

    AccountStore store;
    std::string error;
    CHECK(store.load((dir.path() / "accounts.conf").string(), error));
    CHECK(store.authenticate("test", "secret42"));
    CHECK(store.authenticate("TEST", "secret42"));
    CHECK(!store.authenticate("test", "wrongpass"));
    CHECK(store.authenticate("test1", "test1"));
    CHECK(!store.authenticate("test2", "test1"));
    CHECK_EQ(store.plainTextCount(), static_cast<size_t>(1));

    std::ofstream(dir.path() / "bad.conf") << "test:sha256:salt:tooshort\n";
    AccountStore bad;
    CHECK(!bad.load((dir.path() / "bad.conf").string(), error));
    CHECK_CONTAINS(error, "sha256");
}

TEST(message_ids_are_reserved_in_blocks) {
    testing::TempDir dir;
    auto nextIdFile = [&] {
        std::ifstream in(dir.path() / "next_id");
        uint64_t v = 0;
        in >> v;
        return v;
    };
    uint64_t lastId = 0;
    {
        MailboxManager mm(dir.path(), {"test1"});
        std::string error;
        CHECK(mm.load(error));
        for (int i = 0; i < 3; ++i) {
            MessageMeta m;
            m.owner = "test1";
            CHECK(mm.storeMessage(m, "From: a@b.c\r\n\r\nx\r\n", error));
            CHECK_EQ(m.id, static_cast<uint64_t>(i + 1));
            lastId = m.id;
        }
        CHECK_EQ(nextIdFile(), static_cast<uint64_t>(65));
    }
    MailboxManager mm(dir.path(), {"test1"});
    std::string error;
    CHECK(mm.load(error));
    MessageMeta m;
    m.owner = "test1";
    CHECK(mm.storeMessage(m, "From: a@b.c\r\n\r\ny\r\n", error));
    CHECK(m.id > lastId);
    CHECK_EQ(m.id, static_cast<uint64_t>(65));
    CHECK_EQ(nextIdFile(), static_cast<uint64_t>(129));
}

TEST(line_reader_handles_split_and_coalesced_input) {
    int sv[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    Socket a(sv[0]), b(sv[1]);
    std::thread writer([&] {
        const std::string parts[] = {"HE", "LO x", "\r", "\nMAIL FROM:<a@b.c>\r\nRCPT TO:<d@e.f>\r\nLF only\n",
                                     "partial line without end"};
        for (const std::string& p : parts) {
            sendAll(b.fd(), p);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        b.shutdownBoth();
    });
    LineReader reader(a.fd(), 100);
    std::string line;
    CHECK(reader.readLine(line) == ReadStatus::Ok);
    CHECK_EQ(line, std::string("HELO x"));
    CHECK(reader.readLine(line) == ReadStatus::Ok);
    CHECK_EQ(line, std::string("MAIL FROM:<a@b.c>"));
    CHECK(reader.readLine(line) == ReadStatus::Ok);
    CHECK_EQ(line, std::string("RCPT TO:<d@e.f>"));
    CHECK(reader.readLine(line) == ReadStatus::Ok);
    CHECK_EQ(line, std::string("LF only"));
    CHECK(reader.readLine(line) == ReadStatus::Closed);
    writer.join();
}

TEST(line_reader_bounds_line_length) {
    int sv[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    Socket a(sv[0]), b(sv[1]);
    std::thread writer([&] { sendAll(b.fd(), std::string(5000, 'A')); });
    LineReader reader(a.fd(), 1000);
    std::string line;
    CHECK(reader.readLine(line) == ReadStatus::TooLong);
    writer.join();
}

TEST(imap_sequence_sets) {
    std::vector<size_t> out;
    CHECK(parseSequenceSet("2", 5, out) && out == std::vector<size_t>({2}));
    CHECK(parseSequenceSet("2:4", 5, out) && out == std::vector<size_t>({2, 3, 4}));
    CHECK(parseSequenceSet("4:2", 5, out) && out == std::vector<size_t>({2, 3, 4}));
    CHECK(parseSequenceSet("3:*", 5, out) && out == std::vector<size_t>({3, 4, 5}));
    CHECK(parseSequenceSet("1,5,2:3,*", 5, out) && out == std::vector<size_t>({1, 2, 3, 5}));
    CHECK(!parseSequenceSet("0", 5, out));
    CHECK(!parseSequenceSet("6", 5, out));
    CHECK(!parseSequenceSet("1", 0, out));
    CHECK(!parseSequenceSet("a:b", 5, out));
}

TEST(imap_tokenizer) {
    std::vector<std::string> t;
    std::string error;
    CHECK(tokenizeImap("A1 LOGIN \"test1\" \"pa ss\\\"w\"", t, error));
    CHECK_EQ(t.size(), static_cast<size_t>(4));
    CHECK_EQ(t[3], std::string("pa ss\"w"));
    CHECK(tokenizeImap("A2 STORE 1:3 +FLAGS (\\Seen)", t, error));
    CHECK_EQ(t[4], std::string("(\\Seen)"));
    CHECK(!tokenizeImap("A3 LOGIN \"unterminated", t, error));
    CHECK(!tokenizeImap("A4 STORE 1 +FLAGS (\\Seen", t, error));
}

TEST(usernames_addresses_and_filenames_are_sanitised) {
    CHECK(isValidUsername("test"));
    CHECK(!isValidUsername("../test1"));
    CHECK(!isValidUsername("Test1"));
    CHECK(!isValidUsername(""));
    CHECK(isValidAddress("test@mail.local"));
    CHECK(!isValidAddress("test@@mail.local"));
    CHECK(!isValidAddress("test@mail..local"));
    CHECK(!isValidAddress("a b@mail.local"));
    CHECK_EQ(sanitizeFilename("../../etc/passwd"), std::string("passwd"));
    CHECK_EQ(sanitizeFilename("C:\\temp\\report final.pdf"), std::string("report_final.pdf"));
    CHECK_EQ(sanitizeFilename(".."), std::string("attachment.bin"));
    CHECK(!isValidFolder("../INBOX"));
    CHECK_EQ(normalizeFolder(" junk "), std::string("JUNK"));
}

int main(int argc, char** argv) { return testing::runAll(argc, argv); }

TEST(tls_certificate_is_created_and_loaded) {
    testing::TempDir dir;
    std::string cert = (dir.path() / "tls" / "server.crt").string();
    std::string key = (dir.path() / "tls" / "server.key").string();
    std::string error;
    CHECK(createSelfSignedCertificate(cert, key, "mail.local", error));
    CHECK_EQ(static_cast<int>(std::filesystem::status(key).permissions() & std::filesystem::perms::all),
             static_cast<int>(std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
    CHECK(TlsContext::forServer(cert, key, error) != nullptr);
    CHECK(TlsContext::forClient(cert, error) != nullptr);

    std::string otherCert = (dir.path() / "b.crt").string();
    std::string otherKey = (dir.path() / "b.key").string();
    CHECK(createSelfSignedCertificate(otherCert, otherKey, "other", error));
    CHECK(TlsContext::forServer(cert, otherKey, error) == nullptr);
    CHECK_CONTAINS(error, "mismatch");
    CHECK(TlsContext::forServer((dir.path() / "missing.crt").string(), key, error) == nullptr);
}

#include <sys/socket.h>
#include <unistd.h>

#include <thread>

#include "mail/base64.hpp"
#include "mail/message.hpp"
#include "mail/net.hpp"
#include "mail/spam_filter.hpp"
#include "mail/strings.hpp"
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
}

int main(int argc, char** argv) { return testing::runAll(argc, argv); }

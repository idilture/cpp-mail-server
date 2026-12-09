#include <atomic>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include "mail/client.hpp"
#include "mail/logger.hpp"
#include "mail/message.hpp"
#include "mail/server.hpp"
#include "mail/strings.hpp"
#include "mail/tls.hpp"
#include "test_support.hpp"

using namespace mail;

namespace {
const char* kHost = "127.0.0.1";

enum class Tls { Off, On, Required };

const testing::TempDir& certDir() {
    static testing::TempDir dir;
    static bool created = [] {
        std::string error;
        if (!createSelfSignedCertificate((dir.path() / "server.crt").string(), (dir.path() / "server.key").string(),
                                         "mail.local", error))
            testing::fail(__FILE__, __LINE__, "certificate: " + error);
        return true;
    }();
    (void)created;
    return dir;
}

std::string caFile() { return (certDir().path() / "server.crt").string(); }

class TestServer {
public:
    explicit TestServer(size_t maxMessageBytes = 8 * 1024 * 1024, size_t maxConnections = 64, Tls tls = Tls::On) {
        std::ofstream(dir_.path() / "accounts.conf") << makeAccountLine("test", "test") << "\n"
                                                     << makeAccountLine("test1", "test1") << "\n"
                                                     << makeAccountLine("test2", "test2") << "\n";
        config_.bindAddress = kHost;
        config_.smtpPort = config_.pop3Port = config_.imapPort = 0;
        config_.dataDir = (dir_.path() / "data").string();
        config_.accountsFile = (dir_.path() / "accounts.conf").string();
        config_.maxMessageBytes = maxMessageBytes;
        config_.maxConnections = maxConnections;
        config_.idleTimeoutSeconds = 30;
        if (tls != Tls::Off) {
            config_.tlsCertFile = (certDir().path() / "server.crt").string();
            config_.tlsKeyFile = (certDir().path() / "server.key").string();
        }
        config_.requireTls = tls == Tls::Required;
        start();
    }
    void start() {
        server_ = std::make_unique<MailServer>(config_);
        std::string error;
        if (!server_->start(error)) testing::fail(__FILE__, __LINE__, "server start failed: " + error);
    }
    void restart() {
        server_->stop();
        server_.reset();
        start();
    }
    uint16_t smtp() const { return server_->port(Protocol::SMTP); }
    uint16_t pop3() const { return server_->port(Protocol::POP3); }
    uint16_t imap() const { return server_->port(Protocol::IMAP); }
    MailServer& server() { return *server_; }

private:
    testing::TempDir dir_;
    ServerConfig config_;
    std::unique_ptr<MailServer> server_;
};

SmtpReply send(TestServer& ts, const std::string& from, const std::vector<std::string>& to, const std::string& subject,
               const std::string& body, const std::vector<Attachment>& attachments = {}) {
    OutgoingMessage m;
    m.from = from;
    m.to = to;
    m.subject = subject;
    m.body = body;
    m.attachments = attachments;
    SmtpClient c;
    std::string error;
    if (!c.connect(kHost, ts.smtp(), error)) testing::fail(__FILE__, __LINE__, "smtp connect: " + error);
    c.hello("test.local");
    SmtpReply r = c.sendMail(from, to, composeMessage(m));
    c.quit();
    return r;
}

ImapClient imapLogin(TestServer& ts, const std::string& user, const std::string& pass) {
    ImapClient c;
    std::string error;
    if (!c.connect(kHost, ts.imap(), error)) testing::fail(__FILE__, __LINE__, "imap connect: " + error);
    if (!c.login(user, pass).ok()) testing::fail(__FILE__, __LINE__, "imap login failed for " + user);
    return c;
}

size_t folderCount(TestServer& ts, const std::string& user, const std::string& folder) {
    return ts.server().mailboxes().getMessages(user, folder).size();
}

struct RawConn {
    Socket sock;
    std::unique_ptr<LineReader> reader;
    RawConn(uint16_t port) {
        std::string error;
        sock = connectTo(kHost, port, error, 10);
        if (!sock.valid()) testing::fail(__FILE__, __LINE__, error);
        reader = std::make_unique<LineReader>(sock.fd(), 1 << 20);
    }
    void sendBytes(const std::string& s) { sendAll(sock.fd(), s); }
    std::string line() {
        std::string l;
        ReadStatus st = reader->readLine(l);
        return st == ReadStatus::Ok ? l : std::string("<") + toString(st) + ">";
    }
};

std::string binaryPayload(size_t n) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>((i * 131 + 7) & 0xFF);
    return s;
}

}

TEST(smtp_valid_delivery_creates_inbox_and_sent_copies) {
    TestServer ts;
    SmtpReply r = send(ts, "test@mail.local", {"test1@mail.local", "test2@mail.local"}, "Hello", "Meeting at 10.");
    CHECK_EQ(r.code, 250);
    CHECK_CONTAINS(r.text, "-> INBOX");
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test2", "INBOX"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test", "SENT"), static_cast<size_t>(1));
    auto test1 = ts.server().mailboxes().getMessages("test1", "INBOX")[0];
    auto sent = ts.server().mailboxes().getMessages("test", "SENT")[0];
    CHECK_EQ(test1.deliveryId, sent.deliveryId);
    CHECK(test1.id != sent.id);
    CHECK(!test1.isRead && sent.isRead);
}

TEST(smtp_external_sender_gets_no_sent_copy) {
    TestServer ts;
    CHECK_EQ(send(ts, "news@external.test", {"test1@mail.local"}, "Weekly notes", "Hello test1").code, 250);
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test", "SENT"), static_cast<size_t>(0));
}

TEST(smtp_invalid_command_sequences_and_syntax) {
    TestServer ts;
    RawConn c(ts.smtp());
    CHECK_CONTAINS(c.line(), "220");
    c.sendBytes("MAIL FROM:<test@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("DATA\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("HELO\r\n");
    CHECK_CONTAINS(c.line(), "501");
    c.sendBytes("HELO client.test\r\n");
    CHECK_CONTAINS(c.line(), "250");
    c.sendBytes("RCPT TO:<test1@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("DATA\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("MAIL FROM:not-an-address\r\n");
    CHECK_CONTAINS(c.line(), "501");
    c.sendBytes("MAIL TO:<test@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "501");
    c.sendBytes("MAIL FROM:<test@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "250");
    c.sendBytes("MAIL FROM:<test@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("DATA\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("RCPT TO:<nobody@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "550");
    c.sendBytes("RCPT TO:<test1@elsewhere.test>\r\n");
    CHECK_CONTAINS(c.line(), "550");
    c.sendBytes("RSET\r\n");
    CHECK_CONTAINS(c.line(), "250");
    c.sendBytes("RCPT TO:<test1@mail.local>\r\n");
    CHECK_CONTAINS(c.line(), "503");
    c.sendBytes("FOO bar\r\n");
    CHECK_CONTAINS(c.line(), "500");
    c.sendBytes("VRFY test1\r\n");
    CHECK_CONTAINS(c.line(), "502");
    c.sendBytes("QUIT\r\n");
    CHECK_CONTAINS(c.line(), "221");
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(0));
}

TEST(smtp_validation_rejects_malformed_messages) {
    TestServer ts;
    SmtpClient c;
    std::string error;
    CHECK(c.connect(kHost, ts.smtp(), error));
    c.hello("t");
    SmtpReply r = c.sendMail("test@mail.local", {"test1@mail.local"}, "Subject: no from header\r\n\r\nbody\r\n");
    CHECK_EQ(r.code, 554);
    CHECK_CONTAINS(r.text, "From");
    r = c.sendMail("test@mail.local", {"test1@mail.local"}, "just text without headers\r\n");
    CHECK_EQ(r.code, 554);
    r = c.sendMail("test@mail.local", {"test1@mail.local"},
                   "From: test@mail.local\r\nContent-Type: multipart/mixed; boundary=B\r\n\r\n--B\r\n"
                   "Content-Disposition: attachment; filename=x\r\nContent-Transfer-Encoding: base64\r\n\r\n@@@@\r\n--B--\r\n");
    CHECK_EQ(r.code, 554);
    CHECK_CONTAINS(r.text, "Base64");

    r = c.sendMail("test@mail.local", {"test1@mail.local"}, "From: test@mail.local\r\nSubject: ok\r\n\r\nfine\r\n");
    CHECK_EQ(r.code, 250);
    c.quit();
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
}

TEST(smtp_oversize_message_rejected_and_session_recovers) {
    TestServer ts(4096);
    SmtpClient c;
    std::string error;
    CHECK(c.connect(kHost, ts.smtp(), error));
    c.hello("t");
    std::string big = "From: test@mail.local\r\nSubject: big\r\n\r\n";
    for (int i = 0; i < 200; ++i) big += std::string(70, 'x') + "\r\n";
    SmtpReply r = c.sendMail("test@mail.local", {"test1@mail.local"}, big);
    CHECK_EQ(r.code, 552);
    r = c.sendMail("test@mail.local", {"test1@mail.local"}, "From: test@mail.local\r\nSubject: small\r\n\r\nok\r\n");
    CHECK_EQ(r.code, 250);
    c.quit();
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
}

TEST(tcp_framing_split_coalesced_and_dot_stuffing) {
    TestServer ts;
    RawConn c(ts.smtp());
    CHECK_CONTAINS(c.line(), "220");

    for (char ch : std::string("HELO slow.client\r\n")) {
        c.sendBytes(std::string(1, ch));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK_CONTAINS(c.line(), "250");

    c.sendBytes("MAIL FROM:<test@mail.local>\r\nRCPT TO:<test1@mail.local>\r\nDATA\r\n");
    CHECK_CONTAINS(c.line(), "250");
    CHECK_CONTAINS(c.line(), "250");
    CHECK_CONTAINS(c.line(), "354");

    c.sendBytes("From: test@mail.local\r\nSubject: dots\r\n\r\n..hidden line\r\n...\r\nend\r\n.\r\n");
    CHECK_CONTAINS(c.line(), "250");
    c.sendBytes("QUIT\r\n");
    CHECK_CONTAINS(c.line(), "221");
    auto msgs = ts.server().mailboxes().getMessages("test1", "INBOX");
    CHECK_EQ(msgs.size(), static_cast<size_t>(1));
    MessageMeta meta;
    std::string raw, error;
    CHECK(ts.server().mailboxes().readMessage("test1", msgs[0].id, meta, raw, error));
    CHECK_CONTAINS(raw, "\r\n.hidden line\r\n..\r\nend\r\n");
}

TEST(overlong_line_closes_connection) {
    TestServer ts;
    RawConn c(ts.smtp());
    CHECK_CONTAINS(c.line(), "220");
    c.sendBytes(std::string(20000, 'A') + "\r\n");
    CHECK_CONTAINS(c.line(), "500");

    std::string after = c.line();
    CHECK(after == "<connection closed>" || after == "<socket error>");
}

TEST(client_disconnect_during_data_stores_nothing) {
    TestServer ts;
    {
        RawConn c(ts.smtp());
        c.line();
        c.sendBytes("HELO x\r\nMAIL FROM:<test@mail.local>\r\nRCPT TO:<test1@mail.local>\r\nDATA\r\n");
        c.line(); c.line(); c.line(); c.line();
        c.sendBytes("From: test@mail.local\r\nSubject: cut\r\n\r\npartial");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(0));
    CHECK_EQ(folderCount(ts, "test", "SENT"), static_cast<size_t>(0));
}

TEST(pop3_authentication) {
    TestServer ts;
    Pop3Client c;
    std::string error;
    CHECK(c.connect(kHost, ts.pop3(), error));
    CHECK(!c.stat().ok);
    CHECK(!c.command("PASS test1").ok);
    CHECK(!c.login("test1", "wrong").ok);
    CHECK(!c.login("../etc", "x").ok);
    CHECK(c.login("test1", "test1").ok);
    CHECK(c.stat().ok);
    CHECK(c.quit().ok);
}

TEST(pop3_list_and_retrieve_marks_read) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "First", "one");
    send(ts, "test@mail.local", {"test1@mail.local"}, "Second", ".leading dot line\nsecond");
    Pop3Client c;
    std::string error;
    CHECK(c.connect(kHost, ts.pop3(), error));
    CHECK(c.login("test1", "test1").ok);
    auto items = c.list();
    CHECK_EQ(items.size(), static_cast<size_t>(2));
    Pop3Reply r = c.retrieve(2);
    CHECK(r.ok);
    ParsedMessage p;
    CHECK(parseMessage(r.data, p, error));
    CHECK_EQ(p.header("Subject"), std::string("Second"));
    CHECK_CONTAINS(p.body, ".leading dot line");
    CHECK_EQ(r.data.size(), static_cast<size_t>(items[1].second));
    CHECK(!c.retrieve(3).ok);
    CHECK(!c.command("RETR abc").ok);
    c.quit();
    auto inbox = ts.server().mailboxes().getMessages("test1", "INBOX");
    CHECK(!inbox[0].isRead && inbox[1].isRead);
}

TEST(pop3_dele_then_quit_moves_to_trash_visible_via_imap) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "Keep", "k");
    send(ts, "test@mail.local", {"test1@mail.local"}, "Delete me", "d");
    Pop3Client p;
    std::string error;
    CHECK(p.connect(kHost, ts.pop3(), error));
    CHECK(p.login("test1", "test1").ok);
    CHECK(p.dele(2).ok);
    CHECK(!p.dele(2).ok);
    CHECK(!p.retrieve(2).ok);
    CHECK_EQ(p.list().size(), static_cast<size_t>(1));

    CHECK_EQ(folderCount(ts, "test1", "TRASH"), static_cast<size_t>(0));
    Pop3Reply q = p.quit();
    CHECK(q.ok);
    CHECK_CONTAINS(q.text, "1 message(s) moved to TRASH");

    ImapClient imap = imapLogin(ts, "test1", "test1");
    size_t exists = 0;
    CHECK(imap.select("TRASH", &exists).ok());
    CHECK_EQ(exists, static_cast<size_t>(1));
    auto s = imap.summaries();
    CHECK_EQ(s.size(), static_cast<size_t>(1));
    CHECK_EQ(s[0].subject, std::string("Delete me"));
    CHECK(imap.select("INBOX", &exists).ok());
    CHECK_EQ(exists, static_cast<size_t>(1));
    imap.logout();
}

TEST(pop3_dele_then_rset_or_disconnect_keeps_messages) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "A", "a");
    {
        Pop3Client p;
        std::string error;
        CHECK(p.connect(kHost, ts.pop3(), error));
        CHECK(p.login("test1", "test1").ok);
        CHECK(p.dele(1).ok);
        CHECK(p.rset().ok);
        CHECK_EQ(p.list().size(), static_cast<size_t>(1));
        CHECK(p.quit().ok);
    }
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
    {
        Pop3Client p;
        std::string error;
        CHECK(p.connect(kHost, ts.pop3(), error));
        CHECK(p.login("test1", "test1").ok);
        CHECK(p.dele(1).ok);
        p.abort();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test1", "TRASH"), static_cast<size_t>(0));
}

TEST(pop3_server_shutdown_before_quit_discards_marks) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "A", "a");
    Pop3Client p;
    std::string error;
    CHECK(p.connect(kHost, ts.pop3(), error));
    CHECK(p.login("test1", "test1").ok);
    CHECK(p.dele(1).ok);
    ts.restart();
    CHECK(!p.quit().ok);
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
}

TEST(pop3_retr_after_imap_move_reports_error) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "A", "a");
    Pop3Client p;
    std::string error;
    CHECK(p.connect(kHost, ts.pop3(), error));
    CHECK(p.login("test1", "test1").ok);
    ImapClient imap = imapLogin(ts, "test1", "test1");
    CHECK(imap.select("INBOX").ok());
    CHECK(imap.command("MOVE 1 JUNK").ok());
    Pop3Reply r = p.retrieve(1);
    CHECK(!r.ok);
    CHECK_CONTAINS(r.text, "no longer in INBOX");
    CHECK(p.dele(1).ok);
    CHECK(p.quit().ok);
    CHECK_EQ(folderCount(ts, "test1", "JUNK"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test1", "TRASH"), static_cast<size_t>(0));
    imap.logout();
}

TEST(imap_login_list_select_fetch_store_move) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "One", "first");
    send(ts, "test@mail.local", {"test1@mail.local"}, "Two", "second");
    ImapClient c;
    std::string error;
    CHECK(c.connect(kHost, ts.imap(), error));
    CHECK_EQ(c.command("SELECT INBOX").status, std::string("BAD"));
    CHECK_EQ(c.login("test1", "nope").status, std::string("NO"));
    CHECK(c.login("test1", "test1").ok());
    CHECK_EQ(c.command("FETCH 1 SUMMARY").status, std::string("BAD"));

    ImapResponse list = c.command("LIST \"\" \"*\"");
    CHECK(list.ok());
    CHECK_EQ(list.untagged.size(), static_cast<size_t>(4));

    CHECK_EQ(c.command("SELECT ARCHIVE").status, std::string("NO"));
    size_t exists = 0;
    CHECK(c.select("inbox", &exists).ok());
    CHECK_EQ(exists, static_cast<size_t>(2));
    auto s = c.summaries();
    CHECK_EQ(s.size(), static_cast<size_t>(2));
    CHECK_EQ(s[0].subject, std::string("One"));
    CHECK(!s[0].seen);

    CHECK(c.command("STORE 1 +FLAGS (\\Seen)").ok());
    CHECK(c.summaries("1")[0].seen);
    CHECK(c.command("STORE 1 -FLAGS (\\Seen)").ok());
    CHECK(!c.summaries("1")[0].seen);
    CHECK_EQ(c.command("STORE 1 +FLAGS (\\Flagged)").status, std::string("BAD"));
    CHECK_EQ(c.command("FETCH 9 SUMMARY").status, std::string("BAD"));

    std::string raw;
    CHECK(c.fetchBody(2, raw));
    CHECK_CONTAINS(raw, "Subject: Two");
    CHECK(c.summaries("2")[0].seen);

    ImapResponse mv = c.command("MOVE 1 JUNK");
    CHECK(mv.ok());
    CHECK_EQ(mv.untagged[0], std::string("1 EXPUNGE"));
    CHECK_EQ(c.command("MOVE 1 INBOX").status, std::string("NO"));
    ImapResponse st = c.command("STATUS JUNK");
    CHECK_CONTAINS(st.untagged[0], "MESSAGES 1");
    CHECK(c.select("INBOX", &exists).ok());
    CHECK_EQ(exists, static_cast<size_t>(1));
    CHECK(c.logout().ok());
}

TEST(imap_search_by_flag_sender_and_subject) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "Lunch plans", "see you");
    send(ts, "test2@mail.local", {"test1@mail.local"}, "Project report", "attached");
    send(ts, "test@mail.local", {"test1@mail.local"}, "Project meeting", "tomorrow");
    ImapClient c = imapLogin(ts, "test1", "test1");
    CHECK_EQ(c.command("SEARCH ALL").status, std::string("BAD"));
    CHECK(c.select("INBOX").ok());

    CHECK(c.search("ALL") == std::vector<size_t>({1, 2, 3}));
    CHECK(c.search("FROM test@mail.local") == std::vector<size_t>({1, 3}));
    CHECK(c.search("SUBJECT \"project\"") == std::vector<size_t>({2, 3}));
    CHECK(c.search("FROM test@mail.local SUBJECT project") == std::vector<size_t>({3}));
    CHECK(c.search("FROM test2") == std::vector<size_t>({2}));
    CHECK(c.search("SUBJECT holiday").empty());

    CHECK(c.command("STORE 2 +FLAGS (\\Seen)").ok());
    CHECK(c.search("UNSEEN") == std::vector<size_t>({1, 3}));
    CHECK(c.search("SEEN") == std::vector<size_t>({2}));

    CHECK_EQ(c.command("SEARCH FROM").status, std::string("BAD"));
    CHECK_EQ(c.command("SEARCH BODY x").status, std::string("BAD"));
    ImapResponse none = c.command("SEARCH SUBJECT holiday");
    CHECK(none.ok());
    CHECK_EQ(none.untagged[0], std::string("SEARCH"));
    c.logout();
}

static bool hasUpdate(const std::vector<std::string>& updates, const std::string& text) {
    for (const std::string& u : updates)
        if (u.find(text) != std::string::npos) return true;
    return false;
}

TEST(imap_idle_pushes_new_mail_without_polling) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "First", "one");
    ImapClient c = imapLogin(ts, "test1", "test1");
    CHECK_EQ(c.command("IDLE").status, std::string("BAD"));
    CHECK(c.select("INBOX").ok());
    CHECK(c.startIdle());

    std::vector<std::string> updates;
    CHECK(c.waitForUpdates(200, updates));
    CHECK(updates.empty());

    send(ts, "test@mail.local", {"test1@mail.local"}, "Project meeting", "tomorrow");
    CHECK(c.waitForUpdates(3000, updates));
    CHECK(hasUpdate(updates, "2 EXISTS"));
    CHECK(hasUpdate(updates, "OK New mail from test@mail.local: \"Project meeting\""));

    updates.clear();
    send(ts, "test2@mail.local", {"test2@mail.local"}, "Not for test1", "x");
    CHECK(c.waitForUpdates(300, updates));
    CHECK(updates.empty());

    CHECK(c.stopIdle().ok());
    CHECK(c.search("ALL") == std::vector<size_t>({1, 2}));
    c.logout();
}

TEST(imap_idle_reports_flags_and_pop3_deletions) {
    TestServer ts;
    send(ts, "test@mail.local", {"test1@mail.local"}, "Keep", "a");
    send(ts, "test@mail.local", {"test1@mail.local"}, "Remove", "b");
    ImapClient watcher = imapLogin(ts, "test1", "test1");
    CHECK(watcher.select("INBOX").ok());
    CHECK(watcher.startIdle());

    ImapClient other = imapLogin(ts, "test1", "test1");
    CHECK(other.select("INBOX").ok());
    CHECK(other.command("STORE 1 +FLAGS (\\Seen)").ok());
    std::vector<std::string> updates;
    CHECK(watcher.waitForUpdates(3000, updates));
    CHECK(hasUpdate(updates, "1 FETCH"));
    CHECK(hasUpdate(updates, "\\Seen"));
    other.logout();

    updates.clear();
    Pop3Client pop;
    std::string error;
    CHECK(pop.connect(kHost, ts.pop3(), error));
    CHECK(pop.login("test1", "test1").ok);
    CHECK(pop.dele(2).ok);
    CHECK(pop.quit().ok);
    CHECK(watcher.waitForUpdates(3000, updates));
    CHECK(hasUpdate(updates, "2 EXPUNGE"));

    ImapResponse done = watcher.stopIdle();
    CHECK(done.ok());
    CHECK(watcher.search("ALL") == std::vector<size_t>({1}));
    watcher.logout();
}

TEST(imap_idle_needs_done_to_finish) {
    TestServer ts;
    LineConnection raw;
    std::string error, line;
    CHECK(raw.open(kHost, ts.imap(), error, 5));
    CHECK(raw.readLine(line));
    CHECK(raw.sendLine("a LOGIN test1 test1"));
    CHECK(raw.readLine(line));
    CHECK(raw.sendLine("b SELECT INBOX"));
    do CHECK(raw.readLine(line)); while (line.rfind("b ", 0) != 0);
    CHECK(raw.sendLine("c IDLE"));
    CHECK(raw.readLine(line));
    CHECK_EQ(line, std::string("+ idling"));
    CHECK(raw.sendLine("NOOP"));
    CHECK(raw.readLine(line));
    CHECK_CONTAINS(line, "c BAD expected DONE");
    CHECK(raw.sendLine("d NOOP"));
    do CHECK(raw.readLine(line)); while (line.rfind("d ", 0) != 0);
    CHECK_CONTAINS(line, "d OK");
}

TEST(smtp_starttls_encrypts_and_restarts_the_session) {
    TestServer ts;
    SmtpClient early;
    std::string error;
    CHECK(early.connect(kHost, ts.smtp(), error));
    CHECK_EQ(early.command("STARTTLS").code, 503);
    early.close();

    SmtpClient c;
    CHECK(c.connect(kHost, ts.smtp(), error));
    SmtpReply ehlo = c.ehlo("test.local");
    CHECK_CONTAINS(ehlo.text, "STARTTLS");
    CHECK_EQ(c.command("STARTTLS extra").code, 501);
    CHECK(c.startTls(caFile(), error));

    CHECK_EQ(c.command("MAIL FROM:<test@mail.local>").code, 503);
    ehlo = c.ehlo("test.local");
    CHECK_EQ(ehlo.code, 250);
    CHECK(ehlo.text.find("STARTTLS") == std::string::npos);
    CHECK_EQ(c.command("STARTTLS").code, 503);

    OutgoingMessage m;
    m.from = "test@mail.local";
    m.to = {"test1@mail.local"};
    m.subject = "Over TLS";
    m.body = "encrypted on the wire";
    m.attachments = {Attachment{"data.bin", "application/octet-stream", binaryPayload(70000)}};
    SmtpReply r = c.sendMail(m.from, m.to, composeMessage(m));
    CHECK_EQ(r.code, 250);
    c.quit();
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
}

TEST(pop3_stls_and_capa) {
    TestServer ts;
    Pop3Client c;
    std::string error;
    CHECK(c.connect(kHost, ts.pop3(), error));
    Pop3Reply capa = c.command("CAPA", true);
    CHECK(capa.ok);
    CHECK_CONTAINS(capa.data, "STLS");
    CHECK(c.startTls(caFile(), error));
    capa = c.command("CAPA", true);
    CHECK(capa.data.find("STLS") == std::string::npos);
    CHECK(!c.command("STLS").ok);
    CHECK(c.login("test1", "test1").ok);
    CHECK_CONTAINS(c.command("STLS").text, "only allowed before login");
    CHECK(c.quit().ok);
}

TEST(imap_starttls_then_login_and_idle_over_tls) {
    TestServer ts;
    ImapClient c;
    std::string error;
    CHECK(c.connect(kHost, ts.imap(), error));
    CHECK_CONTAINS(c.command("CAPABILITY").untagged[0], "STARTTLS");
    CHECK(c.startTls(caFile(), error));
    CHECK(c.command("CAPABILITY").untagged[0].find("STARTTLS") == std::string::npos);
    CHECK_EQ(c.command("STARTTLS").status, std::string("BAD"));
    CHECK(c.login("test1", "test1").ok());
    CHECK(c.select("INBOX").ok());
    CHECK(c.startIdle());
    send(ts, "test@mail.local", {"test1@mail.local"}, "Pushed over TLS", "x");
    std::vector<std::string> updates;
    CHECK(c.waitForUpdates(3000, updates));
    CHECK(hasUpdate(updates, "1 EXISTS"));
    CHECK(c.stopIdle().ok());
    std::string raw;
    CHECK(c.fetchBody(1, raw));
    CHECK_CONTAINS(raw, "Pushed over TLS");
    c.logout();
}

TEST(starttls_discards_commands_injected_before_the_handshake) {
    TestServer ts;
    LineConnection conn;
    std::string error, line;
    CHECK(conn.open(kHost, ts.smtp(), error, 10));
    CHECK(conn.readLine(line));
    CHECK(conn.sendLine("EHLO test.local"));
    do CHECK(conn.readLine(line)); while (line.rfind("250 ", 0) != 0);
    CHECK(conn.sendRaw("STARTTLS\r\nMAIL FROM:<evil@mail.local>\r\n"));
    CHECK(conn.readLine(line));
    CHECK_CONTAINS(line, "220");
    CHECK(conn.startTls(caFile(), error));
    CHECK(conn.sendLine("EHLO test.local"));
    do CHECK(conn.readLine(line)); while (line.rfind("250 ", 0) != 0);
    CHECK(conn.sendLine("RCPT TO:<test1@mail.local>"));
    CHECK(conn.readLine(line));
    CHECK_CONTAINS(line, "503");
}

TEST(require_tls_blocks_plain_text_logins) {
    TestServer ts(8 * 1024 * 1024, 64, Tls::Required);
    std::string error;

    ImapClient imap;
    CHECK(imap.connect(kHost, ts.imap(), error));
    CHECK_CONTAINS(imap.command("CAPABILITY").untagged[0], "LOGINDISABLED");
    ImapResponse plain = imap.login("test1", "test1");
    CHECK_EQ(plain.status, std::string("NO"));
    CHECK_CONTAINS(plain.text, "PRIVACYREQUIRED");
    CHECK(imap.startTls(caFile(), error));
    CHECK(imap.login("test1", "test1").ok());
    imap.logout();

    Pop3Client pop;
    CHECK(pop.connect(kHost, ts.pop3(), error));
    CHECK(!pop.login("test1", "test1").ok);
    CHECK(pop.startTls(caFile(), error));
    CHECK(pop.login("test1", "test1").ok);
    pop.quit();

    SmtpClient smtp;
    CHECK(smtp.connect(kHost, ts.smtp(), error));
    smtp.ehlo("test.local");
    CHECK_EQ(smtp.command("MAIL FROM:<test@mail.local>").code, 530);
    CHECK(smtp.startTls(caFile(), error));
    smtp.ehlo("test.local");
    CHECK_EQ(smtp.command("MAIL FROM:<test@mail.local>").code, 250);
    smtp.quit();
}

TEST(tls_client_rejects_untrusted_certificate_and_server_without_tls) {
    TestServer ts;
    testing::TempDir other;
    std::string error;
    std::string otherCert = (other.path() / "other.crt").string();
    CHECK(createSelfSignedCertificate(otherCert, (other.path() / "other.key").string(), "attacker.local", error));
    ImapClient c;
    CHECK(c.connect(kHost, ts.imap(), error));
    CHECK(!c.startTls(otherCert, error));
    CHECK_CONTAINS(error, "certificate");

    TestServer plain(8 * 1024 * 1024, 64, Tls::Off);
    SmtpClient smtp;
    CHECK(smtp.connect(kHost, plain.smtp(), error));
    CHECK(smtp.ehlo("test.local").text.find("STARTTLS") == std::string::npos);
    CHECK_EQ(smtp.command("STARTTLS").code, 454);
    smtp.quit();
    ImapClient imap;
    CHECK(imap.connect(kHost, plain.imap(), error));
    CHECK(!imap.startTls(caFile(), error));
    CHECK_CONTAINS(error, "not available");
}

TEST(imap_users_cannot_see_other_mailboxes) {
    TestServer ts;
    send(ts, "test2@mail.local", {"test1@mail.local"}, "Private", "for test1 only");
    ImapClient test = imapLogin(ts, "test", "test");
    size_t exists = 99;
    CHECK(test.select("INBOX", &exists).ok());
    CHECK_EQ(exists, static_cast<size_t>(0));
    CHECK_EQ(test.command("FETCH 1 BODY").status, std::string("BAD"));
    test.logout();
}

TEST(spam_like_message_is_routed_to_junk) {
    TestServer ts;
    SmtpReply r = send(ts, "promo@external.test", {"test1@mail.local"}, "CONGRATULATIONS WINNER!!!",
                       "Claim your FREE PRIZE now: http://prize.example click here!!!");
    CHECK_EQ(r.code, 250);
    CHECK_CONTAINS(r.text, "-> JUNK");
    CHECK_EQ(folderCount(ts, "test1", "JUNK"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(0));
    auto junk = ts.server().mailboxes().getMessages("test1", "JUNK");
    CHECK(junk[0].isSpam && junk[0].spamScore >= 5.0);
    CHECK_CONTAINS(junk[0].spamRules, "keywords=");
}

TEST(attachment_integrity_end_to_end) {
    TestServer ts;
    std::vector<Attachment> atts = {{"binary.bin", "application/octet-stream", binaryPayload(70001)},
                                    {"empty.dat", "application/octet-stream", ""},
                                    {"pad1.bin", "application/octet-stream", std::string(1, '\0')},
                                    {"pad2.bin", "application/octet-stream", std::string("\0\xff", 2)},
                                    {"../../evil name.txt", "text/plain", "safe?"}};
    CHECK_EQ(send(ts, "test@mail.local", {"test1@mail.local"}, "Files", "see attached", atts).code, 250);

    ImapClient imap = imapLogin(ts, "test1", "test1");
    CHECK(imap.select("INBOX").ok());
    auto s = imap.summaries();
    CHECK_EQ(s[0].attachments, 5);
    CHECK_CONTAINS(s[0].files, "binary.bin:70001");
    std::string raw;
    CHECK(imap.fetchBody(1, raw));
    imap.logout();
    ParsedMessage p;
    std::string error;
    CHECK(parseMessage(raw, p, error));
    CHECK_EQ(p.attachments.size(), atts.size());
    for (size_t i = 0; i < atts.size(); ++i) CHECK(p.attachments[i].data == atts[i].data);
    CHECK_EQ(p.attachments[4].filename, std::string("evil_name.txt"));

    Pop3Client pop;
    CHECK(pop.connect(kHost, ts.pop3(), error));
    CHECK(pop.login("test1", "test1").ok);
    Pop3Reply r = pop.retrieve(1);
    CHECK(r.ok);
    CHECK(r.data == raw);
    pop.quit();
}

TEST(persistence_after_restart) {
    TestServer ts;
    std::string blob = binaryPayload(4096);
    send(ts, "test@mail.local", {"test1@mail.local"}, "Normal", "hello", {{"blob.bin", "application/octet-stream", blob}});
    send(ts, "x@external.test", {"test1@mail.local"}, "FREE PRIZE WINNER!!!", "click here http://a.test");
    send(ts, "test@mail.local", {"test1@mail.local"}, "To delete", "bye");
    {
        ImapClient imap = imapLogin(ts, "test1", "test1");
        imap.select("INBOX");
        imap.command("STORE 1 +FLAGS (\\Seen)");
        imap.logout();
        Pop3Client pop;
        std::string error;
        pop.connect(kHost, ts.pop3(), error);
        pop.login("test1", "test1");
        pop.dele(2);
        pop.quit();
    }
    uint64_t maxIdBefore = 0;
    for (const std::string& f : kFolders)
        for (auto& m : ts.server().mailboxes().getMessages("test1", f)) maxIdBefore = std::max(maxIdBefore, m.id);

    ts.restart();

    CHECK_EQ(folderCount(ts, "test1", "INBOX"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test1", "JUNK"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test1", "TRASH"), static_cast<size_t>(1));
    CHECK_EQ(folderCount(ts, "test", "SENT"), static_cast<size_t>(2));
    ImapClient imap = imapLogin(ts, "test1", "test1");
    CHECK(imap.select("INBOX").ok());
    auto s = imap.summaries();
    CHECK(s[0].seen);
    CHECK_EQ(s[0].attachments, 1);
    std::string raw, error;
    CHECK(imap.fetchBody(1, raw));
    ParsedMessage p;
    CHECK(parseMessage(raw, p, error));
    CHECK(p.attachments[0].data == blob);
    CHECK(imap.select("JUNK").ok());
    CHECK(imap.summaries()[0].spam >= 5.0);
    imap.logout();

    send(ts, "test@mail.local", {"test1@mail.local"}, "After restart", "new");
    auto inbox = ts.server().mailboxes().getMessages("test1", "INBOX");
    CHECK(inbox.back().id > maxIdBefore);
}

TEST(concurrent_clients_same_mailbox) {
    TestServer ts;
    const int clients = 20, perClient = 5;
    std::atomic<int> accepted{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < clients; ++t) {
        threads.emplace_back([&, t] {
            SmtpClient c;
            std::string error;
            if (!c.connect(kHost, ts.smtp(), error)) return;
            c.hello("c" + std::to_string(t));
            for (int i = 0; i < perClient; ++i) {
                OutgoingMessage m{"test@mail.local", {"test1@mail.local"},
                                  "msg " + std::to_string(t) + "-" + std::to_string(i), "body", {}};
                if (c.sendMail(m.from, m.to, composeMessage(m)).code == 250) ++accepted;
            }
            c.quit();
        });
    }
    for (auto& th : threads) th.join();
    CHECK_EQ(accepted.load(), clients * perClient);
    auto inbox = ts.server().mailboxes().getMessages("test1", "INBOX");
    CHECK_EQ(inbox.size(), static_cast<size_t>(clients * perClient));
    CHECK_EQ(folderCount(ts, "test", "SENT"), static_cast<size_t>(clients * perClient));
    std::set<uint64_t> ids;
    std::set<std::string> subjects;
    for (auto& m : inbox) {
        ids.insert(m.id);
        subjects.insert(m.subject);
    }
    CHECK_EQ(ids.size(), inbox.size());
    CHECK_EQ(subjects.size(), inbox.size());
}

TEST(concurrent_conflicting_move_delete_read) {
    TestServer ts;
    const size_t n = 30;
    for (size_t i = 0; i < n; ++i) send(ts, "test@mail.local", {"test1@mail.local"}, "m" + std::to_string(i), "x");

    std::thread mover([&] {
        ImapClient c = imapLogin(ts, "test1", "test1");
        c.select("INBOX");
        for (int k = 0; k < 15; ++k) c.command("MOVE 1 JUNK");
        c.logout();
    });
    std::thread deleter([&] {
        Pop3Client p;
        std::string error;
        p.connect(kHost, ts.pop3(), error);
        p.login("test1", "test1");
        for (int k = 1; k <= static_cast<int>(n); ++k) p.dele(k);
        p.quit();
    });
    std::thread reader([&] {
        ImapClient c = imapLogin(ts, "test1", "test1");
        c.select("INBOX");
        for (int k = 0; k < 10; ++k) {
            c.command("STORE 1:* +FLAGS (\\Seen)");
            c.command("NOOP");
        }
        c.logout();
    });
    std::thread mailer([&] {
        for (int k = 0; k < 10; ++k) send(ts, "test2@mail.local", {"test1@mail.local"}, "late" + std::to_string(k), "y");
    });
    mover.join();
    deleter.join();
    reader.join();
    mailer.join();

    std::map<uint64_t, int> seen;
    size_t total = 0;
    for (const std::string& f : kFolders)
        for (auto& m : ts.server().mailboxes().getMessages("test1", f)) {
            ++seen[m.id];
            ++total;
        }
    CHECK_EQ(total, n + 10);
    for (auto& kv : seen) CHECK_EQ(kv.second, 1);

    std::map<std::string, size_t> before;
    for (const std::string& f : kFolders) before[f] = folderCount(ts, "test1", f);
    ts.restart();
    for (const std::string& f : kFolders) CHECK_EQ(folderCount(ts, "test1", f), before[f]);
}

TEST(connection_limit_rejects_extra_clients) {
    TestServer ts(8 * 1024 * 1024, 2);
    RawConn a(ts.smtp()), b(ts.pop3());
    CHECK_CONTAINS(a.line(), "220");
    CHECK_CONTAINS(b.line(), "+OK");
    RawConn c(ts.imap());
    CHECK_CONTAINS(c.line(), "* BYE too many connections");
}

int main(int argc, char** argv) {
    Logger::instance().setLevel(LogLevel::Warn);
    return testing::runAll(argc, argv);
}

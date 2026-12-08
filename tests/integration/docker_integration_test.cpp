#include <chrono>
#include <iostream>
#include <thread>

#include "mail/client.hpp"
#include "mail/display.hpp"
#include "mail/message.hpp"
#include "mail/strings.hpp"

namespace {
int failures = 0;

void check(bool ok, const std::string& what) {
    std::cout << (ok ? "  [PASS] " : "  [FAIL] ") << what << std::endl;
    if (!ok) ++failures;
}

std::string blob() {
    std::string s(50000, '\0');
    for (size_t i = 0; i < s.size(); ++i) s[i] = static_cast<char>((i * 7 + 3) & 0xFF);
    return s;
}

template <typename Client>
bool connectWithRetry(Client& c, const std::string& host, uint16_t port) {
    std::string error;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (c.connect(host, port, error)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    std::cerr << "cannot connect to " << host << ":" << port << ": " << error << "\n";
    return false;
}

int deliver(const std::string& host) {
    std::cout << "Phase: deliver (server " << host << ")\n";
    mail::SmtpClient smtp;
    if (!connectWithRetry(smtp, host, 2525)) return 1;
    smtp.hello("tester.container");
    mail::OutgoingMessage normal{"test@mail.local", {"test1@mail.local"}, "Docker persistence check",
                                 "This message must survive a container restart.",
                                 {{"blob.bin", "application/octet-stream", blob()}}};
    check(smtp.sendMail(normal.from, normal.to, mail::composeMessage(normal)).code == 250, "SMTP normal message accepted");
    mail::OutgoingMessage spam{"promo@external.test", {"test1@mail.local"}, "FREE PRIZE WINNER!!!",
                               "Claim your free cash prize: click here http://x.example", {}};
    mail::SmtpReply r = smtp.sendMail(spam.from, spam.to, mail::composeMessage(spam));
    check(r.code == 250 && r.text.find("JUNK") != std::string::npos, "SMTP spam-like message routed to JUNK");
    mail::OutgoingMessage del{"test@mail.local", {"test1@mail.local"}, "Delete via POP3", "bye", {}};
    check(smtp.sendMail(del.from, del.to, mail::composeMessage(del)).code == 250, "SMTP third message accepted");
    smtp.quit();

    mail::Pop3Client pop;
    if (!connectWithRetry(pop, host, 2110)) return 1;
    check(pop.login("test1", "test1").ok, "POP3 login");
    check(pop.list().size() == 2, "POP3 lists 2 INBOX messages");
    check(pop.dele(2).ok, "POP3 DELE 2");
    check(pop.quit().ok, "POP3 QUIT commits the deletion");

    mail::ImapClient imap;
    if (!connectWithRetry(imap, host, 2143)) return 1;
    check(imap.login("test1", "test1").ok(), "IMAP login");
    check(imap.select("INBOX").ok(), "IMAP SELECT INBOX");
    check(imap.command("STORE 1 +FLAGS (\\Seen)").ok(), "IMAP STORE \\Seen");
    imap.logout();
    return failures ? 1 : 0;
}

int verify(const std::string& host) {
    std::cout << "Phase: verify after container re-creation (server " << host << ")\n";
    mail::ImapClient imap;
    if (!connectWithRetry(imap, host, 2143)) return 1;
    check(imap.login("test1", "test1").ok(), "IMAP login");
    size_t inbox = 0, junk = 0, trash = 0;
    imap.select("INBOX", &inbox);
    auto s = imap.summaries();
    check(inbox == 1 && s.size() == 1 && s[0].subject == "Docker persistence check", "INBOX kept its message");
    check(!s.empty() && s[0].seen, "read flag persisted");
    std::string raw;
    mail::ParsedMessage p;
    std::string error;
    check(imap.fetchBody(1, raw) && mail::parseMessage(raw, p, error) && p.attachments.size() == 1 &&
              p.attachments[0].data == blob(),
          "attachment bytes identical after restart");
    imap.select("JUNK", &junk);
    auto js = imap.summaries();
    check(junk == 1 && !js.empty() && js[0].spam >= 5.0, "JUNK message and spam score persisted");
    imap.select("TRASH", &trash);
    auto ts = imap.summaries();
    check(trash == 1 && !ts.empty() && ts[0].subject == "Delete via POP3", "POP3 deletion persisted in TRASH");
    imap.logout();

    mail::ImapClient test;
    if (!connectWithRetry(test, host, 2143)) return 1;
    test.login("test", "test");
    size_t sent = 0;
    test.select("SENT", &sent);
    check(sent == 2, "test SENT has 2 copies");
    test.logout();

    mail::Pop3Client pop;
    if (!connectWithRetry(pop, host, 2110)) return 1;
    pop.login("test1", "test1");
    mail::Pop3Reply r = pop.retrieve(1);
    check(r.ok && r.data == raw, "POP3 and IMAP return identical bytes (mailbox consistency)");
    pop.quit();
    return failures ? 1 : 0;
}

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv);
    std::string host = args.get("--host", "mailserver");
    std::string phase = args.get("--phase", "deliver");
    int rc = phase == "verify" ? verify(host) : deliver(host);
    std::cout << (rc == 0 ? "RESULT: PASS" : "RESULT: FAIL") << " (" << failures << " failure(s))\n";
    return rc;
}

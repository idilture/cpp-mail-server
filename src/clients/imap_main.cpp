#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <iostream>

#include "mail/client.hpp"
#include "mail/display.hpp"
#include "mail/storage.hpp"
#include "mail/strings.hpp"

namespace {
void usage() {
    std::cout << "Usage: imap_client --user NAME [--pass PASSWORD] [--host 127.0.0.1] [--port 2143]\n"
                 "                   [--tls [--ca config/tls/server.crt]] [--save-dir DIR] [--quiet] [ACTION ...]\n"
                 "Actions (executed in order):\n"
                 "  folders            LIST + STATUS of INBOX, SENT, JUNK, TRASH\n"
                 "  select:FOLDER      SELECT a folder\n"
                 "  list               summary of every message in the selected folder\n"
                 "  read:N             FETCH message N (BODY) and show it; sets \\Seen\n"
                 "  seen:N | unseen:N  STORE +FLAGS / -FLAGS (\\Seen)\n"
                 "  move:N:FOLDER      MOVE message N to FOLDER\n"
                 "  search:KEY[:TEXT]  SEARCH the selected folder, e.g. search:unseen, search:from:test2\n"
                 "  idle[:SECONDS]     wait for new mail with IDLE (default 60 s, Enter stops early)\n"
                 "  logout\n"
                 "Without actions an interactive menu is shown.\n";
}

struct Runner {
    mail::ImapClient& client;
    std::string saveDir;
    std::string selected;
    bool finished = false;

    void show(const mail::ImapResponse& r) { std::cout << r.status << " " << r.text << "\n"; }

    static bool enterPressed() {
        if (!::isatty(0)) return false;
        pollfd p{0, POLLIN, 0};
        if (::poll(&p, 1, 0) <= 0) return false;
        std::string ignored;
        std::getline(std::cin, ignored);
        return true;
    }

    void waitForMail(int seconds) {
        if (selected.empty() || !client.startIdle()) {
            std::cout << "IDLE failed, select a folder first\n";
            return;
        }
        std::cout << "Waiting for new mail in " << selected << " for " << seconds << " s"
                  << (::isatty(0) ? " (press Enter to stop)" : "") << "...\n";
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (std::chrono::steady_clock::now() < end) {
            std::vector<std::string> updates;
            bool open = client.waitForUpdates(200, updates);
            for (const std::string& u : updates) {
                if (u.rfind("OK New mail", 0) == 0) std::cout << ">> " << u.substr(3) << "\n";
                else std::cout << "   " << u << "\n";
            }
            if (!open) {
                std::cout << "Server closed the connection\n";
                finished = true;
                return;
            }
            if (enterPressed()) break;
        }
        show(client.stopIdle());
    }

    bool run(const std::string& action) {
        std::vector<std::string> parts = mail::split(action, ':');
        std::string verb = mail::toLower(parts[0]);
        auto arg = [&](size_t i) { return i < parts.size() ? parts[i] : std::string(); };

        if (verb == "folders") {
            std::printf("  %-6s %9s %7s\n", "Folder", "Messages", "Unseen");
            for (const std::string& f : mail::kFolders) {
                mail::ImapResponse r = client.command("STATUS " + f);
                for (const std::string& u : r.untagged) {
                    unsigned total = 0, unseen = 0;
                    std::string pattern = "STATUS " + f + " (MESSAGES %u UNSEEN %u)";
                    if (std::sscanf(u.c_str(), pattern.c_str(), &total, &unseen) == 2)
                        std::printf("  %-6s %9u %7u\n", f.c_str(), total, unseen);
                }
            }
        } else if (verb == "select") {
            size_t exists = 0;
            mail::ImapResponse r = client.select(arg(1), &exists);
            show(r);
            if (r.ok()) {
                selected = mail::toUpper(arg(1));
                std::cout << selected << " contains " << exists << " message(s)\n";
            }
        } else if (verb == "list") {
            if (selected.empty()) {
                std::cout << "select a folder first\n";
                return true;
            }
            auto items = client.summaries("1:*");
            std::cout << selected << ": " << items.size() << " message(s)\n";
            std::printf("  %-3s %-5s %-6s %-24s %-28s %6s %5s %8s\n", "#", "UID", "Flags", "From", "Subject", "Spam",
                        "Att.", "Bytes");
            for (const mail::ImapSummary& s : items) {
                std::printf("  %-3zu %-5llu %-6s %-24.24s %-28.28s %6.2f %5d %8llu\n", s.seq,
                            static_cast<unsigned long long>(s.uid), s.seen ? "Seen" : "New", s.from.c_str(),
                            s.subject.c_str(), s.spam, s.attachments, static_cast<unsigned long long>(s.size));
                if (!s.rules.empty() && s.spam > 0) std::cout << "        spam rules: " << s.rules << "\n";
            }
        } else if (verb == "read") {
            std::string raw;
            if (client.fetchBody(std::stoul(arg(1)), raw)) mail::printMessage(raw, saveDir);
            else std::cout << "FETCH failed\n";
        } else if (verb == "seen" || verb == "unseen") {
            show(client.command("STORE " + arg(1) + (verb == "seen" ? " +FLAGS" : " -FLAGS") + " (\\Seen)"));
        } else if (verb == "move") {
            show(client.command("MOVE " + arg(1) + " " + arg(2)));
        } else if (verb == "search") {
            std::string criteria = mail::toUpper(arg(1));
            if (parts.size() > 2) {
                std::vector<std::string> rest(parts.begin() + 2, parts.end());
                criteria += " " + mail::imapQuote(mail::join(rest, ":"));
            }
            std::vector<size_t> hits = client.search(criteria);
            std::cout << hits.size() << " match(es):";
            for (size_t n : hits) std::cout << " " << n;
            std::cout << "\n";
        } else if (verb == "idle") {
            waitForMail(arg(1).empty() ? 60 : std::stoi(arg(1)));
        } else if (verb == "logout") {
            show(client.logout());
            finished = true;
        } else {
            std::cerr << "unknown action '" << action << "'\n";
            return false;
        }
        return true;
    }
};

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv, {"--quiet", "--help", "--tls"});
    if (args.has("--help") || !args.has("--user")) {
        usage();
        return args.has("--help") ? 0 : 1;
    }
    std::string password = args.has("--pass") ? args.get("--pass") : mail::prompt("Password: ");

    mail::ImapClient client;
    if (!args.has("--quiet")) client.setTrace([](const std::string& line) { std::cout << line << "\n"; });
    std::string error;
    if (!client.connect(args.get("--host", "127.0.0.1"), static_cast<uint16_t>(std::stoi(args.get("--port", "2143"))),
                        error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    if (args.has("--tls") && !client.startTls(args.get("--ca", "config/tls/server.crt"), error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    mail::ImapResponse login = client.login(args.get("--user"), password);
    if (!login.ok()) {
        std::cerr << "login failed: " << login.text << "\n";
        return 1;
    }
    Runner runner{client, args.get("--save-dir"), "", false};

    try {
        if (!args.positional.empty()) {
            for (const std::string& action : args.positional) {
                if (runner.finished) break;
                if (!runner.run(action)) return 1;
            }
            if (!runner.finished) runner.run("logout");
            return 0;
        }
        while (!runner.finished) {
            std::cout << "\n=== IMAP menu (" << args.get("--user") << ", folder: "
                      << (runner.selected.empty() ? "-" : runner.selected) << ") ===\n"
                      << " 1) Folders   2) Select folder   3) List messages   4) Read message\n"
                      << " 5) Mark read   6) Mark unread   7) Move message   8) Logout   9) Search\n"
                      << "10) Wait for new mail (IDLE)\n";
            std::string c = mail::prompt("Choice: ");
            if (c.empty() && std::cin.eof()) c = "8";
            if (c == "1") runner.run("folders");
            else if (c == "2") runner.run("select:" + mail::prompt("Folder (INBOX/SENT/JUNK/TRASH): "));
            else if (c == "3") runner.run("list");
            else if (c == "4") runner.run("read:" + mail::prompt("Message number: "));
            else if (c == "5") runner.run("seen:" + mail::prompt("Message number: "));
            else if (c == "6") runner.run("unseen:" + mail::prompt("Message number: "));
            else if (c == "7") {
                std::string n = mail::prompt("Message number: ");
                runner.run("move:" + n + ":" + mail::prompt("Target folder: "));
            } else if (c == "8") runner.run("logout");
            else if (c == "9") {
                std::string key = mail::prompt("Search (all/seen/unseen/from/subject): ");
                std::string text = mail::equalsNoCase(key, "from") || mail::equalsNoCase(key, "subject")
                                       ? ":" + mail::prompt("Text: ")
                                       : "";
                runner.run("search:" + key + text);
            } else if (c == "10") runner.run("idle:" + mail::prompt("Seconds to wait: "));
            else std::cout << "Unknown choice\n";
        }
    } catch (const std::exception& ex) {
        std::cerr << "error: invalid input (" << ex.what() << ")\n";
        return 1;
    }
    return 0;
}

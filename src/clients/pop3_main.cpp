#include <iostream>

#include "mail/client.hpp"
#include "mail/display.hpp"
#include "mail/strings.hpp"

namespace {
void usage() {
    std::cout << "Usage: pop3_client --user NAME [--pass PASSWORD] [--host 127.0.0.1] [--port 2110]\n"
                 "                   [--tls [--ca config/tls/server.crt]] [--save-dir DIR] [--quiet] [ACTION ...]\n"
                 "Actions (executed in order): stat | list | retr:N | dele:N | rset | quit | abort\n"
                 "  quit  = normal QUIT: messages marked with dele are moved to TRASH\n"
                 "  abort = drop the TCP connection without QUIT: deletion marks are discarded\n"
                 "Without actions an interactive menu is shown.\n";
}

struct Runner {
    mail::Pop3Client& client;
    std::string saveDir;
    bool finished = false;

    void show(const mail::Pop3Reply& r) { std::cout << (r.ok ? "+OK " : "-ERR ") << r.text << "\n"; }

    bool run(const std::string& action) {
        std::string verb = mail::toLower(action.substr(0, action.find(':')));
        std::string arg = action.find(':') == std::string::npos ? "" : action.substr(action.find(':') + 1);
        int n = 0;
        if (!arg.empty()) {
            try {
                n = std::stoi(arg);
            } catch (const std::exception&) {
                std::cerr << "invalid message number in '" << action << "'\n";
                return false;
            }
        }
        if (verb == "stat") {
            show(client.stat());
        } else if (verb == "list") {
            auto items = client.list();
            std::cout << "INBOX via POP3: " << items.size() << " message(s)\n";
            for (auto& [num, size] : items) std::cout << "  #" << num << "  " << size << " bytes\n";
        } else if (verb == "retr") {
            mail::Pop3Reply r = client.retrieve(n);
            show(r);
            if (r.ok) mail::printMessage(r.data, saveDir);
        } else if (verb == "dele") {
            show(client.dele(n));
        } else if (verb == "rset") {
            show(client.rset());
        } else if (verb == "quit") {
            show(client.quit());
            finished = true;
        } else if (verb == "abort") {
            client.abort();
            std::cout << "Connection closed WITHOUT QUIT (pending deletions discarded by the server)\n";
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

    mail::Pop3Client client;
    if (!args.has("--quiet")) client.setTrace([](const std::string& line) { std::cout << line << "\n"; });
    std::string error;
    if (!client.connect(args.get("--host", "127.0.0.1"), static_cast<uint16_t>(std::stoi(args.get("--port", "2110"))),
                        error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    if (args.has("--tls") && !client.startTls(args.get("--ca", "config/tls/server.crt"), error)) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    mail::Pop3Reply login = client.login(args.get("--user"), password);
    if (!login.ok) {
        std::cerr << "login failed: " << login.text << "\n";
        return 1;
    }
    Runner runner{client, args.get("--save-dir"), false};

    if (!args.positional.empty()) {
        for (const std::string& action : args.positional) {
            if (runner.finished) break;
            if (!runner.run(action)) return 1;
        }
        if (!runner.finished) runner.run("quit");
        return 0;
    }

    while (!runner.finished) {
        std::cout << "\n=== POP3 menu (" << args.get("--user") << ") ===\n"
                  << " 1) STAT   2) LIST   3) RETR n   4) DELE n   5) RSET\n"
                  << " 6) QUIT (commit deletions)   7) Disconnect WITHOUT QUIT\n";
        std::string choice = mail::prompt("Choice: ");
        if (choice.empty() && std::cin.eof()) choice = "7";
        if (choice == "1") runner.run("stat");
        else if (choice == "2") runner.run("list");
        else if (choice == "3") runner.run("retr:" + mail::prompt("Message number: "));
        else if (choice == "4") runner.run("dele:" + mail::prompt("Message number: "));
        else if (choice == "5") runner.run("rset");
        else if (choice == "6") runner.run("quit");
        else if (choice == "7") runner.run("abort");
        else std::cout << "Unknown choice\n";
    }
    return 0;
}

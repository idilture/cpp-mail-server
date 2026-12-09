#include <poll.h>
#include <sys/socket.h>

#include <iostream>
#include <string>

#include "mail/display.hpp"
#include "mail/net.hpp"

namespace {
void usage() {
    std::cout << "Usage: wire_tap [--listen 2526] [--to 2525] [--host 127.0.0.1]\n"
                 "Forwards one connection at a time from --listen to --host:--to and prints every byte\n"
                 "it relays, the way an observer on the network would see them. Connect a client to\n"
                 "the --listen port, once with and once without --tls, and compare.\n";
}

void dump(const char* direction, const char* data, size_t n) {
    std::string text;
    size_t printable = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(data[i]);
        bool readable = c == '\r' || c == '\n' || c == '\t' || (c >= 32 && c < 127);
        printable += readable ? 1 : 0;
        if (c != '\r') text += readable ? static_cast<char>(c) : '.';
    }
    bool encrypted = printable * 10 < n * 9;
    std::cout << "---- " << direction << " (" << n << " bytes)" << (encrypted ? "  NOT READABLE" : "") << "\n";
    if (encrypted) {
        for (char& c : text)
            if (c == '\n' || c == '\t') c = '.';
        std::cout << "  | " << text.substr(0, 90) << (text.size() > 90 ? " ..." : "") << "\n" << std::flush;
        return;
    }
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        std::cout << "  | " << text.substr(start, end == std::string::npos ? std::string::npos : end - start) << "\n";
        if (end == std::string::npos) break;
        start = end + 1;
    }
    std::cout << std::flush;
}

void relay(int client, int server) {
    char buf[16384];
    for (;;) {
        pollfd fds[2] = {{client, POLLIN, 0}, {server, POLLIN, 0}};
        if (::poll(fds, 2, -1) < 0) return;
        for (int i = 0; i < 2; ++i) {
            if (!fds[i].revents) continue;
            int from = i == 0 ? client : server;
            int to = i == 0 ? server : client;
            ssize_t n = ::recv(from, buf, sizeof buf, 0);
            if (n <= 0) return;
            dump(i == 0 ? "client -> server" : "server -> client", buf, static_cast<size_t>(n));
            if (!mail::sendAll(to, buf, static_cast<size_t>(n))) return;
        }
    }
}

}

int main(int argc, char** argv) {
    mail::CliArgs args = mail::parseCliArgs(argc, argv, {"--help"});
    if (args.has("--help")) {
        usage();
        return 0;
    }
    mail::ignoreSigpipe();
    std::string host = args.get("--host", "127.0.0.1");
    uint16_t listenPort = static_cast<uint16_t>(std::stoi(args.get("--listen", "2526")));
    uint16_t targetPort = static_cast<uint16_t>(std::stoi(args.get("--to", "2525")));

    std::string error;
    mail::Socket listener = mail::listenOn("127.0.0.1", listenPort, error);
    if (!listener.valid()) {
        std::cerr << "error: " << error << "\n";
        return 1;
    }
    std::cout << "wire_tap: 127.0.0.1:" << listenPort << " -> " << host << ":" << targetPort << "\n";
    for (;;) {
        mail::Socket client(::accept(listener.fd(), nullptr, nullptr));
        if (!client.valid()) continue;
        mail::Socket server = mail::connectTo(host, targetPort, error, 0);
        if (!server.valid()) {
            std::cerr << "error: " << error << "\n";
            continue;
        }
        std::cout << "==== new connection ====\n";
        relay(client.fd(), server.fd());
        std::cout << "==== connection closed ====\n\n" << std::flush;
    }
}

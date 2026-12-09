#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>

#include "mail/config.hpp"
#include "mail/logger.hpp"
#include "mail/server.hpp"
#include "mail/tls.hpp"

namespace {
volatile std::sig_atomic_t g_stopRequested = 0;
void onSignal(int) { g_stopRequested = 1; }

void usage() {
    std::cout << "Usage: mail_server [--config FILE] [--data-dir DIR] [--bind ADDRESS]\n"
                 "                   [--smtp-port N] [--pop3-port N] [--imap-port N]\n"
                 "                   [--log-level debug|info|warn|error] [--log-file FILE]\n"
                 "       mail_server --hash-password USER PASSWORD\n"
                 "       mail_server [--config FILE] --make-cert   (self-signed test certificate for STARTTLS)\n"
                 "Defaults: config/server.conf, bind 127.0.0.1, ports 2525/2110/2143.\n";
}

}

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--hash-password") {
        std::cout << mail::makeAccountLine(argv[2], argv[3]) << "\n";
        return 0;
    }

    std::string configPath = "config/server.conf";
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--config" && i + 1 < argc) configPath = argv[i + 1];

    mail::ServerConfig config;
    std::string error;
    if (!mail::loadConfig(configPath, config, error)) {
        std::cerr << "error: " << error << "\n";
        usage();
        return 1;
    }

    bool makeCert = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: missing value for " << a << "\n";
                std::exit(1);
            }
            return argv[++i];
        };
        try {
            if (a == "--config") next();
            else if (a == "--data-dir") config.dataDir = next();
            else if (a == "--bind") config.bindAddress = next();
            else if (a == "--smtp-port") config.smtpPort = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--pop3-port") config.pop3Port = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--imap-port") config.imapPort = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--log-level") config.logLevel = next();
            else if (a == "--log-file") config.logFile = next();
            else if (a == "--make-cert") makeCert = true;
            else if (a == "--help" || a == "-h") {
                usage();
                return 0;
            } else {
                std::cerr << "error: unknown option " << a << "\n";
                usage();
                return 1;
            }
        } catch (const std::exception&) {
            std::cerr << "error: invalid number for " << a << "\n";
            return 1;
        }
    }

    if (makeCert) {
        if (config.tlsCertFile.empty() || config.tlsKeyFile.empty()) {
            std::cerr << "error: set tls_cert_file and tls_key_file in " << configPath << "\n";
            return 1;
        }
        if (!mail::createSelfSignedCertificate(config.tlsCertFile, config.tlsKeyFile, config.domain, error)) {
            std::cerr << "error: " << error << "\n";
            return 1;
        }
        std::cout << "Certificate: " << config.tlsCertFile << "\nPrivate key: " << config.tlsKeyFile
                  << " (mode 600)\nValid for one year for localhost and 127.0.0.1. Clients trust it with --ca.\n";
        return 0;
    }

    mail::Logger::instance().setLevel(mail::parseLogLevel(config.logLevel));
    if (!config.logFile.empty() && !mail::Logger::instance().setFile(config.logFile))
        std::cerr << "warning: cannot open log file " << config.logFile << "\n";

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    mail::MailServer server(config);
    if (!server.start(error)) {
        std::cerr << "error: " << error << "\n";
        if (error.find("Address already in use") != std::string::npos)
            std::cerr << "hint: another process uses this port; find it with 'lsof -nP -iTCP:<port> -sTCP:LISTEN'\n";
        return 1;
    }
    std::cout << "Mail server running. SMTP=" << server.port(mail::Protocol::SMTP)
              << " POP3=" << server.port(mail::Protocol::POP3) << " IMAP=" << server.port(mail::Protocol::IMAP)
              << " data=" << config.dataDir << (server.tlsEnabled() ? " TLS=on" : " TLS=off")
              << "  (Ctrl+C to stop)" << std::endl;

    while (!g_stopRequested) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    server.stop();
    return 0;
}

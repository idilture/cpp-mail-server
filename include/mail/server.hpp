#pragma once

#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "mail/config.hpp"
#include "mail/net.hpp"
#include "mail/protocols.hpp"
#include "mail/spam_filter.hpp"
#include "mail/storage.hpp"
#include "mail/tls.hpp"

namespace mail {
enum class Protocol { SMTP = 0, POP3 = 1, IMAP = 2 };
const char* protocolName(Protocol p);

class ClientSession {
public:
    ClientSession(int clientSocket, std::unique_ptr<ProtocolHandler> handler, const ServerConfig& config,
                  uint64_t sessionId, std::string peer, const TlsContext* tls = nullptr);
    void processCommands();

private:
    ReadStatus waitForInput(const LineReader& reader);
    bool send(const std::string& text);
    bool upgradeToTls(LineReader& reader);

    int clientSocket_;
    const TlsContext* tls_;
    std::unique_ptr<TlsChannel> channel_;
    std::unique_ptr<ProtocolHandler> handler_;
    const ServerConfig& config_;
    uint64_t sessionId_;
    std::string peer_;
};

class MailServer {
public:
    explicit MailServer(ServerConfig config);
    ~MailServer();
    MailServer(const MailServer&) = delete;
    MailServer& operator=(const MailServer&) = delete;

    bool start(std::string& error);

    void stop();
    bool running() const { return running_; }
    bool tlsEnabled() const { return tls_ != nullptr; }
    uint16_t port(Protocol p) const { return ports_[static_cast<int>(p)]; }
    size_t activeSessions() const { return active_; }
    MailboxManager& mailboxes() { return *mailboxes_; }
    const ServerConfig& config() const { return config_; }

private:
    struct SessionSlot {
        Socket socket;
        std::thread thread;
        std::atomic<bool> finished{false};
    };

    void acceptClients(Protocol protocol);
    void reapSessions(bool all);
    std::unique_ptr<ProtocolHandler> makeHandler(Protocol protocol, uint64_t sessionId);

    ServerConfig config_;
    AccountStore accounts_;
    std::unique_ptr<SpamFilter> spamFilter_;
    std::unique_ptr<MailboxManager> mailboxes_;
    std::unique_ptr<ServerContext> context_;
    std::unique_ptr<TlsContext> tls_;

    Socket listeners_[3];
    uint16_t ports_[3] = {0, 0, 0};
    std::thread acceptThreads_[3];
    std::atomic<bool> running_{false};
    std::atomic<size_t> active_{0};
    std::atomic<uint64_t> nextSessionId_{1};

    std::mutex sessionsMutex_;
    std::list<std::shared_ptr<SessionSlot>> sessions_;
};

}

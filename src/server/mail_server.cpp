#include "mail/server.hpp"

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>

#include <cerrno>
#include <filesystem>

#include "mail/logger.hpp"

namespace mail {
const char* protocolName(Protocol p) {
    switch (p) {
        case Protocol::SMTP: return "SMTP";
        case Protocol::POP3: return "POP3";
        case Protocol::IMAP: return "IMAP";
    }
    return "?";
}

MailServer::MailServer(ServerConfig config) : config_(std::move(config)) {}

MailServer::~MailServer() { stop(); }

bool MailServer::start(std::string& error) {
    if (running_) {
        error = "server already running";
        return false;
    }
    ignoreSigpipe();
    if (!accounts_.load(config_.accountsFile, error)) return false;
    if (accounts_.plainTextCount() > 0)
        MAIL_LOG(Warn, "SERVER", accounts_.plainTextCount()
                                     << " account(s) use a plain-text password; create hashed lines with "
                                        "'mail_server --hash-password USER PASSWORD'");

    spamFilter_ = std::make_unique<SpamFilter>(config_.spam);
    mailboxes_ = std::make_unique<MailboxManager>(config_.dataDir, accounts_.users());
    if (!mailboxes_->load(error)) return false;
    if (!config_.tlsCertFile.empty() && std::filesystem::exists(config_.tlsCertFile)) {
        tls_ = TlsContext::forServer(config_.tlsCertFile, config_.tlsKeyFile, error);
        if (!tls_) return false;
    } else if (!config_.tlsCertFile.empty()) {
        MAIL_LOG(Warn, "SERVER", "TLS disabled: " << config_.tlsCertFile
                                                  << " not found (create it with 'mail_server --make-cert')");
    }
    if (config_.requireTls && !tls_) {
        error = "require_tls is set but no TLS certificate is configured";
        return false;
    }
    context_ = std::make_unique<ServerContext>(ServerContext{config_, *mailboxes_, accounts_, *spamFilter_, tls_.get()});

    const uint16_t wanted[3] = {config_.smtpPort, config_.pop3Port, config_.imapPort};
    for (int i = 0; i < 3; ++i) {
        listeners_[i] = listenOn(config_.bindAddress, wanted[i], error);
        if (!listeners_[i].valid()) {
            error = std::string(protocolName(static_cast<Protocol>(i))) + " listener: " + error;
            for (Socket& s : listeners_) s.close();
            return false;
        }
        ports_[i] = localPort(listeners_[i]);
    }

    running_ = true;
    for (int i = 0; i < 3; ++i) acceptThreads_[i] = std::thread(&MailServer::acceptClients, this, static_cast<Protocol>(i));
    MAIL_LOG(Info, "SERVER", "listening on " << config_.bindAddress << ": SMTP " << ports_[0] << ", POP3 " << ports_[1]
                                             << ", IMAP " << ports_[2] << " (domain " << config_.domain
                                             << ", max " << config_.maxConnections << " sessions, STARTTLS "
                                             << (tls_ ? "on" : "off") << ")");
    return true;
}

std::unique_ptr<ProtocolHandler> MailServer::makeHandler(Protocol protocol, uint64_t sessionId) {
    switch (protocol) {
        case Protocol::SMTP: return std::make_unique<SMTPHandler>(*context_, sessionId);
        case Protocol::POP3: return std::make_unique<POP3Handler>(*context_, sessionId);
        case Protocol::IMAP: return std::make_unique<IMAPHandler>(*context_, sessionId);
    }
    return nullptr;
}

void MailServer::acceptClients(Protocol protocol) {
    const int listenFd = listeners_[static_cast<int>(protocol)].fd();
    while (running_) {
        pollfd pfd{listenFd, POLLIN, 0};
        int ready = ::poll(&pfd, 1, 200);
        reapSessions(false);
        if (ready <= 0 || !running_) continue;

        sockaddr_storage addr{};
        socklen_t len = sizeof addr;
        int fd = ::accept(listenFd, reinterpret_cast<sockaddr*>(&addr), &len);
        if (fd < 0) continue;
        Socket client(fd);
        configureSocket(fd, config_.idleTimeoutSeconds);

        char host[NI_MAXHOST] = "?", serv[NI_MAXSERV] = "?";
        ::getnameinfo(reinterpret_cast<sockaddr*>(&addr), len, host, sizeof host, serv, sizeof serv,
                      NI_NUMERICHOST | NI_NUMERICSERV);
        std::string peer = std::string(host) + ":" + serv;

        if (active_ >= config_.maxConnections) {
            static const char* busy[] = {"421 4.3.2 Too many connections, try again later\r\n",
                                         "-ERR too many connections, try again later\r\n",
                                         "* BYE too many connections, try again later\r\n"};
            sendAll(fd, busy[static_cast<int>(protocol)]);
            MAIL_LOG(Warn, protocolName(protocol), "rejected " << peer << ": connection limit reached");
            continue;
        }

        uint64_t sessionId = nextSessionId_++;
        auto slot = std::make_shared<SessionSlot>();
        slot->socket = std::move(client);
        ++active_;
        std::unique_ptr<ProtocolHandler> handler = makeHandler(protocol, sessionId);
        slot->thread = std::thread([this, slot, sessionId, peer, h = std::move(handler)]() mutable {
            ClientSession session(slot->socket.fd(), std::move(h), config_, sessionId, peer, tls_.get());
            session.processCommands();
            --active_;
            slot->finished = true;
        });

        std::lock_guard<std::mutex> lock(sessionsMutex_);
        sessions_.push_back(std::move(slot));
    }

}

void MailServer::reapSessions(bool all) {
    std::list<std::shared_ptr<SessionSlot>> done;
    {
        std::lock_guard<std::mutex> lock(sessionsMutex_);
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (all || (*it)->finished) {
                auto next = std::next(it);
                done.splice(done.end(), sessions_, it);
                it = next;
            } else {
                ++it;
            }
        }
    }
    for (auto& slot : done)
        if (slot->thread.joinable()) slot->thread.join();
}

void MailServer::stop() {
    if (!running_.exchange(false)) return;
    MAIL_LOG(Info, "SERVER", "shutting down");
    for (std::thread& t : acceptThreads_)
        if (t.joinable()) t.join();
    {
        std::lock_guard<std::mutex> lock(sessionsMutex_);
        for (auto& slot : sessions_) slot->socket.shutdownBoth();
    }
    reapSessions(true);
    for (Socket& s : listeners_) s.close();
    MAIL_LOG(Info, "SERVER", "stopped");
}

}

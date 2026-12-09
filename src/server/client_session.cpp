#include <poll.h>

#include <cerrno>

#include "mail/logger.hpp"
#include "mail/net.hpp"
#include "mail/server.hpp"

namespace mail {
ClientSession::ClientSession(int clientSocket, std::unique_ptr<ProtocolHandler> handler, const ServerConfig& config,
                             uint64_t sessionId, std::string peer, const TlsContext* tls)
    : clientSocket_(clientSocket),
      tls_(tls),
      handler_(std::move(handler)),
      config_(config),
      sessionId_(sessionId),
      peer_(std::move(peer)) {}

void ClientSession::processCommands() {
    const char* proto = handler_->name();
    MAIL_LOG(Info, proto, "session " << sessionId_ << ": connection from " << peer_);
    if (!send(handler_->greeting())) {
        handler_->onDisconnect();
        return;
    }

    LineReader reader(clientSocket_, config_.maxLineBytes);
    std::string line;
    for (;;) {
        ReadStatus status = waitForInput(reader);
        if (status == ReadStatus::Ok) status = reader.readLine(line);
        if (status == ReadStatus::TooLong || status == ReadStatus::Timeout) {
            MAIL_LOG(Warn, proto, "session " << sessionId_ << ": " << toString(status) << ", closing");
            send(handler_->fatalReply(status == ReadStatus::Timeout ? "timeout" : "too_long"));
            handler_->onDisconnect();
            break;
        }
        if (status != ReadStatus::Ok) {
            handler_->onDisconnect();
            MAIL_LOG(Info, proto, "session " << sessionId_ << ": " << toString(status));
            break;
        }
        if (Logger::instance().enabled(LogLevel::Debug))
            MAIL_LOG(Debug, proto, "session " << sessionId_ << " C: " << handler_->loggable(line));

        ProtocolHandler::Reply reply = handler_->handleCommand(line);
        if (!reply.text.empty() && !send(reply.text)) {
            handler_->onDisconnect();
            MAIL_LOG(Info, proto, "session " << sessionId_ << ": send failed, peer gone");
            break;
        }
        if (reply.startTls && !upgradeToTls(reader)) {
            handler_->onDisconnect();
            break;
        }
        if (reply.close) {
            MAIL_LOG(Info, proto, "session " << sessionId_ << ": closed normally");
            break;
        }
    }

}

ReadStatus ClientSession::waitForInput(const LineReader& reader) {
    while (handler_->pushFd() >= 0 && reader.buffered() == 0) {
        pollfd fds[2] = {{clientSocket_, POLLIN, 0}, {handler_->pushFd(), POLLIN, 0}};
        int timeoutMs = config_.idleTimeoutSeconds > 0 ? config_.idleTimeoutSeconds * 1000 : -1;
        int ready = ::poll(fds, 2, timeoutMs);
        if (ready == 0) return ReadStatus::Timeout;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return ReadStatus::Error;
        }
        if (fds[1].revents & POLLIN) {
            std::string updates = handler_->pushUpdates();
            if (!updates.empty() && !send(updates)) return ReadStatus::Closed;
        }
        if (fds[0].revents) return ReadStatus::Ok;
    }
    return ReadStatus::Ok;
}

bool ClientSession::send(const std::string& text) {
    return channel_ ? channel_->writeAll(text) : sendAll(clientSocket_, text);
}

bool ClientSession::upgradeToTls(LineReader& reader) {
    const char* proto = handler_->name();
    size_t dropped = reader.discardBuffered();
    if (dropped > 0)
        MAIL_LOG(Warn, proto, "session " << sessionId_ << ": discarded " << dropped
                                         << " plain-text byte(s) sent before the TLS handshake");
    std::string error;
    channel_ = TlsChannel::accept(*tls_, clientSocket_, error);
    if (!channel_) {
        MAIL_LOG(Warn, proto, "session " << sessionId_ << ": " << error);
        return false;
    }
    reader.useTls(channel_.get());
    handler_->onTlsStarted();
    MAIL_LOG(Info, proto, "session " << sessionId_ << ": TLS started (" << channel_->summary() << ")");
    return true;
}

}

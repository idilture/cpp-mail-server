#include "mail/logger.hpp"
#include "mail/net.hpp"
#include "mail/server.hpp"

namespace mail {
ClientSession::ClientSession(int clientSocket, std::unique_ptr<ProtocolHandler> handler, const ServerConfig& config,
                             uint64_t sessionId, std::string peer)
    : clientSocket_(clientSocket),
      handler_(std::move(handler)),
      config_(config),
      sessionId_(sessionId),
      peer_(std::move(peer)) {}

void ClientSession::processCommands() {
    const char* proto = handler_->name();
    MAIL_LOG(Info, proto, "session " << sessionId_ << ": connection from " << peer_);
    if (!sendAll(clientSocket_, handler_->greeting())) {
        handler_->onDisconnect();
        return;
    }

    LineReader reader(clientSocket_, config_.maxLineBytes);
    std::string line;
    for (;;) {
        ReadStatus status = reader.readLine(line);
        if (status == ReadStatus::TooLong || status == ReadStatus::Timeout) {
            MAIL_LOG(Warn, proto, "session " << sessionId_ << ": " << toString(status) << ", closing");
            sendAll(clientSocket_, handler_->fatalReply(status == ReadStatus::Timeout ? "timeout" : "too_long"));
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
        if (!reply.text.empty() && !sendAll(clientSocket_, reply.text)) {
            handler_->onDisconnect();
            MAIL_LOG(Info, proto, "session " << sessionId_ << ": send failed, peer gone");
            break;
        }
        if (reply.close) {
            MAIL_LOG(Info, proto, "session " << sessionId_ << ": closed normally");
            break;
        }
    }

}

}

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "mail/config.hpp"
#include "mail/spam_filter.hpp"
#include "mail/storage.hpp"

namespace mail {
class TlsContext;

struct ServerContext {
    const ServerConfig& config;
    MailboxManager& mailboxes;
    const AccountStore& accounts;
    const SpamFilter& spamFilter;
    const TlsContext* tls = nullptr;
};

class ProtocolHandler {
public:
    struct Reply {
        std::string text;
        bool close = false;
        bool startTls = false;
    };
    virtual ~ProtocolHandler() = default;
    virtual const char* name() const = 0;
    virtual std::string greeting() = 0;
    virtual Reply handleCommand(const std::string& line) = 0;

    virtual std::string fatalReply(const std::string& reason) = 0;

    virtual void onDisconnect() {}

    virtual std::string loggable(const std::string& line) const { return line; }

    virtual int pushFd() const { return -1; }
    virtual std::string pushUpdates() { return {}; }

    virtual void onTlsStarted() { tlsActive_ = true; }
    bool tlsActive() const { return tlsActive_; }

protected:
    bool tlsActive_ = false;
};

class SMTPHandler : public ProtocolHandler {
public:
    enum class SMTPState { Connected, Greeted, MailFrom, RcptTo, Data };

    SMTPHandler(ServerContext& ctx, uint64_t sessionId);
    const char* name() const override { return "SMTP"; }
    std::string greeting() override;
    Reply handleCommand(const std::string& line) override;
    std::string fatalReply(const std::string& reason) override;
    void onDisconnect() override;
    std::string loggable(const std::string& line) const override;
    void onTlsStarted() override;
    SMTPState state() const { return state_; }

private:
    Reply handleDataLine(const std::string& line);
    std::string submitMessage();
    void resetTransaction();

    ServerContext& ctx_;
    uint64_t sessionId_;
    SMTPState state_ = SMTPState::Connected;
    std::string clientName_;
    std::string mailFrom_;
    std::vector<std::string> recipients_;
    std::string data_;
    bool overflow_ = false;
};

class POP3Handler : public ProtocolHandler {
public:
    enum class State { Authorization, Transaction };

    POP3Handler(ServerContext& ctx, uint64_t sessionId);
    const char* name() const override { return "POP3"; }
    std::string greeting() override;
    Reply handleCommand(const std::string& line) override;
    std::string fatalReply(const std::string& reason) override;
    void onDisconnect() override;
    std::string loggable(const std::string& line) const override;
    void onTlsStarted() override;

private:
    struct Entry {
        uint64_t id;
        uint64_t size;
        bool deleted = false;
    };
    Entry* entryFor(const std::string& arg, std::string& error);
    std::string listMessages(const std::string& arg);
    std::string retrieveMessage(const std::string& arg);
    std::string deleteMessage(const std::string& arg);
    Reply quit();

    ServerContext& ctx_;
    uint64_t sessionId_;
    State state_ = State::Authorization;
    std::string pendingUser_;
    std::string user_;
    std::vector<Entry> entries_;
    int failedLogins_ = 0;
};

class IMAPHandler : public ProtocolHandler {
public:
    enum class State { NotAuthenticated, Authenticated, Selected };

    IMAPHandler(ServerContext& ctx, uint64_t sessionId);
    const char* name() const override { return "IMAP"; }
    std::string greeting() override;
    Reply handleCommand(const std::string& line) override;
    std::string fatalReply(const std::string& reason) override;
    std::string loggable(const std::string& line) const override;
    int pushFd() const override { return watch_ ? watch_->fd() : -1; }
    std::string pushUpdates() override;

private:
    std::string selectFolder(const std::string& tag, const std::string& folder);
    std::string fetch(const std::string& tag, const std::vector<std::string>& args);
    std::string store(const std::string& tag, const std::vector<std::string>& args);
    std::string moveMessages(const std::string& tag, const std::vector<std::string>& args);
    std::string search(const std::string& tag, const std::vector<std::string>& args);
    std::string startIdle(const std::string& tag);
    Reply finishIdle(const std::string& line);
    std::string folderChanges();
    std::string markAsRead(size_t seq, bool read, std::string& error);
    void refreshSnapshot();

    ServerContext& ctx_;
    uint64_t sessionId_;
    State state_ = State::NotAuthenticated;
    std::string user_;
    std::string selectedFolder_;
    std::vector<uint64_t> snapshot_;
    std::unique_ptr<MailboxWatch> watch_;
    std::string idleTag_;
    std::map<uint64_t, bool> seenDuringIdle_;
};

bool tokenizeImap(const std::string& text, std::vector<std::string>& tokens, std::string& error);

bool parseSequenceSet(const std::string& spec, size_t count, std::vector<size_t>& out);
std::string quoteImap(const std::string& text);
}

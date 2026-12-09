#include "mail/logger.hpp"
#include "mail/message.hpp"
#include "mail/protocols.hpp"
#include "mail/strings.hpp"

namespace mail {
namespace {
constexpr int kMaxFailedLogins = 3;

std::string ok(const std::string& text) { return "+OK " + text + "\r\n"; }
std::string err(const std::string& text) { return "-ERR " + text + "\r\n"; }
}

POP3Handler::POP3Handler(ServerContext& ctx, uint64_t sessionId) : ctx_(ctx), sessionId_(sessionId) {}

std::string POP3Handler::greeting() { return ok("POP3-like server ready"); }

std::string POP3Handler::fatalReply(const std::string& reason) {
    return err(reason == "timeout" ? "idle timeout, closing connection" : "line too long, closing connection");
}

std::string POP3Handler::loggable(const std::string& line) const {
    return startsWithNoCase(line, "PASS") ? "PASS ********" : line;
}

void POP3Handler::onDisconnect() {
    size_t marked = 0;
    for (const Entry& e : entries_) marked += e.deleted ? 1 : 0;
    if (marked)
        MAIL_LOG(Info, "POP3", "session " << sessionId_ << " (" << user_ << "): connection lost before QUIT; "
                                          << marked << " deletion mark(s) discarded, mailbox unchanged");
}

POP3Handler::Entry* POP3Handler::entryFor(const std::string& arg, std::string& error) {
    if (arg.empty() || arg.size() > 9 || arg.find_first_not_of("0123456789") != std::string::npos) {
        error = "invalid message number";
        return nullptr;
    }
    size_t n = std::stoul(arg);
    if (n == 0 || n > entries_.size()) {
        error = "no such message";
        return nullptr;
    }
    Entry& e = entries_[n - 1];
    if (e.deleted) {
        error = "message " + arg + " already deleted";
        return nullptr;
    }
    return &e;
}

void POP3Handler::onTlsStarted() {
    ProtocolHandler::onTlsStarted();
    pendingUser_.clear();
}

ProtocolHandler::Reply POP3Handler::handleCommand(const std::string& line) {
    std::string trimmed = trim(line);
    std::string verb = toUpper(trimmed.substr(0, trimmed.find(' ')));
    std::string arg = trimmed.find(' ') == std::string::npos ? "" : trim(trimmed.substr(trimmed.find(' ') + 1));

    if (verb == "CAPA") {
        std::string out = ok("capability list follows") + "USER\r\nUIDL\r\n";
        if (state_ == State::Authorization && ctx_.tls && !tlsActive_) out += "STLS\r\n";
        return {out + ".\r\n", false};
    }
    if (verb == "STLS") {
        if (state_ != State::Authorization) return {err("STLS is only allowed before login"), false};
        if (tlsActive_) return {err("TLS already active"), false};
        if (!ctx_.tls) return {err("TLS not available"), false};
        return {ok("begin TLS negotiation"), false, true};
    }

    if (state_ == State::Authorization) {
        if ((verb == "USER" || verb == "PASS") && ctx_.config.requireTls && !tlsActive_)
            return {err("TLS required, send STLS first"), false};
        if (verb == "USER") {
            if (arg.empty()) return {err("syntax: USER name"), false};
            pendingUser_ = toLower(arg);
            return {ok("send PASS"), false};
        }
        if (verb == "PASS") {
            if (pendingUser_.empty()) return {err("send USER first"), false};
            if (!isValidUsername(pendingUser_) || !ctx_.accounts.authenticate(pendingUser_, arg)) {
                ++failedLogins_;
                MAIL_LOG(Warn, "POP3", "session " << sessionId_ << ": failed login for '" << pendingUser_ << "'");
                pendingUser_.clear();
                if (failedLogins_ >= kMaxFailedLogins) return {err("too many failed logins, closing"), true};
                return {err("invalid username or password"), false};
            }
            user_ = pendingUser_;
            state_ = State::Transaction;

            uint64_t total = 0;
            for (const MessageMeta& m : ctx_.mailboxes.getMessages(user_, "INBOX")) {
                entries_.push_back(Entry{m.id, m.size});
                total += m.size;
            }
            MAIL_LOG(Info, "POP3", "session " << sessionId_ << ": user '" << user_ << "' logged in, " << entries_.size()
                                              << " message(s) in INBOX");
            return {ok("maildrop has " + std::to_string(entries_.size()) + " message(s) (" + std::to_string(total) +
                       " octets)"),
                    false};
        }
        if (verb == "QUIT") return {ok("POP3-like server signing off"), true};
        if (verb.empty()) return {err("empty command"), false};
        if (verb == "STAT" || verb == "LIST" || verb == "RETR" || verb == "DELE" || verb == "RSET" ||
            verb == "UIDL" || verb == "NOOP")
            return {err("authenticate first (USER/PASS)"), false};
        return {err("unknown command"), false};
    }

    if (verb == "STAT") {
        size_t count = 0;
        uint64_t size = 0;
        for (const Entry& e : entries_)
            if (!e.deleted) {
                ++count;
                size += e.size;
            }
        return {ok(std::to_string(count) + " " + std::to_string(size)), false};
    }
    if (verb == "LIST" || verb == "UIDL") return {listMessages(verb + (arg.empty() ? "" : " " + arg)), false};
    if (verb == "RETR") return {retrieveMessage(arg), false};
    if (verb == "DELE") return {deleteMessage(arg), false};
    if (verb == "RSET") {
        for (Entry& e : entries_) e.deleted = false;
        return {ok("deletion marks cleared"), false};
    }
    if (verb == "NOOP") return {ok(""), false};
    if (verb == "QUIT") return quit();
    if (verb == "USER" || verb == "PASS") return {err("already authenticated"), false};
    return {err("unknown command"), false};
}

std::string POP3Handler::listMessages(const std::string& command) {
    bool uidl = startsWithNoCase(command, "UIDL");
    std::string arg = trim(command.substr(4));
    if (!arg.empty()) {
        std::string error;
        Entry* e = entryFor(arg, error);
        if (!e) return err(error);
        return ok(arg + " " + std::to_string(uidl ? e->id : e->size));
    }
    std::string out = ok("message listing follows");
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].deleted) continue;
        out += std::to_string(i + 1) + " " + std::to_string(uidl ? entries_[i].id : entries_[i].size) + "\r\n";
    }
    out += ".\r\n";
    return out;
}

std::string POP3Handler::retrieveMessage(const std::string& arg) {
    std::string error;
    Entry* e = entryFor(arg, error);
    if (!e) return err(error);
    MessageMeta meta;
    std::string raw;
    if (!ctx_.mailboxes.readMessage(user_, e->id, meta, raw, error)) return err("message unavailable: " + error);
    if (meta.folder != "INBOX") return err("message is no longer in INBOX (moved by another session)");

    std::string ignored;
    if (!ctx_.mailboxes.setRead(user_, e->id, true, ignored))
        MAIL_LOG(Warn, "POP3", "session " << sessionId_ << ": could not persist read state: " << ignored);

    return ok(std::to_string(raw.size()) + " octets") + dotStuff(raw) + ".\r\n";
}

std::string POP3Handler::deleteMessage(const std::string& arg) {
    std::string error;
    Entry* e = entryFor(arg, error);
    if (!e) return err(error);
    e->deleted = true;
    return ok("message " + arg + " marked for deletion (moved to TRASH after QUIT)");
}

ProtocolHandler::Reply POP3Handler::quit() {
    std::vector<uint64_t> ids;
    for (const Entry& e : entries_)
        if (e.deleted) ids.push_back(e.id);
    if (ids.empty()) return {ok("POP3-like server signing off (no changes)"), true};

    size_t moved = 0;
    std::string error;
    if (!ctx_.mailboxes.commitDeletions(user_, ids, moved, error)) {
        MAIL_LOG(Error, "POP3", "session " << sessionId_ << ": deletion commit failed after " << moved
                                           << " message(s): " << error);
        return {err("some deleted messages were not moved to TRASH (" + std::to_string(moved) + " of " +
                    std::to_string(ids.size()) + " committed)"),
                true};
    }
    for (Entry& e : entries_) e.deleted = false;
    MAIL_LOG(Info, "POP3", "session " << sessionId_ << " (" << user_ << "): QUIT committed, " << moved
                                      << " message(s) moved to TRASH");
    return {ok(std::to_string(moved) + " message(s) moved to TRASH; signing off"), true};
}

}

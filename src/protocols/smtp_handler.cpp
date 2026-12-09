#include <atomic>

#include "mail/logger.hpp"
#include "mail/message.hpp"
#include "mail/protocols.hpp"
#include "mail/strings.hpp"

namespace mail {
namespace {
constexpr size_t kMaxAttachments = 20;

std::string reply(int code, const std::string& text) { return std::to_string(code) + " " + text + "\r\n"; }

std::string parsePath(const std::string& arg) {
    std::string a = trim(arg);
    std::string address;
    if (!a.empty() && a[0] == '<') {
        size_t gt = a.find('>');
        if (gt == std::string::npos) return {};
        address = a.substr(1, gt - 1);
    } else {
        address = a.substr(0, a.find(' '));
    }
    address = toLower(trim(address));
    return isValidAddress(address) ? address : std::string();
}

std::string newDeliveryId() {
    static std::atomic<uint64_t> counter{0};
    return std::to_string(nowMillis()) + "." + std::to_string(++counter);
}

}

SMTPHandler::SMTPHandler(ServerContext& ctx, uint64_t sessionId) : ctx_(ctx), sessionId_(sessionId) {}

std::string SMTPHandler::greeting() {
    return reply(220, ctx_.config.domain + " Simple SMTP-like service ready");
}

std::string SMTPHandler::fatalReply(const std::string& reason) {
    if (reason == "timeout") return reply(421, "4.4.2 Idle timeout, closing connection");
    return reply(500, "5.5.2 Line too long, closing connection");
}

void SMTPHandler::onDisconnect() {
    if (state_ != SMTPState::Connected && state_ != SMTPState::Greeted)
        MAIL_LOG(Info, "SMTP", "session " << sessionId_ << ": client disconnected during an open transaction; nothing stored");
}

std::string SMTPHandler::loggable(const std::string& line) const {
    return state_ == SMTPState::Data ? "[message data]" : line;
}

void SMTPHandler::resetTransaction() {
    mailFrom_.clear();
    recipients_.clear();
    data_.clear();
    overflow_ = false;
    if (state_ != SMTPState::Connected) state_ = SMTPState::Greeted;
}

void SMTPHandler::onTlsStarted() {
    ProtocolHandler::onTlsStarted();
    state_ = SMTPState::Connected;
    clientName_.clear();
    resetTransaction();
}

ProtocolHandler::Reply SMTPHandler::handleCommand(const std::string& line) {
    if (state_ == SMTPState::Data) return handleDataLine(line);

    std::string trimmed = trim(line);
    std::string verb = toUpper(trimmed.substr(0, trimmed.find(' ')));
    std::string arg = trimmed.find(' ') == std::string::npos ? "" : trim(trimmed.substr(trimmed.find(' ') + 1));

    if (verb.empty()) return {reply(500, "5.5.2 Empty command"), false};

    if (verb == "HELO" || verb == "EHLO") {
        if (arg.empty()) return {reply(501, "5.5.4 Syntax: " + verb + " <hostname>"), false};
        state_ = SMTPState::Greeted;
        resetTransaction();
        clientName_ = arg;
        if (verb == "EHLO") {
            std::vector<std::string> lines = {ctx_.config.domain + " Hello " + arg,
                                              "SIZE " + std::to_string(ctx_.config.maxMessageBytes)};
            if (ctx_.tls && !tlsActive_) lines.push_back("STARTTLS");
            std::string out;
            for (size_t i = 0; i < lines.size(); ++i)
                out += std::string(i + 1 < lines.size() ? "250-" : "250 ") + lines[i] + "\r\n";
            return {out, false};
        }
        return {reply(250, ctx_.config.domain + " Hello " + arg), false};
    }
    if (verb == "QUIT") {
        state_ = SMTPState::Connected;
        return {reply(221, "2.0.0 " + ctx_.config.domain + " closing connection"), true};
    }
    if (verb == "NOOP") return {reply(250, "2.0.0 OK"), false};
    if (verb == "STARTTLS") {
        if (!arg.empty()) return {reply(501, "5.5.4 Syntax: STARTTLS (no arguments)"), false};
        if (tlsActive_) return {reply(503, "5.5.1 TLS already active"), false};
        if (!ctx_.tls) return {reply(454, "4.7.0 TLS not available"), false};
        if (state_ != SMTPState::Greeted)
            return {reply(503, state_ == SMTPState::Connected ? "5.5.1 Send EHLO first"
                                                              : "5.5.1 Finish the current transaction first"),
                    false};
        return {reply(220, "2.0.0 Ready to start TLS"), false, true};
    }
    if (verb == "RSET") {
        resetTransaction();
        return {reply(250, "2.0.0 Reset OK"), false};
    }
    if (verb == "MAIL") {
        if (state_ == SMTPState::Connected) return {reply(503, "5.5.1 Send HELO/EHLO first"), false};
        if (state_ != SMTPState::Greeted) return {reply(503, "5.5.1 Nested MAIL command"), false};
        if (ctx_.config.requireTls && !tlsActive_)
            return {reply(530, "5.7.0 Must issue a STARTTLS command first"), false};
        if (!startsWithNoCase(arg, "FROM:")) return {reply(501, "5.5.4 Syntax: MAIL FROM:<address>"), false};
        std::string from = parsePath(arg.substr(5));
        if (from.empty()) return {reply(501, "5.1.7 Invalid sender address"), false};
        mailFrom_ = from;
        state_ = SMTPState::MailFrom;
        return {reply(250, "2.1.0 Sender <" + from + "> OK"), false};
    }
    if (verb == "RCPT") {
        if (state_ != SMTPState::MailFrom && state_ != SMTPState::RcptTo)
            return {reply(503, "5.5.1 Need MAIL command first"), false};
        if (!startsWithNoCase(arg, "TO:")) return {reply(501, "5.5.4 Syntax: RCPT TO:<address>"), false};
        std::string to = parsePath(arg.substr(3));
        if (to.empty()) return {reply(501, "5.1.3 Invalid recipient address"), false};
        if (domainPart(to) != ctx_.config.domain || !ctx_.accounts.exists(localPart(to)))
            return {reply(550, "5.1.1 <" + to + ">: no such user here (relaying is not supported)"), false};
        if (recipients_.size() >= ctx_.config.maxRecipients) return {reply(452, "4.5.3 Too many recipients"), false};
        bool duplicate = false;
        for (const std::string& r : recipients_) duplicate |= (r == to);
        if (!duplicate) recipients_.push_back(to);
        state_ = SMTPState::RcptTo;
        return {reply(250, "2.1.5 Recipient <" + to + "> OK"), false};
    }
    if (verb == "DATA") {
        if (state_ != SMTPState::RcptTo)
            return {reply(503, state_ == SMTPState::Connected ? "5.5.1 Send HELO/EHLO first"
                                                              : "5.5.1 Need RCPT command first"),
                    false};
        if (!arg.empty()) return {reply(501, "5.5.4 Syntax: DATA (no arguments)"), false};
        state_ = SMTPState::Data;
        data_.clear();
        overflow_ = false;
        return {reply(354, "End data with <CR><LF>.<CR><LF>"), false};
    }
    if (verb == "VRFY" || verb == "EXPN" || verb == "AUTH" || verb == "TURN")
        return {reply(502, "5.5.1 Command not implemented"), false};
    return {reply(500, "5.5.2 Unknown command '" + verb.substr(0, 20) + "'"), false};
}

ProtocolHandler::Reply SMTPHandler::handleDataLine(const std::string& line) {
    if (line == ".") {
        std::string result = submitMessage();
        resetTransaction();
        return {result, false};
    }

    size_t skip = (!line.empty() && line[0] == '.') ? 1 : 0;
    if (!overflow_) {
        if (data_.size() + line.size() + 2 - skip > ctx_.config.maxMessageBytes) {
            overflow_ = true;
            data_.clear();
            data_.shrink_to_fit();
        } else {
            data_.append(line, skip, std::string::npos);
            data_ += "\r\n";
        }
    }
    return {"", false};
}

std::string SMTPHandler::submitMessage() {
    if (overflow_) {
        MAIL_LOG(Warn, "SMTP", "session " << sessionId_ << ": rejected oversize message");
        return reply(552, "5.3.4 Message exceeds the maximum size of " + std::to_string(ctx_.config.maxMessageBytes) +
                              " bytes");
    }

    ParsedMessage parsed;
    std::string error;
    if (!parseMessage(data_, parsed, error)) {
        MAIL_LOG(Warn, "SMTP", "session " << sessionId_ << ": validation failed: " << error);
        return reply(554, "5.6.0 Message rejected by validation: " + error);
    }
    std::string fromHeader = extractAddress(parsed.header("From"));
    if (!isValidAddress(fromHeader)) return reply(554, "5.6.0 Message rejected by validation: missing or invalid From header");
    if (parsed.attachments.size() > kMaxAttachments)
        return reply(554, "5.6.0 Message rejected by validation: more than " + std::to_string(kMaxAttachments) +
                              " attachments");

    SpamResult spam = ctx_.spamFilter.analyze(parsed.header("Subject"), parsed.body);
    const std::string folder = spam.isSpam ? "JUNK" : "INBOX";

    MessageMeta base;
    base.deliveryId = newDeliveryId();
    base.sender = mailFrom_;
    base.recipients = recipients_;
    base.subject = parsed.header("Subject").substr(0, 300);
    base.date = parsed.header("Date").empty() ? currentDateRfc() : parsed.header("Date");
    base.spamScore = spam.score;
    base.isSpam = spam.isSpam;
    base.spamRules = spam.summary();
    for (const Attachment& a : parsed.attachments)
        base.attachments.push_back(AttachmentMeta{a.filename, a.contentType, a.data.size()});

    std::vector<std::pair<std::string, uint64_t>> stored;
    auto rollback = [&] {
        for (const auto& [user, id] : stored) ctx_.mailboxes.removeMessage(user, id);
    };
    for (const std::string& rcpt : recipients_) {
        MessageMeta copy = base;
        copy.owner = localPart(rcpt);
        copy.folder = folder;
        copy.isRead = false;
        if (!ctx_.mailboxes.storeMessage(copy, data_, error)) {
            MAIL_LOG(Error, "SMTP", "session " << sessionId_ << ": storage failure for " << rcpt << ": " << error);
            rollback();
            return reply(451, "4.3.0 Local storage error; message not accepted");
        }
        stored.emplace_back(copy.owner, copy.id);
    }
    std::string senderUser = localPart(mailFrom_);
    if (domainPart(mailFrom_) == ctx_.config.domain && ctx_.accounts.exists(senderUser)) {
        MessageMeta copy = base;
        copy.owner = senderUser;
        copy.folder = "SENT";
        copy.isRead = true;
        if (!ctx_.mailboxes.storeMessage(copy, data_, error)) {
            MAIL_LOG(Error, "SMTP", "session " << sessionId_ << ": storage failure for SENT copy: " << error);
            rollback();
            return reply(451, "4.3.0 Local storage error; message not accepted");
        }
        stored.emplace_back(copy.owner, copy.id);
    }

    MAIL_LOG(Info, "SMTP", "session " << sessionId_ << ": delivery " << base.deliveryId << " from <" << mailFrom_
                                      << "> to " << recipients_.size() << " recipient(s), " << data_.size()
                                      << " bytes, " << parsed.attachments.size() << " attachment(s), spam score "
                                      << formatDouble(spam.score) << " -> " << folder << " [" << spam.summary() << "]");
    return reply(250, "2.0.0 OK queued as " + base.deliveryId + " (spam score " + formatDouble(spam.score) + "/" +
                          formatDouble(ctx_.spamFilter.threshold()) + " -> " + folder + ")");
}

}

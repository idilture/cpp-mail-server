#include <algorithm>
#include <set>

#include "mail/logger.hpp"
#include "mail/protocols.hpp"
#include "mail/strings.hpp"

namespace mail {
bool tokenizeImap(const std::string& text, std::vector<std::string>& tokens, std::string& error) {
    tokens.clear();
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        if (text[i] == '"') {
            std::string token;
            ++i;
            bool closed = false;
            while (i < n) {
                char c = text[i++];
                if (c == '\\' && i < n) {
                    token += text[i++];
                } else if (c == '"') {
                    closed = true;
                    break;
                } else {
                    token += c;
                }
            }
            if (!closed) {
                error = "unterminated quoted string";
                return false;
            }
            tokens.push_back(token);
        } else if (text[i] == '(') {
            size_t start = i;
            int depth = 0;
            for (; i < n; ++i) {
                if (text[i] == '(') ++depth;
                if (text[i] == ')' && --depth == 0) break;
            }
            if (i >= n) {
                error = "unbalanced parenthesis";
                return false;
            }
            ++i;
            tokens.push_back(text.substr(start, i - start));
        } else {
            size_t start = i;
            while (i < n && text[i] != ' ') ++i;
            tokens.push_back(text.substr(start, i - start));
        }
    }
    return true;
}

bool parseSequenceSet(const std::string& spec, size_t count, std::vector<size_t>& out) {
    out.clear();
    if (count == 0 || spec.empty()) return false;
    auto number = [&](const std::string& s, size_t& v) {
        if (s == "*") {
            v = count;
            return true;
        }
        if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789") != std::string::npos) return false;
        v = std::stoul(s);
        return v >= 1 && v <= count;
    };
    for (const std::string& part : split(spec, ',')) {
        size_t colon = part.find(':');
        size_t a = 0, b = 0;
        if (colon == std::string::npos) {
            if (!number(part, a)) return false;
            b = a;
        } else if (!number(part.substr(0, colon), a) || !number(part.substr(colon + 1), b)) {
            return false;
        }
        if (a > b) std::swap(a, b);
        for (size_t k = a; k <= b; ++k) out.push_back(k);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}

std::string quoteImap(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += (c == '\r' || c == '\n') ? ' ' : c;
    }
    return out + "\"";
}

namespace {
std::string flagsOf(const MessageMeta& m) { return m.isRead ? "(\\Seen)" : "()"; }
}

IMAPHandler::IMAPHandler(ServerContext& ctx, uint64_t sessionId) : ctx_(ctx), sessionId_(sessionId) {}

std::string IMAPHandler::greeting() { return "* OK IMAP-like server ready\r\n"; }

std::string IMAPHandler::fatalReply(const std::string& reason) {
    return "* BYE " + std::string(reason == "timeout" ? "Idle timeout" : "Line too long") + ", closing connection\r\n";
}

std::string IMAPHandler::loggable(const std::string& line) const {
    std::vector<std::string> t;
    std::string e;
    if (tokenizeImap(line, t, e) && t.size() >= 2 && equalsNoCase(t[1], "LOGIN"))
        return t[0] + " LOGIN " + (t.size() > 2 ? t[2] : "") + " ********";
    return line;
}

void IMAPHandler::refreshSnapshot() {
    snapshot_.clear();
    for (const MessageMeta& m : ctx_.mailboxes.getMessages(user_, selectedFolder_)) snapshot_.push_back(m.id);
}

ProtocolHandler::Reply IMAPHandler::handleCommand(const std::string& line) {
    if (watch_) return finishIdle(line);

    std::vector<std::string> tokens;
    std::string error;
    if (!tokenizeImap(line, tokens, error)) return {"* BAD " + error + "\r\n", false};
    if (tokens.size() < 2) return {"* BAD missing tag or command\r\n", false};
    const std::string tag = tokens[0];
    const std::string command = toUpper(tokens[1]);
    std::vector<std::string> args(tokens.begin() + 2, tokens.end());
    auto tagged = [&](const std::string& status, const std::string& text) {
        return tag + " " + status + " " + text + "\r\n";
    };

    if (command == "CAPABILITY") {
        std::string caps = "IMAP4rev2-SUBSET MOVE SEARCH IDLE";
        if (state_ == State::NotAuthenticated && ctx_.tls && !tlsActive_) caps += " STARTTLS";
        if (ctx_.config.requireTls && !tlsActive_) caps += " LOGINDISABLED";
        return {"* CAPABILITY " + caps + "\r\n" + tagged("OK", "CAPABILITY completed"), false};
    }
    if (command == "STARTTLS") {
        if (state_ != State::NotAuthenticated) return {tagged("BAD", "STARTTLS is only allowed before LOGIN"), false};
        if (tlsActive_) return {tagged("BAD", "TLS already active"), false};
        if (!ctx_.tls) return {tagged("NO", "TLS not available"), false};
        return {tagged("OK", "Begin TLS negotiation now"), false, true};
    }
    if (command == "LOGOUT") return {"* BYE IMAP-like server logging out\r\n" + tagged("OK", "LOGOUT completed"), true};
    if (command == "NOOP") {
        if (state_ != State::Selected) return {tagged("OK", "NOOP completed"), false};
        refreshSnapshot();
        return {"* " + std::to_string(snapshot_.size()) + " EXISTS\r\n" + tagged("OK", "NOOP completed"), false};
    }

    if (command == "LOGIN") {
        if (state_ != State::NotAuthenticated) return {tagged("BAD", "already authenticated"), false};
        if (args.size() != 2) return {tagged("BAD", "syntax: LOGIN user password"), false};
        if (ctx_.config.requireTls && !tlsActive_)
            return {tagged("NO", "[PRIVACYREQUIRED] use STARTTLS before LOGIN"), false};
        std::string user = toLower(args[0]);
        if (!isValidUsername(user) || !ctx_.accounts.authenticate(user, args[1])) {
            MAIL_LOG(Warn, "IMAP", "session " << sessionId_ << ": failed login for '" << user << "'");
            return {tagged("NO", "[AUTHENTICATIONFAILED] invalid username or password"), false};
        }
        user_ = user;
        state_ = State::Authenticated;
        MAIL_LOG(Info, "IMAP", "session " << sessionId_ << ": user '" << user_ << "' logged in");
        return {tagged("OK", "LOGIN completed"), false};
    }
    if (state_ == State::NotAuthenticated) return {tagged("BAD", "command not allowed before LOGIN"), false};

    if (command == "LIST") {
        std::string out;
        for (const std::string& f : kFolders) out += "* LIST () \"/\" " + f + "\r\n";
        return {out + tagged("OK", "LIST completed"), false};
    }
    if (command == "STATUS") {
        if (args.empty()) return {tagged("BAD", "syntax: STATUS folder"), false};
        std::string folder = normalizeFolder(args[0]);
        if (!isValidFolder(folder)) return {tagged("NO", "no such folder"), false};
        FolderStatus s = ctx_.mailboxes.status(user_, folder);
        return {"* STATUS " + folder + " (MESSAGES " + std::to_string(s.total) + " UNSEEN " +
                    std::to_string(s.unseen) + ")\r\n" + tagged("OK", "STATUS completed"),
                false};
    }
    if (command == "SELECT" || command == "EXAMINE") {
        if (args.size() != 1) return {tagged("BAD", "syntax: SELECT folder"), false};
        return {selectFolder(tag, args[0]), false};
    }
    if (command == "CLOSE" || command == "UNSELECT") {
        if (state_ != State::Selected) return {tagged("BAD", "no folder selected"), false};
        state_ = State::Authenticated;
        selectedFolder_.clear();
        snapshot_.clear();
        return {tagged("OK", command + " completed"), false};
    }

    if (command == "FETCH" || command == "STORE" || command == "MOVE" || command == "SEARCH" || command == "IDLE") {
        if (state_ != State::Selected) return {tagged("BAD", "no folder selected (use SELECT)"), false};
        if (command == "IDLE") return {startIdle(tag), false};
        if (command == "FETCH") return {fetch(tag, args), false};
        if (command == "STORE") return {store(tag, args), false};
        if (command == "SEARCH") return {search(tag, args), false};
        return {moveMessages(tag, args), false};
    }
    return {tagged("BAD", "unknown command '" + command.substr(0, 20) + "'"), false};
}

std::string IMAPHandler::selectFolder(const std::string& tag, const std::string& folderArg) {
    std::string folder = normalizeFolder(folderArg);
    if (!isValidFolder(folder)) {
        state_ = State::Authenticated;
        return tag + " NO no such folder '" + folderArg + "'\r\n";
    }
    selectedFolder_ = folder;
    state_ = State::Selected;
    refreshSnapshot();
    FolderStatus s = ctx_.mailboxes.status(user_, folder);
    return "* FLAGS (\\Seen)\r\n* " + std::to_string(snapshot_.size()) + " EXISTS\r\n* OK [UNSEEN " +
           std::to_string(s.unseen) + "] unseen messages\r\n" + tag + " OK [READ-WRITE] SELECT " + folder +
           " completed\r\n";
}

std::string IMAPHandler::fetch(const std::string& tag, const std::vector<std::string>& args) {
    if (args.size() != 2) return tag + " BAD syntax: FETCH sequence-set SUMMARY|FLAGS|BODY\r\n";
    std::vector<size_t> seqs;
    if (!parseSequenceSet(args[0], snapshot_.size(), seqs)) return tag + " BAD invalid sequence set\r\n";
    std::string item = toUpper(args[1]);
    if (item == "BODY[]" || item == "RFC822") item = "BODY";
    if (item != "SUMMARY" && item != "FLAGS" && item != "BODY") return tag + " BAD unsupported FETCH item\r\n";

    std::string out;
    for (size_t seq : seqs) {
        uint64_t id = snapshot_[seq - 1];
        MessageMeta meta;
        std::string raw, error;
        bool present = ctx_.mailboxes.getMeta(user_, id, meta) && meta.folder == selectedFolder_;
        if (!present) {
            out += "* OK [EXPIRED] message " + std::to_string(seq) + " is no longer in " + selectedFolder_ + "\r\n";
            continue;
        }
        std::string prefix = "* " + std::to_string(seq) + " FETCH (UID " + std::to_string(id) + " ";
        if (item == "FLAGS") {
            out += prefix + "FLAGS " + flagsOf(meta) + ")\r\n";
        } else if (item == "SUMMARY") {
            std::vector<std::string> names;
            for (const AttachmentMeta& a : meta.attachments)
                names.push_back(a.filename + ":" + std::to_string(a.size));
            out += prefix + "FLAGS " + flagsOf(meta) + " SIZE " + std::to_string(meta.size) + " FROM " +
                   quoteImap(meta.sender) + " SUBJECT " + quoteImap(meta.subject) + " DATE " + quoteImap(meta.date) +
                   " SPAM " + formatDouble(meta.spamScore) + " ATTACHMENTS " + std::to_string(meta.attachments.size()) +
                   " FILES " + quoteImap(join(names, ",")) + " RULES " + quoteImap(meta.spamRules) + ")\r\n";
        } else {
            if (!ctx_.mailboxes.readMessage(user_, id, meta, raw, error)) {
                out += "* OK [EXPIRED] message " + std::to_string(seq) + " is unavailable\r\n";
                continue;
            }

            ctx_.mailboxes.setRead(user_, id, true, error);

            out += prefix + "FLAGS (\\Seen) BODY[] {" + std::to_string(raw.size()) + "}\r\n" + raw + ")\r\n";
        }
    }
    return out + tag + " OK FETCH completed\r\n";
}

std::string IMAPHandler::markAsRead(size_t seq, bool read, std::string& error) {
    uint64_t id = snapshot_[seq - 1];
    MessageMeta meta;
    if (!ctx_.mailboxes.getMeta(user_, id, meta) || meta.folder != selectedFolder_) {
        error = "message " + std::to_string(seq) + " is no longer in " + selectedFolder_;
        return {};
    }
    if (!ctx_.mailboxes.setRead(user_, id, read, error)) return {};
    return "* " + std::to_string(seq) + " FETCH (UID " + std::to_string(id) + " FLAGS " +
           (read ? "(\\Seen)" : "()") + ")\r\n";
}

std::string IMAPHandler::store(const std::string& tag, const std::vector<std::string>& args) {
    if (args.size() != 3) return tag + " BAD syntax: STORE sequence-set +FLAGS|-FLAGS (\\Seen)\r\n";
    std::vector<size_t> seqs;
    if (!parseSequenceSet(args[0], snapshot_.size(), seqs)) return tag + " BAD invalid sequence set\r\n";
    std::string mode = toUpper(args[1]);
    if (mode.size() > 7 && mode.compare(mode.size() - 7, 7, ".SILENT") == 0) mode.resize(mode.size() - 7);
    std::string flags = args[2];
    if (!flags.empty() && flags.front() == '(') flags = flags.substr(1, flags.size() - 2);
    flags = trim(flags);
    bool hasSeen = equalsNoCase(flags, "\\Seen");
    if (!hasSeen && !flags.empty()) return tag + " BAD only the \\Seen flag is supported\r\n";

    bool read;
    if (mode == "+FLAGS") read = true;
    else if (mode == "-FLAGS") read = false;
    else if (mode == "FLAGS") read = hasSeen;
    else return tag + " BAD expected +FLAGS, -FLAGS or FLAGS\r\n";
    if (mode != "FLAGS" && !hasSeen) return tag + " BAD missing \\Seen flag\r\n";

    std::string out;
    for (size_t seq : seqs) {
        std::string error;
        std::string line = markAsRead(seq, read, error);
        if (line.empty()) return out + tag + " NO STORE failed: " + error + "\r\n";
        out += line;
    }
    return out + tag + " OK STORE completed\r\n";
}

std::string IMAPHandler::moveMessages(const std::string& tag, const std::vector<std::string>& args) {
    if (args.size() != 2) return tag + " BAD syntax: MOVE sequence-set folder\r\n";
    std::vector<size_t> seqs;
    if (!parseSequenceSet(args[0], snapshot_.size(), seqs)) return tag + " BAD invalid sequence set\r\n";
    std::string target = normalizeFolder(args[1]);
    if (!isValidFolder(target)) return tag + " NO [TRYCREATE] no such folder '" + args[1] + "'\r\n";
    if (target == selectedFolder_) return tag + " NO message is already in " + target + "\r\n";

    std::string out;

    for (auto it = seqs.rbegin(); it != seqs.rend(); ++it) {
        size_t seq = *it;
        std::string error;
        if (!ctx_.mailboxes.moveMessage(user_, snapshot_[seq - 1], target, error, selectedFolder_))
            return out + tag + " NO MOVE failed for message " + std::to_string(seq) + ": " + error + "\r\n";
        snapshot_.erase(snapshot_.begin() + static_cast<long>(seq - 1));
        out += "* " + std::to_string(seq) + " EXPUNGE\r\n";
    }
    MAIL_LOG(Info, "IMAP", "session " << sessionId_ << " (" << user_ << "): moved " << seqs.size() << " message(s) "
                                      << selectedFolder_ << " -> " << target);
    return out + tag + " OK MOVE completed\r\n";
}

std::string IMAPHandler::search(const std::string& tag, const std::vector<std::string>& args) {
    if (args.empty()) return tag + " BAD syntax: SEARCH ALL|SEEN|UNSEEN|FROM text|SUBJECT text\r\n";

    struct Rule {
        std::string key;
        std::string text;
    };
    std::vector<Rule> rules;
    for (size_t i = 0; i < args.size(); ++i) {
        std::string key = toUpper(args[i]);
        if (key == "ALL" || key == "SEEN" || key == "UNSEEN") {
            rules.push_back({key, ""});
        } else if (key == "FROM" || key == "SUBJECT") {
            if (i + 1 >= args.size()) return tag + " BAD " + key + " needs a search text\r\n";
            rules.push_back({key, toLower(args[++i])});
        } else {
            return tag + " BAD unsupported search key '" + args[i].substr(0, 20) + "'\r\n";
        }
    }

    std::string found;
    for (size_t seq = 1; seq <= snapshot_.size(); ++seq) {
        MessageMeta meta;
        if (!ctx_.mailboxes.getMeta(user_, snapshot_[seq - 1], meta) || meta.folder != selectedFolder_) continue;
        bool match = true;
        for (const Rule& r : rules) {
            if (r.key == "SEEN") match = match && meta.isRead;
            if (r.key == "UNSEEN") match = match && !meta.isRead;
            if (r.key == "FROM") match = match && toLower(meta.sender).find(r.text) != std::string::npos;
            if (r.key == "SUBJECT") match = match && toLower(meta.subject).find(r.text) != std::string::npos;
        }
        if (match) found += " " + std::to_string(seq);
    }
    return "* SEARCH" + found + "\r\n" + tag + " OK SEARCH completed\r\n";
}

std::string IMAPHandler::startIdle(const std::string& tag) {
    watch_ = std::make_unique<MailboxWatch>(ctx_.mailboxes, user_);
    if (watch_->fd() < 0) {
        watch_.reset();
        return tag + " NO cannot start IDLE right now\r\n";
    }
    idleTag_ = tag;
    seenDuringIdle_.clear();
    for (uint64_t id : snapshot_) {
        MessageMeta meta;
        if (ctx_.mailboxes.getMeta(user_, id, meta)) seenDuringIdle_[id] = meta.isRead;
    }
    MAIL_LOG(Info, "IMAP", "session " << sessionId_ << " (" << user_ << "): idling on " << selectedFolder_);
    return "+ idling\r\n" + folderChanges();
}

ProtocolHandler::Reply IMAPHandler::finishIdle(const std::string& line) {
    std::string out = folderChanges();
    std::string tag = idleTag_;
    watch_.reset();
    idleTag_.clear();
    if (equalsNoCase(trim(line), "DONE")) return {out + tag + " OK IDLE terminated\r\n", false};
    return {out + tag + " BAD expected DONE, IDLE terminated\r\n", false};
}

std::string IMAPHandler::pushUpdates() {
    if (!watch_) return {};
    watch_->drain();
    return folderChanges();
}

std::string IMAPHandler::folderChanges() {
    std::map<uint64_t, MessageMeta> now;
    for (MessageMeta& m : ctx_.mailboxes.getMessages(user_, selectedFolder_)) now[m.id] = std::move(m);

    std::string out;
    for (size_t i = snapshot_.size(); i-- > 0;) {
        if (now.count(snapshot_[i])) continue;
        out += "* " + std::to_string(i + 1) + " EXPUNGE\r\n";
        seenDuringIdle_.erase(snapshot_[i]);
        snapshot_.erase(snapshot_.begin() + static_cast<long>(i));
    }

    for (size_t i = 0; i < snapshot_.size(); ++i) {
        const MessageMeta& m = now[snapshot_[i]];
        auto it = seenDuringIdle_.find(m.id);
        if (it == seenDuringIdle_.end() || it->second == m.isRead) continue;
        it->second = m.isRead;
        out += "* " + std::to_string(i + 1) + " FETCH (UID " + std::to_string(m.id) + " FLAGS " + flagsOf(m) + ")\r\n";
    }

    std::set<uint64_t> known(snapshot_.begin(), snapshot_.end());
    std::string arrivals;
    for (const auto& [id, m] : now) {
        if (known.count(id)) continue;
        snapshot_.push_back(id);
        seenDuringIdle_[id] = m.isRead;
        arrivals += "* OK New mail from " + m.sender + ": " + quoteImap(m.subject) + "\r\n";
    }
    if (!arrivals.empty()) out += "* " + std::to_string(snapshot_.size()) + " EXISTS\r\n" + arrivals;
    return out;
}

}

#include <cstdio>

#include "mail/client.hpp"
#include "mail/protocols.hpp"
#include "mail/strings.hpp"

namespace mail {
std::string imapQuote(const std::string& text) { return quoteImap(text); }

bool ImapClient::connect(const std::string& host, uint16_t port, std::string& error) {
    if (!conn_.open(host, port, error)) return false;
    std::string line;
    if (!conn_.readLine(line) || line.rfind("* OK", 0) != 0) {
        error = "unexpected greeting: " + line;
        conn_.close();
        return false;
    }
    conn_.trace("S: " + line);
    return true;
}

std::string ImapClient::nextTag() {
    char tagBuf[16];
    std::snprintf(tagBuf, sizeof tagBuf, "A%03d", nextTag_++);
    return tagBuf;
}

ImapResponse ImapClient::command(const std::string& commandWithoutTag) {
    const std::string tag = nextTag();
    std::string full = tag + " " + commandWithoutTag;
    if (startsWithNoCase(commandWithoutTag, "LOGIN ")) {
        conn_.trace("C: " + tag + " LOGIN ... ********");
        if (!conn_.sendRaw(full + "\r\n")) return {};
    } else if (!conn_.sendLine(full)) {
        return {};
    }
    return readResponse(tag);
}

ImapResponse ImapClient::readResponse(const std::string& tag) {
    ImapResponse resp;
    std::string line;
    for (;;) {
        if (!conn_.readLine(line)) {
            resp.text = "connection closed";
            return resp;
        }
        if (line.rfind(tag + " ", 0) == 0) {
            conn_.trace("S: " + line);
            std::string rest = line.substr(tag.size() + 1);
            size_t sp = rest.find(' ');
            resp.status = rest.substr(0, sp);
            resp.text = sp == std::string::npos ? "" : rest.substr(sp + 1);
            return resp;
        }
        if (line.rfind("* ", 0) != 0) {
            resp.untagged.push_back(line);
            continue;
        }
        std::string untagged = line.substr(2);

        if (!untagged.empty() && untagged.back() == '}') {
            size_t open = untagged.rfind('{');
            if (open != std::string::npos) {
                size_t n = std::stoull(untagged.substr(open + 1, untagged.size() - open - 2));
                std::string literal, tail;
                if (!conn_.readExact(n, literal) || !conn_.readLine(tail)) {
                    resp.text = "connection closed during literal";
                    return resp;
                }
                conn_.trace("S: * " + untagged + " [" + std::to_string(n) + " bytes]" + tail);
                resp.literals.push_back(std::move(literal));
                resp.untagged.push_back(untagged + tail);
                continue;
            }
        }
        conn_.trace("S: " + line);
        resp.untagged.push_back(untagged);
    }

}

bool ImapClient::startTls(const std::string& caFile, std::string& error) {
    ImapResponse r = command("STARTTLS");
    if (!r.ok()) {
        error = "STARTTLS refused: " + r.status + " " + r.text;
        return false;
    }
    return conn_.startTls(caFile, error);
}

ImapResponse ImapClient::login(const std::string& user, const std::string& password) {
    return command("LOGIN " + imapQuote(user) + " " + imapQuote(password));
}

ImapResponse ImapClient::select(const std::string& folder, size_t* exists) {
    ImapResponse r = command("SELECT " + folder);
    if (exists) {
        *exists = 0;
        for (const std::string& u : r.untagged) {
            size_t pos = u.find(" EXISTS");
            if (pos != std::string::npos) *exists = std::stoul(u.substr(0, pos));
        }
    }
    return r;
}

bool parseImapSummary(const std::string& untagged, ImapSummary& out) {
    out = ImapSummary{};
    size_t fetch = untagged.find(" FETCH (");
    if (fetch == std::string::npos || untagged.back() != ')') return false;
    try {
        out.seq = std::stoul(untagged.substr(0, fetch));
        std::string inner = untagged.substr(fetch + 8, untagged.size() - fetch - 9);
        std::vector<std::string> t;
        std::string err;
        if (!tokenizeImap(inner, t, err)) return false;
        for (size_t i = 0; i + 1 < t.size(); i += 2) {
            const std::string& k = t[i];
            const std::string& v = t[i + 1];
            if (k == "UID") out.uid = std::stoull(v);
            else if (k == "FLAGS") out.seen = v.find("\\Seen") != std::string::npos;
            else if (k == "SIZE") out.size = std::stoull(v);
            else if (k == "FROM") out.from = v;
            else if (k == "SUBJECT") out.subject = v;
            else if (k == "DATE") out.date = v;
            else if (k == "SPAM") out.spam = std::stod(v);
            else if (k == "ATTACHMENTS") out.attachments = std::stoi(v);
            else if (k == "FILES") out.files = v;
            else if (k == "RULES") out.rules = v;
        }
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

std::vector<ImapSummary> ImapClient::summaries(const std::string& set) {
    std::vector<ImapSummary> out;
    ImapResponse r = command("FETCH " + set + " SUMMARY");
    for (const std::string& u : r.untagged) {
        ImapSummary s;
        if (parseImapSummary(u, s)) out.push_back(s);
    }
    return out;
}

bool ImapClient::fetchBody(size_t seq, std::string& raw) {
    ImapResponse r = command("FETCH " + std::to_string(seq) + " BODY");
    if (!r.ok() || r.literals.empty()) return false;
    raw = r.literals.front();
    return true;
}

std::vector<size_t> ImapClient::search(const std::string& criteria) {
    std::vector<size_t> out;
    ImapResponse r = command("SEARCH " + criteria);
    for (const std::string& u : r.untagged) {
        if (!startsWithNoCase(u, "SEARCH")) continue;
        for (const std::string& n : split(trim(u.substr(6)), ' '))
            if (!n.empty()) out.push_back(std::stoul(n));
    }
    return out;
}

bool ImapClient::startIdle() {
    const std::string tag = nextTag();
    if (!conn_.sendLine(tag + " IDLE")) return false;
    std::string line;
    if (!conn_.readLine(line)) return false;
    conn_.trace("S: " + line);
    if (line.rfind("+", 0) != 0) return false;
    idleTag_ = tag;
    return true;
}

bool ImapClient::waitForUpdates(int timeoutMs, std::vector<std::string>& updates) {
    if (idleTag_.empty()) return false;
    int wait = timeoutMs;
    while (conn_.waitReadable(wait)) {
        std::string line;
        if (!conn_.readLine(line)) return false;
        conn_.trace("S: " + line);
        updates.push_back(line.rfind("* ", 0) == 0 ? line.substr(2) : line);
        wait = 50;
    }
    return true;
}

ImapResponse ImapClient::stopIdle() {
    if (idleTag_.empty()) return {};
    std::string tag = idleTag_;
    idleTag_.clear();
    if (!conn_.sendLine("DONE")) return {};
    return readResponse(tag);
}

ImapResponse ImapClient::logout() {
    ImapResponse r = command("LOGOUT");
    conn_.close();
    return r;
}

}

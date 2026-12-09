#include "mail/client.hpp"
#include "mail/strings.hpp"

namespace mail {
bool Pop3Client::connect(const std::string& host, uint16_t port, std::string& error) {
    if (!conn_.open(host, port, error)) return false;
    std::string line;
    if (!conn_.readLine(line) || line.rfind("+OK", 0) != 0) {
        error = "unexpected greeting: " + line;
        conn_.close();
        return false;
    }
    conn_.trace("S: " + line);
    return true;
}

bool Pop3Client::startTls(const std::string& caFile, std::string& error) {
    Pop3Reply r = command("STLS");
    if (!r.ok) {
        error = "STLS refused: " + r.text;
        return false;
    }
    return conn_.startTls(caFile, error);
}

Pop3Reply Pop3Client::command(const std::string& line, bool multiline) {
    Pop3Reply reply;
    if (startsWithNoCase(line, "PASS ")) {
        conn_.trace("C: PASS ********");
        if (!conn_.sendRaw(line + "\r\n")) return reply;
    } else if (!conn_.sendLine(line)) {
        return reply;
    }
    std::string status;
    if (!conn_.readLine(status)) {
        reply.text = "connection closed";
        return reply;
    }
    conn_.trace("S: " + status);
    reply.ok = status.rfind("+OK", 0) == 0;
    reply.text = trim(status.substr(reply.ok ? 3 : 4 > status.size() ? status.size() : 4));
    if (!reply.ok || !multiline) return reply;

    std::string l;
    for (;;) {
        if (!conn_.readLine(l)) {
            reply.ok = false;
            reply.text = "connection closed during multi-line response";
            return reply;
        }
        if (l == ".") break;
        if (!l.empty() && l[0] == '.') l.erase(0, 1);
        reply.data += l;
        reply.data += "\r\n";
    }
    conn_.trace("S: [multi-line response, " + std::to_string(reply.data.size()) + " bytes]");
    return reply;
}

Pop3Reply Pop3Client::login(const std::string& user, const std::string& password) {
    Pop3Reply r = command("USER " + user);
    if (!r.ok) return r;
    return command("PASS " + password);
}

std::vector<std::pair<int, uint64_t>> Pop3Client::list() {
    std::vector<std::pair<int, uint64_t>> out;
    Pop3Reply r = command("LIST", true);
    if (!r.ok) return out;
    for (const std::string& line : split(r.data, '\n')) {
        std::string t = trim(line);
        if (t.empty()) continue;
        size_t sp = t.find(' ');
        if (sp == std::string::npos) continue;
        try {
            out.emplace_back(std::stoi(t.substr(0, sp)), std::stoull(t.substr(sp + 1)));
        } catch (const std::exception&) {
        }
    }
    return out;
}

Pop3Reply Pop3Client::quit() {
    Pop3Reply r = command("QUIT");
    conn_.close();
    return r;
}

}

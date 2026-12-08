#include "mail/message.hpp"

#include <random>

#include "mail/base64.hpp"
#include "mail/strings.hpp"

namespace mail {
namespace {
constexpr size_t kMaxHeaders = 200;

std::string randomBoundary() {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    return "=_mailsys_" + toHex(rng()) + toHex(rng());
}

std::string removeLineBreaks(const std::string& s) {
    std::string out;
    for (char c : s) out += (c == '\r' || c == '\n') ? ' ' : c;
    return out;
}

bool parseHeaderBlock(const std::vector<std::string>& lines, size_t& i,
                      std::vector<std::pair<std::string, std::string>>& headers,
                      bool requireSeparator, std::string& error) {
    bool sawSeparator = false;
    for (; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (line.empty()) {
            sawSeparator = true;
            ++i;
            break;
        }
        if (line[0] == ' ' || line[0] == '\t') {
            if (headers.empty()) {
                error = "continuation line without a header";
                return false;
            }
            headers.back().second += " " + trim(line);
            continue;
        }
        size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) {
            error = "malformed header line: '" + line.substr(0, 60) + "'";
            return false;
        }
        std::string name = trim(line.substr(0, colon));
        for (char c : name) {
            if (c == ' ' || c == '\t') {
                error = "malformed header name: '" + name.substr(0, 60) + "'";
                return false;
            }
        }
        if (headers.size() >= kMaxHeaders) {
            error = "too many header lines";
            return false;
        }
        headers.emplace_back(name, trim(line.substr(colon + 1)));
    }
    if (requireSeparator && !sawSeparator) {
        error = "missing blank line after part headers";
        return false;
    }
    return true;
}

std::string findHeader(const std::vector<std::pair<std::string, std::string>>& headers, const std::string& name) {
    for (const auto& h : headers)
        if (equalsNoCase(h.first, name)) return h.second;
    return {};
}

std::string joinLines(const std::vector<std::string>& lines, size_t from, size_t to) {
    std::string out;
    for (size_t k = from; k < to; ++k) {
        if (k > from) out += "\r\n";
        out += lines[k];
    }
    return out;
}

}

std::string ParsedMessage::header(const std::string& name) const { return findHeader(headers, name); }

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        size_t end = nl;
        if (end > start && text[end - 1] == '\r') --end;
        lines.push_back(text.substr(start, end - start));
        start = nl + 1;
    }
    return lines;
}

std::string dotStuff(const std::string& raw) {
    std::string out;
    out.reserve(raw.size() + raw.size() / 64 + 4);
    bool lineStart = true;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (lineStart && c == '.') out += '.';
        out += c;
        lineStart = (c == '\n');
    }
    if (out.size() < 2 || out.compare(out.size() - 2, 2, "\r\n") != 0) out += "\r\n";
    return out;
}

std::string headerParameter(const std::string& headerValue, const std::string& name) {
    std::string lower = toLower(headerValue);
    std::string key = toLower(name) + "=";
    size_t pos = 0;
    while ((pos = lower.find(key, pos)) != std::string::npos) {
        if (pos > 0 && lower[pos - 1] != ';' && lower[pos - 1] != ' ' && lower[pos - 1] != '\t') {
            pos += key.size();
            continue;
        }
        size_t v = pos + key.size();
        if (v < headerValue.size() && headerValue[v] == '"') {
            size_t end = headerValue.find('"', v + 1);
            if (end == std::string::npos) return {};
            return headerValue.substr(v + 1, end - v - 1);
        }
        size_t end = headerValue.find(';', v);
        return trim(headerValue.substr(v, end == std::string::npos ? std::string::npos : end - v));
    }
    return {};
}

std::string composeMessage(const OutgoingMessage& m) {
    std::string out;
    out += "From: " + removeLineBreaks(m.from) + "\r\n";
    out += "To: " + removeLineBreaks(join(m.to, ", ")) + "\r\n";
    out += "Subject: " + removeLineBreaks(m.subject) + "\r\n";
    out += "Date: " + currentDateRfc() + "\r\n";
    out += "MIME-Version: 1.0\r\n";

    std::string body = normalizeLineEndings(m.body);
    if (m.attachments.empty()) {
        out += "Content-Type: text/plain; charset=utf-8\r\n";
        out += "\r\n";
        out += body;
        return out;
    }

    std::string boundary;
    do {
        boundary = randomBoundary();
    } while (body.find(boundary) != std::string::npos);

    out += "Content-Type: multipart/mixed; boundary=\"" + boundary + "\"\r\n";
    out += "\r\n";
    out += "This is a multi-part message in a simplified MIME-like format.\r\n";
    out += "--" + boundary + "\r\n";
    out += "Content-Type: text/plain; charset=utf-8\r\n";
    out += "Content-Transfer-Encoding: 8bit\r\n";
    out += "\r\n";
    out += body + "\r\n";
    for (const Attachment& a : m.attachments) {
        std::string fn = sanitizeFilename(a.filename);
        std::string type = a.contentType.empty() ? "application/octet-stream" : removeLineBreaks(a.contentType);
        out += "--" + boundary + "\r\n";
        out += "Content-Type: " + type + "; name=\"" + fn + "\"\r\n";
        out += "Content-Transfer-Encoding: base64\r\n";
        out += "Content-Disposition: attachment; filename=\"" + fn + "\"\r\n";
        out += "\r\n";
        out += encodeBase64Lines(a.data) + "\r\n";
    }
    out += "--" + boundary + "--\r\n";
    return out;
}

bool parseMessage(const std::string& raw, ParsedMessage& out, std::string& error) {
    out = ParsedMessage{};
    std::vector<std::string> lines = splitLines(raw);
    if (lines.empty()) {
        error = "empty message";
        return false;
    }
    size_t i = 0;
    if (!parseHeaderBlock(lines, i, out.headers, false, error)) return false;
    if (out.headers.empty()) {
        error = "message has no header section";
        return false;
    }

    std::string contentType = out.header("Content-Type");
    if (!startsWithNoCase(contentType, "multipart/")) {
        out.body = joinLines(lines, i, lines.size());
        return true;
    }

    std::string boundary = headerParameter(contentType, "boundary");
    if (boundary.empty() || boundary.size() > 200) {
        error = "multipart message without a valid boundary parameter";
        return false;
    }
    const std::string delimiter = "--" + boundary;
    const std::string closeDelimiter = delimiter + "--";

    std::vector<std::vector<std::string>> parts;
    std::vector<std::string> current;
    bool inPart = false, closed = false;
    for (; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (line == closeDelimiter) {
            if (inPart) parts.push_back(current);
            closed = true;
            break;
        }
        if (line == delimiter) {
            if (inPart) parts.push_back(current);
            current.clear();
            inPart = true;
            continue;
        }
        if (inPart) current.push_back(line);
    }
    if (!closed) {
        error = "multipart message is missing its closing boundary";
        return false;
    }

    bool bodySet = false;
    for (const auto& partLines : parts) {
        std::vector<std::pair<std::string, std::string>> partHeaders;
        size_t k = 0;
        if (!parseHeaderBlock(partLines, k, partHeaders, true, error)) return false;
        std::string content = joinLines(partLines, k, partLines.size());

        std::string type = findHeader(partHeaders, "Content-Type");
        std::string encoding = trim(findHeader(partHeaders, "Content-Transfer-Encoding"));
        std::string disposition = findHeader(partHeaders, "Content-Disposition");
        std::string filename = headerParameter(disposition, "filename");
        if (filename.empty()) filename = headerParameter(type, "name");

        std::string data = content;
        if (equalsNoCase(encoding, "base64")) {
            if (!decodeBase64(content, data)) {
                error = "invalid Base64 data in part '" + (filename.empty() ? std::string("text") : filename) + "'";
                return false;
            }
        }
        bool isAttachment = startsWithNoCase(trim(disposition), "attachment") || !filename.empty();
        std::string mimeType = trim(type.substr(0, type.find(';')));
        if (isAttachment) {
            Attachment a;
            a.filename = sanitizeFilename(filename);
            a.contentType = mimeType.empty() ? "application/octet-stream" : mimeType;
            a.data = std::move(data);
            out.attachments.push_back(std::move(a));
        } else if (!bodySet && (mimeType.empty() || startsWithNoCase(mimeType, "text/"))) {
            out.body = std::move(data);
            bodySet = true;
        }
    }
    return true;
}

}

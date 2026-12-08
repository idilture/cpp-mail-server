#include "mail/base64.hpp"

#include <cstdint>

namespace mail {
namespace {
const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decodeChar(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

inline uint32_t byteAt(const std::string& s, size_t i) {
    return static_cast<uint32_t>(static_cast<unsigned char>(s[i]));
}

}

std::string encodeBase64(const std::string& data) {
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;

    while (i + 3 <= data.size()) {
        uint32_t v = (byteAt(data, i) << 16) | (byteAt(data, i + 1) << 8) | byteAt(data, i + 2);
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += kAlphabet[(v >> 6) & 63];
        out += kAlphabet[v & 63];
        i += 3;
    }
    size_t rest = data.size() - i;
    if (rest == 1) {
        uint32_t v = byteAt(data, i) << 16;
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += "==";
    } else if (rest == 2) {
        uint32_t v = (byteAt(data, i) << 16) | (byteAt(data, i + 1) << 8);
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += kAlphabet[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

std::string encodeBase64Lines(const std::string& data, size_t lineLength) {
    std::string encoded = encodeBase64(data);
    if (lineLength == 0) return encoded;
    std::string out;
    out.reserve(encoded.size() + (encoded.size() / lineLength + 1) * 2);
    for (size_t i = 0; i < encoded.size(); i += lineLength) {
        if (i) out += "\r\n";
        out.append(encoded, i, lineLength);
    }
    return out;
}

bool decodeBase64(const std::string& text, std::string& out) {
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        clean += c;
    }
    if (clean.size() % 4 != 0) return false;

    out.clear();
    out.reserve(clean.size() / 4 * 3);
    for (size_t i = 0; i < clean.size(); i += 4) {
        uint32_t vals[4];
        int padding = 0;
        for (int j = 0; j < 4; ++j) {
            char c = clean[i + j];
            if (c == '=') {
                if (i + 4 != clean.size() || j < 2) return false;
                ++padding;
                vals[j] = 0;
            } else {
                if (padding > 0) return false;
                int v = decodeChar(c);
                if (v < 0) return false;
                vals[j] = static_cast<uint32_t>(v);
            }
        }
        uint32_t n = (vals[0] << 18) | (vals[1] << 12) | (vals[2] << 6) | vals[3];
        out += static_cast<char>((n >> 16) & 0xFF);
        if (padding < 2) out += static_cast<char>((n >> 8) & 0xFF);
        if (padding < 1) out += static_cast<char>(n & 0xFF);
    }
    return true;
}

}

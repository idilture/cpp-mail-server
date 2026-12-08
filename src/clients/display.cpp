#include "mail/display.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include "mail/message.hpp"
#include "mail/strings.hpp"

namespace mail {
bool printMessage(const std::string& raw, const std::string& saveDir) {
    ParsedMessage msg;
    std::string error;
    if (!parseMessage(raw, msg, error)) {
        std::cout << "  (cannot parse message: " << error << ")\n";
        return false;
    }
    std::cout << "  From:    " << msg.header("From") << "\n"
              << "  To:      " << msg.header("To") << "\n"
              << "  Subject: " << msg.header("Subject") << "\n"
              << "  Date:    " << msg.header("Date") << "\n"
              << "  ---------------------------------------------------------\n";
    std::string body = msg.body;
    if (body.size() > 3000) body = body.substr(0, 3000) + "\n  ... (" + std::to_string(msg.body.size()) + " bytes in total)";
    for (const std::string& line : splitLines(body)) std::cout << "  " << line << "\n";
    std::cout << "  ---------------------------------------------------------\n";
    if (msg.attachments.empty()) {
        std::cout << "  Attachments: none\n";
        return true;
    }
    std::cout << "  Attachments: " << msg.attachments.size() << "\n";
    for (const Attachment& a : msg.attachments) {
        std::cout << "   - " << a.filename << "  (" << a.contentType << ", " << a.data.size()
                  << " bytes, FNV-1a " << toHex(fnv1a64(a.data)) << ")";
        if (!saveDir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(saveDir, ec);
            std::filesystem::path out = std::filesystem::path(saveDir) / sanitizeFilename(a.filename);
            std::ofstream f(out, std::ios::binary | std::ios::trunc);
            f.write(a.data.data(), static_cast<std::streamsize>(a.data.size()));
            std::cout << (f ? "  saved to " + out.string() : "  (save failed)");
        }
        std::cout << "\n";
    }
    return true;
}

std::string CliArgs::get(const std::string& key, const std::string& fallback) const {
    auto it = options.find(key);
    return it == options.end() ? fallback : it->second;
}

std::vector<std::string> CliArgs::all(const std::string& key) const {
    std::vector<std::string> out;
    auto range = options.equal_range(key);
    for (auto it = range.first; it != range.second; ++it) out.push_back(it->second);
    return out;
}

CliArgs parseCliArgs(int argc, char** argv, const std::vector<std::string>& flags) {
    CliArgs args;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--", 0) == 0) {
            bool isFlag = false;
            for (const std::string& f : flags) isFlag |= (f == a);
            if (isFlag || i + 1 >= argc) {
                args.options.emplace(a, "1");
            } else {
                args.options.emplace(a, argv[++i]);
            }
        } else {
            args.positional.push_back(a);
        }
    }
    return args;
}

std::string prompt(const std::string& text) {
    std::cout << text << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return "";
    return trim(line);
}

bool readBinaryFile(const std::string& path, std::string& data) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    data = ss.str();
    return true;
}

std::string guessContentType(const std::string& filename) {
    std::string lower = toLower(filename);
    auto ends = [&](const std::string& ext) {
        return lower.size() >= ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
    };
    if (ends(".txt") || ends(".md") || ends(".csv")) return "text/plain";
    if (ends(".png")) return "image/png";
    if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
    if (ends(".gif")) return "image/gif";
    if (ends(".pdf")) return "application/pdf";
    if (ends(".zip")) return "application/zip";
    return "application/octet-stream";
}

}

#include "mail/config.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "mail/sha256.hpp"
#include "mail/strings.hpp"

namespace mail {
namespace fs = std::filesystem;

bool parseKeyValueFile(const std::string& path, std::map<std::string, std::string>& out, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open configuration file '" + path + "'";
        return false;
    }
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) {
            error = path + ":" + std::to_string(lineNo) + ": expected 'key = value'";
            return false;
        }
        out[toLower(trim(t.substr(0, eq)))] = trim(t.substr(eq + 1));
    }
    return true;
}

namespace {
std::string resolve(const fs::path& base, const std::string& value) {
    if (value.empty()) return value;
    fs::path p(value);
    if (p.is_absolute()) return value;
    return (base / p).lexically_normal().string();
}

}

bool loadConfig(const std::string& path, ServerConfig& c, std::string& error) {
    std::map<std::string, std::string> kv;
    if (!parseKeyValueFile(path, kv, error)) return false;
    fs::path base = fs::path(path).parent_path();

    try {
        for (const auto& entry : kv) {
            const std::string& key = entry.first;
            const std::string& value = entry.second;
            auto asInt = [&](long lo, long hi) {
                long v = std::stol(value);
                if (v < lo || v > hi) throw std::out_of_range(key);
                return v;
            };
            if (key == "bind_address") c.bindAddress = value;
            else if (key == "smtp_port") c.smtpPort = static_cast<uint16_t>(asInt(0, 65535));
            else if (key == "pop3_port") c.pop3Port = static_cast<uint16_t>(asInt(0, 65535));
            else if (key == "imap_port") c.imapPort = static_cast<uint16_t>(asInt(0, 65535));
            else if (key == "domain") c.domain = toLower(value);
            else if (key == "data_dir") c.dataDir = resolve(base, value);
            else if (key == "accounts_file") c.accountsFile = resolve(base, value);
            else if (key == "log_file") c.logFile = resolve(base, value);
            else if (key == "log_level") c.logLevel = value;
            else if (key == "max_connections") c.maxConnections = static_cast<size_t>(asInt(1, 10000));
            else if (key == "max_message_bytes") c.maxMessageBytes = static_cast<size_t>(asInt(1024, 256L * 1024 * 1024));
            else if (key == "max_line_bytes") c.maxLineBytes = static_cast<size_t>(asInt(512, 1024 * 1024));
            else if (key == "max_recipients") c.maxRecipients = static_cast<size_t>(asInt(1, 1000));
            else if (key == "tls_cert_file") c.tlsCertFile = resolve(base, value);
            else if (key == "tls_key_file") c.tlsKeyFile = resolve(base, value);
            else if (key == "require_tls") c.requireTls = value == "true" || value == "yes" || value == "1";
            else if (key == "idle_timeout_seconds") c.idleTimeoutSeconds = static_cast<int>(asInt(0, 86400));
            else if (key == "spam.threshold") c.spam.threshold = std::stod(value);
            else if (key == "spam.keyword_weight") c.spam.keywordWeight = std::stod(value);
            else if (key == "spam.keyword_cap") c.spam.keywordCap = static_cast<int>(asInt(0, 1000));
            else if (key == "spam.link_weight") c.spam.linkWeight = std::stod(value);
            else if (key == "spam.link_cap") c.spam.linkCap = static_cast<int>(asInt(0, 1000));
            else if (key == "spam.uppercase_weight") c.spam.uppercaseWeight = std::stod(value);
            else if (key == "spam.uppercase_min_ratio") c.spam.uppercaseMinRatio = std::stod(value);
            else if (key == "spam.uppercase_min_letters") c.spam.uppercaseMinLetters = static_cast<int>(asInt(0, 100000));
            else if (key == "spam.punctuation_weight") c.spam.punctuationWeight = std::stod(value);
            else if (key == "spam.punctuation_cap") c.spam.punctuationCap = static_cast<int>(asInt(0, 1000));
            else if (key == "spam.keywords") {
                c.spam.keywords.clear();
                for (const std::string& k : split(value, ','))
                    if (!trim(k).empty()) c.spam.keywords.push_back(trim(k));
            } else {
                error = path + ": unknown configuration key '" + key + "'";
                return false;
            }
        }
    } catch (const std::exception& ex) {
        error = path + ": invalid value (" + ex.what() + ")";
        return false;
    }
    return true;
}

bool AccountStore::load(const std::string& path, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open accounts file '" + path + "'";
        return false;
    }
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        size_t colon = t.find(':');
        std::string user = colon == std::string::npos ? "" : toLower(trim(t.substr(0, colon)));
        std::string secret = colon == std::string::npos ? "" : trim(t.substr(colon + 1));
        if (!isValidUsername(user) || secret.empty()) {
            error = path + ":" + std::to_string(lineNo) + ": expected 'username:password' with a valid username";
            return false;
        }
        if (startsWithNoCase(secret, "sha256:")) {
            std::vector<std::string> parts = split(secret, ':');
            if (parts.size() != 3 || parts[1].empty() || parts[2].size() != 64) {
                error = path + ":" + std::to_string(lineNo) + ": expected 'username:sha256:salt:hash'";
                return false;
            }
            accounts_[user] = Secret{parts[1], toLower(parts[2])};
        } else {
            add(user, secret);
            ++plainText_;
        }
    }
    if (accounts_.empty()) {
        error = "accounts file '" + path + "' defines no accounts";
        return false;
    }
    return true;
}

void AccountStore::add(const std::string& user, const std::string& password) {
    std::string salt = randomSalt();
    accounts_[user] = Secret{salt, hashPassword(salt, password)};
}

bool AccountStore::authenticate(const std::string& user, const std::string& password) const {
    auto it = accounts_.find(toLower(user));
    if (it == accounts_.end()) return false;
    return sameText(hashPassword(it->second.salt, password), it->second.hash);
}

std::string makeAccountLine(const std::string& user, const std::string& password) {
    std::string salt = randomSalt();
    return toLower(user) + ":sha256:" + salt + ":" + hashPassword(salt, password);
}

std::vector<std::string> AccountStore::users() const {
    std::vector<std::string> out;
    for (const auto& kv : accounts_) out.push_back(kv.first);
    return out;
}

}

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "mail/spam_filter.hpp"

namespace mail {
struct ServerConfig {
    std::string bindAddress = "127.0.0.1";
    uint16_t smtpPort = 2525;
    uint16_t pop3Port = 2110;
    uint16_t imapPort = 2143;
    std::string domain = "mail.local";
    std::string dataDir = "data";
    std::string accountsFile = "config/accounts.conf";
    size_t maxConnections = 64;
    size_t maxMessageBytes = 8 * 1024 * 1024;
    size_t maxLineBytes = 8192;
    size_t maxRecipients = 50;
    int idleTimeoutSeconds = 300;
    std::string tlsCertFile;
    std::string tlsKeyFile;
    bool requireTls = false;
    std::string logLevel = "info";
    std::string logFile;
    SpamConfig spam;
};

bool loadConfig(const std::string& path, ServerConfig& config, std::string& error);

bool parseKeyValueFile(const std::string& path, std::map<std::string, std::string>& out, std::string& error);

class AccountStore {
public:
    bool load(const std::string& path, std::string& error);
    void add(const std::string& user, const std::string& password);
    bool exists(const std::string& user) const { return accounts_.count(user) > 0; }
    bool authenticate(const std::string& user, const std::string& password) const;
    std::vector<std::string> users() const;
    size_t plainTextCount() const { return plainText_; }

private:
    struct Secret {
        std::string salt;
        std::string hash;
    };
    std::map<std::string, Secret> accounts_;
    size_t plainText_ = 0;
};

std::string makeAccountLine(const std::string& user, const std::string& password);

}

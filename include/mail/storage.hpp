#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mail {
extern const std::vector<std::string> kFolders;

bool isValidFolder(const std::string& folder);
std::string normalizeFolder(const std::string& folder);

struct AttachmentMeta {
    std::string filename;
    std::string contentType;
    uint64_t size = 0;
};

struct MessageMeta {
    uint64_t id = 0;
    std::string deliveryId;
    std::string owner;
    std::string folder = "INBOX";
    std::string sender;
    std::vector<std::string> recipients;
    std::string subject;
    std::string date;
    bool isRead = false;
    double spamScore = 0;
    bool isSpam = false;
    std::string spamRules;
    uint64_t size = 0;
    long long receivedAt = 0;
    std::vector<AttachmentMeta> attachments;
};

std::string serializeMeta(const MessageMeta& meta);
bool parseMeta(const std::string& data, MessageMeta& meta, std::string& error);

bool writeFileAtomic(const std::filesystem::path& path, const std::string& data, std::string& error);
bool readFile(const std::filesystem::path& path, std::string& data, std::string& error);

class MailboxStorage {
public:
    explicit MailboxStorage(std::filesystem::path root);

    bool saveRaw(const std::string& user, uint64_t id, const std::string& raw, std::string& error);
    bool saveMeta(const MessageMeta& meta, std::string& error);
    bool loadRaw(const std::string& user, uint64_t id, std::string& raw, std::string& error) const;
    void remove(const std::string& user, uint64_t id);

    std::vector<MessageMeta> loadAll(const std::string& user, std::vector<std::string>& warnings) const;

    bool loadNextId(uint64_t& value) const;
    bool saveNextId(uint64_t value, std::string& error);
    const std::filesystem::path& root() const { return root_; }

private:
    std::filesystem::path userDir(const std::string& user) const;
    std::filesystem::path root_;
};

struct FolderStatus {
    size_t total = 0;
    size_t unseen = 0;
};

class MailboxManager;

class MailboxWatch {
public:
    MailboxWatch(MailboxManager& manager, std::string user);
    ~MailboxWatch();
    MailboxWatch(const MailboxWatch&) = delete;
    MailboxWatch& operator=(const MailboxWatch&) = delete;

    int fd() const { return readFd_; }
    void drain();

private:
    MailboxManager& manager_;
    std::string user_;
    int readFd_ = -1;
    int writeFd_ = -1;
};

class MailboxManager {
public:
    MailboxManager(std::filesystem::path dataDir, const std::vector<std::string>& users);

    bool load(std::string& error);
    bool hasMailbox(const std::string& user) const;

    bool storeMessage(MessageMeta& meta, const std::string& raw, std::string& error);

    void removeMessage(const std::string& user, uint64_t id);

    std::vector<MessageMeta> getMessages(const std::string& user, const std::string& folder) const;
    bool getMeta(const std::string& user, uint64_t id, MessageMeta& meta) const;
    bool readMessage(const std::string& user, uint64_t id, MessageMeta& meta, std::string& raw, std::string& error) const;
    bool setRead(const std::string& user, uint64_t id, bool read, std::string& error);

    bool moveMessage(const std::string& user, uint64_t id, const std::string& folder, std::string& error,
                     const std::string& expectedFolder = "");

    bool commitDeletions(const std::string& user, const std::vector<uint64_t>& ids, size_t& moved, std::string& error);

    FolderStatus status(const std::string& user, const std::string& folder) const;

private:
    friend class MailboxWatch;

    struct Mailbox {
        mutable std::mutex mutex;
        std::map<uint64_t, MessageMeta> messages;
    };

    Mailbox* find(const std::string& user) const;
    uint64_t allocateId(std::string& error);
    void notify(const std::string& user);

    MailboxStorage storage_;
    std::map<std::string, std::unique_ptr<Mailbox>> mailboxes_;
    static constexpr uint64_t kIdBlock = 64;
    std::mutex idMutex_;
    uint64_t nextId_ = 1;
    uint64_t reservedUntil_ = 1;

    std::mutex watchMutex_;
    std::multimap<std::string, int> watchers_;
};

}

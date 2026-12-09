#include <fcntl.h>
#include <unistd.h>

#include <algorithm>

#include "mail/logger.hpp"
#include "mail/storage.hpp"
#include "mail/strings.hpp"

namespace mail {
MailboxManager::MailboxManager(std::filesystem::path dataDir, const std::vector<std::string>& users)
    : storage_(std::move(dataDir)) {
    for (const std::string& u : users) mailboxes_[u] = std::make_unique<Mailbox>();
}

MailboxManager::Mailbox* MailboxManager::find(const std::string& user) const {
    auto it = mailboxes_.find(user);
    return it == mailboxes_.end() ? nullptr : it->second.get();
}

bool MailboxManager::hasMailbox(const std::string& user) const { return find(user) != nullptr; }

bool MailboxManager::load(std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(storage_.root() / "users", ec);
    if (ec) {
        error = "cannot create data directory " + storage_.root().string() + ": " + ec.message();
        return false;
    }
    uint64_t maxId = 0;
    size_t total = 0;
    for (auto& [user, mailbox] : mailboxes_) {
        std::vector<std::string> warnings;
        std::vector<MessageMeta> records = storage_.loadAll(user, warnings);
        for (const std::string& w : warnings) MAIL_LOG(Warn, "STORAGE", w);
        std::lock_guard<std::mutex> lock(mailbox->mutex);
        for (MessageMeta& m : records) {
            maxId = std::max(maxId, m.id);
            mailbox->messages[m.id] = std::move(m);
            ++total;
        }
    }
    uint64_t fileNext = 0;
    storage_.loadNextId(fileNext);
    {
        std::lock_guard<std::mutex> lock(idMutex_);
        nextId_ = std::max<uint64_t>({fileNext, maxId + 1, 1});
        reservedUntil_ = nextId_;
    }
    MAIL_LOG(Info, "STORAGE", "loaded " << total << " message(s) for " << mailboxes_.size()
                                        << " mailbox(es) from " << storage_.root().string());
    return true;
}

uint64_t MailboxManager::allocateId(std::string& error) {
    std::lock_guard<std::mutex> lock(idMutex_);
    if (nextId_ >= reservedUntil_) {
        if (!storage_.saveNextId(nextId_ + kIdBlock, error)) return 0;
        reservedUntil_ = nextId_ + kIdBlock;
    }
    return nextId_++;
}

bool MailboxManager::storeMessage(MessageMeta& meta, const std::string& raw, std::string& error) {
    Mailbox* mailbox = find(meta.owner);
    if (!mailbox) {
        error = "unknown mailbox '" + meta.owner + "'";
        return false;
    }
    if (!isValidFolder(meta.folder)) {
        error = "invalid folder '" + meta.folder + "'";
        return false;
    }
    meta.id = allocateId(error);
    if (meta.id == 0) return false;
    meta.size = raw.size();
    if (meta.receivedAt == 0) meta.receivedAt = nowMillis();

    if (!storage_.saveRaw(meta.owner, meta.id, raw, error)) return false;

    std::lock_guard<std::mutex> lock(mailbox->mutex);
    if (!storage_.saveMeta(meta, error)) {
        storage_.remove(meta.owner, meta.id);
        return false;
    }
    mailbox->messages[meta.id] = meta;
    notify(meta.owner);
    return true;
}

void MailboxManager::removeMessage(const std::string& user, uint64_t id) {
    Mailbox* mailbox = find(user);
    if (!mailbox) return;
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    mailbox->messages.erase(id);
    storage_.remove(user, id);
    notify(user);
}

std::vector<MessageMeta> MailboxManager::getMessages(const std::string& user, const std::string& folder) const {
    std::vector<MessageMeta> out;
    Mailbox* mailbox = find(user);
    if (!mailbox) return out;
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    for (const auto& kv : mailbox->messages)
        if (kv.second.folder == folder) out.push_back(kv.second);
    return out;
}

bool MailboxManager::getMeta(const std::string& user, uint64_t id, MessageMeta& meta) const {
    Mailbox* mailbox = find(user);
    if (!mailbox) return false;
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    auto it = mailbox->messages.find(id);
    if (it == mailbox->messages.end()) return false;
    meta = it->second;
    return true;
}

bool MailboxManager::readMessage(const std::string& user, uint64_t id, MessageMeta& meta, std::string& raw,
                                 std::string& error) const {
    if (!getMeta(user, id, meta)) {
        error = "no such message";
        return false;
    }

    return storage_.loadRaw(user, id, raw, error);
}

bool MailboxManager::setRead(const std::string& user, uint64_t id, bool read, std::string& error) {
    Mailbox* mailbox = find(user);
    if (!mailbox) {
        error = "unknown mailbox";
        return false;
    }
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    auto it = mailbox->messages.find(id);
    if (it == mailbox->messages.end()) {
        error = "no such message";
        return false;
    }
    if (it->second.isRead == read) return true;
    MessageMeta updated = it->second;
    updated.isRead = read;

    if (!storage_.saveMeta(updated, error)) return false;
    it->second = std::move(updated);
    notify(user);
    return true;
}

bool MailboxManager::moveMessage(const std::string& user, uint64_t id, const std::string& folder, std::string& error,
                                 const std::string& expectedFolder) {
    if (!isValidFolder(folder)) {
        error = "no such folder '" + folder + "'";
        return false;
    }
    Mailbox* mailbox = find(user);
    if (!mailbox) {
        error = "unknown mailbox";
        return false;
    }
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    auto it = mailbox->messages.find(id);
    if (it == mailbox->messages.end()) {
        error = "no such message";
        return false;
    }
    if (!expectedFolder.empty() && it->second.folder != expectedFolder) {
        error = "message is no longer in " + expectedFolder;
        return false;
    }
    if (it->second.folder == folder) {
        error = "message is already in " + folder;
        return false;
    }
    MessageMeta updated = it->second;
    updated.folder = folder;
    if (!storage_.saveMeta(updated, error)) return false;
    it->second = std::move(updated);
    notify(user);
    return true;
}

bool MailboxManager::commitDeletions(const std::string& user, const std::vector<uint64_t>& ids, size_t& moved,
                                     std::string& error) {
    moved = 0;
    Mailbox* mailbox = find(user);
    if (!mailbox) {
        error = "unknown mailbox";
        return false;
    }
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    for (uint64_t id : ids) {
        auto it = mailbox->messages.find(id);

        if (it == mailbox->messages.end() || it->second.folder != "INBOX") continue;
        MessageMeta updated = it->second;
        updated.folder = "TRASH";
        if (!storage_.saveMeta(updated, error)) return false;
        it->second = std::move(updated);
        ++moved;
    }
    if (moved > 0) notify(user);
    return true;
}

FolderStatus MailboxManager::status(const std::string& user, const std::string& folder) const {
    FolderStatus s;
    Mailbox* mailbox = find(user);
    if (!mailbox) return s;
    std::lock_guard<std::mutex> lock(mailbox->mutex);
    for (const auto& kv : mailbox->messages) {
        if (kv.second.folder != folder) continue;
        ++s.total;
        if (!kv.second.isRead) ++s.unseen;
    }
    return s;
}

void MailboxManager::notify(const std::string& user) {
    std::lock_guard<std::mutex> lock(watchMutex_);
    auto range = watchers_.equal_range(user);
    for (auto it = range.first; it != range.second; ++it) {
        char signal = 1;
        ssize_t written = ::write(it->second, &signal, 1);
        (void)written;
    }
}

MailboxWatch::MailboxWatch(MailboxManager& manager, std::string user) : manager_(manager), user_(std::move(user)) {
    int fds[2];
    if (::pipe(fds) != 0) return;
    for (int fd : fds) {
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    readFd_ = fds[0];
    writeFd_ = fds[1];
    std::lock_guard<std::mutex> lock(manager_.watchMutex_);
    manager_.watchers_.emplace(user_, writeFd_);
}

MailboxWatch::~MailboxWatch() {
    if (writeFd_ >= 0) {
        std::lock_guard<std::mutex> lock(manager_.watchMutex_);
        auto range = manager_.watchers_.equal_range(user_);
        for (auto it = range.first; it != range.second; ++it) {
            if (it->second == writeFd_) {
                manager_.watchers_.erase(it);
                break;
            }
        }
    }
    if (readFd_ >= 0) ::close(readFd_);
    if (writeFd_ >= 0) ::close(writeFd_);
}

void MailboxWatch::drain() {
    char buf[64];
    while (readFd_ >= 0 && ::read(readFd_, buf, sizeof buf) > 0) {
    }
}

}

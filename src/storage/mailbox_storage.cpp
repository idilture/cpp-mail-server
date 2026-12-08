#include <atomic>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

#include "mail/storage.hpp"
#include "mail/strings.hpp"

namespace mail {
namespace fs = std::filesystem;

const std::vector<std::string> kFolders = {"INBOX", "SENT", "JUNK", "TRASH"};

bool isValidFolder(const std::string& folder) {
    for (const std::string& f : kFolders)
        if (f == folder) return true;
    return false;
}

std::string normalizeFolder(const std::string& folder) { return toUpper(trim(folder)); }

namespace {
const char kMetaMagic[] = "MAILMETA/1\n";

void putField(std::string& out, const std::string& key, const std::string& value) {
    out += key;
    out += ' ';
    out += std::to_string(value.size());
    out += '\n';
    out += value;
    out += '\n';
}

}

std::string serializeMeta(const MessageMeta& m) {
    std::string out = kMetaMagic;
    putField(out, "id", std::to_string(m.id));
    putField(out, "delivery_id", m.deliveryId);
    putField(out, "owner", m.owner);
    putField(out, "folder", m.folder);
    putField(out, "sender", m.sender);
    for (const std::string& r : m.recipients) putField(out, "recipient", r);
    putField(out, "subject", m.subject);
    putField(out, "date", m.date);
    putField(out, "read", m.isRead ? "1" : "0");
    putField(out, "spam_score", formatDouble(m.spamScore, 4));
    putField(out, "spam", m.isSpam ? "1" : "0");
    putField(out, "spam_rules", m.spamRules);
    putField(out, "size", std::to_string(m.size));
    putField(out, "received_at", std::to_string(m.receivedAt));
    for (const AttachmentMeta& a : m.attachments) {
        putField(out, "att_name", a.filename);
        putField(out, "att_type", a.contentType);
        putField(out, "att_size", std::to_string(a.size));
    }
    return out;
}

bool parseMeta(const std::string& data, MessageMeta& m, std::string& error) {
    m = MessageMeta{};
    const size_t magicLen = sizeof(kMetaMagic) - 1;
    if (data.compare(0, magicLen, kMetaMagic) != 0) {
        error = "unknown metadata format/version";
        return false;
    }
    bool haveId = false, haveOwner = false, haveFolder = false;
    size_t pos = magicLen;
    try {
        while (pos < data.size()) {
            size_t space = data.find(' ', pos);
            size_t nl = data.find('\n', pos);
            if (space == std::string::npos || nl == std::string::npos || space > nl) {
                error = "corrupt field header at byte " + std::to_string(pos);
                return false;
            }
            std::string key = data.substr(pos, space - pos);
            std::string lenText = data.substr(space + 1, nl - space - 1);
            if (lenText.empty() || lenText.size() > 9 || lenText.find_first_not_of("0123456789") != std::string::npos) {
                error = "corrupt length for field '" + key + "'";
                return false;
            }
            size_t len = std::stoul(lenText);
            size_t start = nl + 1;
            if (start + len + 1 > data.size() || data[start + len] != '\n') {
                error = "truncated value for field '" + key + "'";
                return false;
            }
            std::string value = data.substr(start, len);
            pos = start + len + 1;

            if (key == "id") { m.id = std::stoull(value); haveId = true; }
            else if (key == "delivery_id") m.deliveryId = value;
            else if (key == "owner") { m.owner = value; haveOwner = true; }
            else if (key == "folder") { m.folder = value; haveFolder = true; }
            else if (key == "sender") m.sender = value;
            else if (key == "recipient") m.recipients.push_back(value);
            else if (key == "subject") m.subject = value;
            else if (key == "date") m.date = value;
            else if (key == "read") m.isRead = (value == "1");
            else if (key == "spam_score") m.spamScore = std::stod(value);
            else if (key == "spam") m.isSpam = (value == "1");
            else if (key == "spam_rules") m.spamRules = value;
            else if (key == "size") m.size = std::stoull(value);
            else if (key == "received_at") m.receivedAt = std::stoll(value);
            else if (key == "att_name") m.attachments.push_back(AttachmentMeta{value, "", 0});
            else if (key == "att_type" || key == "att_size") {
                if (m.attachments.empty()) {
                    error = "attachment field before att_name";
                    return false;
                }
                if (key == "att_type") m.attachments.back().contentType = value;
                else m.attachments.back().size = std::stoull(value);
            }
        }
    } catch (const std::exception&) {
        error = "invalid numeric value";
        return false;
    }
    if (!haveId || m.id == 0 || !haveOwner || !haveFolder || !isValidFolder(m.folder) || !isValidUsername(m.owner)) {
        error = "record is missing id/owner/folder or has an invalid value";
        return false;
    }
    return true;
}

bool writeFileAtomic(const fs::path& path, const std::string& data, std::string& error) {
    static std::atomic<uint64_t> tempCounter{0};
    fs::path temp = path;
    temp += ".tmp" + std::to_string(++tempCounter);
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot create " + temp.string() + ": " + std::strerror(errno);
            return false;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out) {
            error = "write failed for " + temp.string();
            out.close();
            std::error_code ec;
            fs::remove(temp, ec);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temp, path, ec);
    if (ec) {
        error = "rename to " + path.string() + " failed: " + ec.message();
        fs::remove(temp, ec);
        return false;
    }
    return true;
}

bool readFile(const fs::path& path, std::string& data, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path.string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    data = ss.str();
    return true;
}

MailboxStorage::MailboxStorage(fs::path root) : root_(std::move(root)) {}

fs::path MailboxStorage::userDir(const std::string& user) const { return root_ / "users" / user; }

bool MailboxStorage::saveRaw(const std::string& user, uint64_t id, const std::string& raw, std::string& error) {
    if (!isValidUsername(user)) {
        error = "invalid mailbox name";
        return false;
    }
    std::error_code ec;
    fs::create_directories(userDir(user), ec);
    if (ec) {
        error = "cannot create mailbox directory: " + ec.message();
        return false;
    }
    return writeFileAtomic(userDir(user) / (std::to_string(id) + ".eml"), raw, error);
}

bool MailboxStorage::saveMeta(const MessageMeta& meta, std::string& error) {
    if (!isValidUsername(meta.owner)) {
        error = "invalid mailbox name";
        return false;
    }
    return writeFileAtomic(userDir(meta.owner) / (std::to_string(meta.id) + ".meta"), serializeMeta(meta), error);
}

bool MailboxStorage::loadRaw(const std::string& user, uint64_t id, std::string& raw, std::string& error) const {
    if (!isValidUsername(user)) {
        error = "invalid mailbox name";
        return false;
    }
    return readFile(userDir(user) / (std::to_string(id) + ".eml"), raw, error);
}

void MailboxStorage::remove(const std::string& user, uint64_t id) {
    if (!isValidUsername(user)) return;
    std::error_code ec;

    fs::remove(userDir(user) / (std::to_string(id) + ".meta"), ec);
    fs::remove(userDir(user) / (std::to_string(id) + ".eml"), ec);
}

std::vector<MessageMeta> MailboxStorage::loadAll(const std::string& user, std::vector<std::string>& warnings) const {
    std::vector<MessageMeta> out;
    fs::path dir = userDir(user);
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir, ec)) {
        const fs::path& p = entry.path();
        std::string ext = p.extension().string();
        if (ext == ".eml") {
            fs::path meta = p;
            meta.replace_extension(".meta");
            if (!fs::exists(meta)) warnings.push_back(user + ": ignoring uncommitted message " + p.filename().string());
            continue;
        }
        if (ext != ".meta") {
            if (p.filename().string().find(".tmp") != std::string::npos)
                warnings.push_back(user + ": ignoring leftover temporary file " + p.filename().string());
            continue;
        }
        std::string data, error;
        MessageMeta m;
        if (!readFile(p, data, error) || !parseMeta(data, m, error)) {
            warnings.push_back(user + ": skipping corrupt record " + p.filename().string() + " (" + error + ")");
            continue;
        }
        fs::path raw = p;
        raw.replace_extension(".eml");
        if (m.owner != user || p.stem().string() != std::to_string(m.id) || !fs::exists(raw)) {
            warnings.push_back(user + ": skipping inconsistent record " + p.filename().string());
            continue;
        }
        out.push_back(std::move(m));
    }
    return out;
}

bool MailboxStorage::loadNextId(uint64_t& value) const {
    std::string data, error;
    if (!readFile(root_ / "next_id", data, error)) return false;
    try {
        value = std::stoull(trim(data));
        return true;
    } catch (const std::exception&) {
        return false;
    }

}

bool MailboxStorage::saveNextId(uint64_t value, std::string& error) {
    std::error_code ec;
    fs::create_directories(root_, ec);
    return writeFileAtomic(root_ / "next_id", std::to_string(value) + "\n", error);
}

}

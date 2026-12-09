#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mail/net.hpp"
#include "mail/tls.hpp"

namespace mail {
using TraceFn = std::function<void(const std::string&)>;

class LineConnection {
public:
    bool open(const std::string& host, uint16_t port, std::string& error, int timeoutSeconds = 60);
    bool sendLine(const std::string& line);
    bool sendRaw(const std::string& bytes);
    bool readLine(std::string& line);
    bool readExact(size_t n, std::string& out);
    bool waitReadable(int timeoutMs);
    bool startTls(const std::string& caFile, std::string& error);
    void close();
    bool isOpen() const { return socket_.valid(); }
    bool tlsActive() const { return channel_ != nullptr; }
    void setTrace(TraceFn trace) { trace_ = std::move(trace); }
    void trace(const std::string& text) const {
        if (trace_) trace_(text);
    }

private:
    bool write(const std::string& bytes);

    Socket socket_;
    std::string host_;
    std::unique_ptr<LineReader> reader_;
    std::unique_ptr<TlsContext> tlsContext_;
    std::unique_ptr<TlsChannel> channel_;
    TraceFn trace_;
};

struct SmtpReply {
    int code = 0;
    std::string text;
    bool positive() const { return code >= 200 && code < 400; }
};

class SmtpClient {
public:
    bool connect(const std::string& host, uint16_t port, std::string& error);
    const SmtpReply& greeting() const { return greeting_; }
    SmtpReply command(const std::string& line);
    SmtpReply hello(const std::string& name) { return command("HELO " + name); }
    SmtpReply ehlo(const std::string& name) { return command("EHLO " + name); }
    bool startTls(const std::string& caFile, std::string& error);

    SmtpReply sendMail(const std::string& from, const std::vector<std::string>& to, const std::string& raw);

    static std::string prepareData(const std::string& raw);
    SmtpReply sendPreparedData(const std::string& wire);
    SmtpReply quit();
    void close() { conn_.close(); }
    void setTrace(TraceFn t) { conn_.setTrace(std::move(t)); }

private:
    SmtpReply readReply();
    LineConnection conn_;
    SmtpReply greeting_;
};

struct Pop3Reply {
    bool ok = false;
    std::string text;
    std::string data;
};

class Pop3Client {
public:
    bool connect(const std::string& host, uint16_t port, std::string& error);
    Pop3Reply command(const std::string& line, bool multiline = false);
    Pop3Reply login(const std::string& user, const std::string& password);
    bool startTls(const std::string& caFile, std::string& error);
    Pop3Reply stat() { return command("STAT"); }

    std::vector<std::pair<int, uint64_t>> list();
    Pop3Reply retrieve(int number) { return command("RETR " + std::to_string(number), true); }
    Pop3Reply dele(int number) { return command("DELE " + std::to_string(number)); }
    Pop3Reply rset() { return command("RSET"); }
    Pop3Reply quit();

    void abort() { conn_.close(); }
    void setTrace(TraceFn t) { conn_.setTrace(std::move(t)); }

private:
    LineConnection conn_;
};

struct ImapResponse {
    std::string status;
    std::string text;
    std::vector<std::string> untagged;
    std::vector<std::string> literals;
    bool ok() const { return status == "OK"; }
};

struct ImapSummary {
    size_t seq = 0;
    uint64_t uid = 0;
    bool seen = false;
    uint64_t size = 0;
    std::string from, subject, date, files, rules;
    double spam = 0;
    int attachments = 0;
};

class ImapClient {
public:
    bool connect(const std::string& host, uint16_t port, std::string& error);
    ImapResponse command(const std::string& commandWithoutTag);
    ImapResponse login(const std::string& user, const std::string& password);
    bool startTls(const std::string& caFile, std::string& error);
    ImapResponse select(const std::string& folder, size_t* exists = nullptr);
    std::vector<ImapSummary> summaries(const std::string& set = "1:*");
    bool fetchBody(size_t seq, std::string& raw);
    std::vector<size_t> search(const std::string& criteria);
    bool startIdle();
    bool waitForUpdates(int timeoutMs, std::vector<std::string>& updates);
    ImapResponse stopIdle();
    ImapResponse logout();
    void close() { conn_.close(); }
    void setTrace(TraceFn t) { conn_.setTrace(std::move(t)); }

private:
    std::string nextTag();
    ImapResponse readResponse(const std::string& tag);

    LineConnection conn_;
    int nextTag_ = 1;
    std::string idleTag_;
};

bool parseImapSummary(const std::string& untagged, ImapSummary& out);
std::string imapQuote(const std::string& text);
}

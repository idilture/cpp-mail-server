#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "mail/net.hpp"

struct ssl_st;
struct ssl_ctx_st;

namespace mail {
class TlsContext {
public:
    static std::unique_ptr<TlsContext> forServer(const std::string& certFile, const std::string& keyFile,
                                                 std::string& error);
    static std::unique_ptr<TlsContext> forClient(const std::string& caFile, std::string& error);
    ~TlsContext();
    TlsContext(const TlsContext&) = delete;
    TlsContext& operator=(const TlsContext&) = delete;

    ssl_ctx_st* get() const { return ctx_; }

private:
    explicit TlsContext(ssl_ctx_st* ctx) : ctx_(ctx) {}
    ssl_ctx_st* ctx_;
};

class TlsChannel {
public:
    static std::unique_ptr<TlsChannel> accept(const TlsContext& ctx, int fd, std::string& error);
    static std::unique_ptr<TlsChannel> connect(const TlsContext& ctx, int fd, const std::string& host,
                                               std::string& error);
    ~TlsChannel();
    TlsChannel(const TlsChannel&) = delete;
    TlsChannel& operator=(const TlsChannel&) = delete;

    ReadStatus read(char* buffer, size_t size, size_t& got);
    bool writeAll(const std::string& data);
    size_t pending() const;
    std::string summary() const;

private:
    explicit TlsChannel(ssl_st* ssl) : ssl_(ssl) {}
    ssl_st* ssl_;
};

bool createSelfSignedCertificate(const std::string& certFile, const std::string& keyFile,
                                 const std::string& commonName, std::string& error);

}

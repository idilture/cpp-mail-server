#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace mail {
class TlsChannel;

class Socket {
public:
    Socket() = default;
    explicit Socket(int fd) : fd_(fd) {}
    ~Socket();
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    int fd() const { return fd_; }
    bool valid() const { return fd_ >= 0; }
    void close();

    void shutdownBoth();

private:
    int fd_ = -1;
};

void ignoreSigpipe();

void configureSocket(int fd, int timeoutSeconds);

Socket listenOn(const std::string& bindAddress, uint16_t port, std::string& error, int backlog = 128);
uint16_t localPort(const Socket& socket);
Socket connectTo(const std::string& host, uint16_t port, std::string& error, int timeoutSeconds = 30);

bool sendAll(int fd, const char* data, size_t length);
bool sendAll(int fd, const std::string& data);

enum class ReadStatus { Ok, Closed, TooLong, Timeout, Error };
const char* toString(ReadStatus status);

class LineReader {
public:
    LineReader(int fd, size_t maxLineLength);

    ReadStatus readLine(std::string& line);

    ReadStatus readExact(size_t n, std::string& out);

    size_t buffered() const;
    size_t discardBuffered();
    void useTls(TlsChannel* tls) { tls_ = tls; }

private:
    ReadStatus fill();

    int fd_;
    TlsChannel* tls_ = nullptr;
    size_t maxLine_;
    std::string buffer_;
    size_t pos_ = 0;
};

}

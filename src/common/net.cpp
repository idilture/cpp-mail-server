#include "mail/net.hpp"

#include "mail/tls.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace mail {
Socket::~Socket() { close(); }

Socket::Socket(Socket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

void Socket::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }

}

void Socket::shutdownBoth() {
    if (fd_ >= 0) ::shutdown(fd_, SHUT_RDWR);
}

void ignoreSigpipe() { ::signal(SIGPIPE, SIG_IGN); }

void configureSocket(int fd, int timeoutSeconds) {
    int one = 1;
#ifdef SO_NOSIGPIPE
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif

    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (timeoutSeconds > 0) {
        timeval tv{};
        tv.tv_sec = timeoutSeconds;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    }

}

Socket listenOn(const std::string& bindAddress, uint16_t port, std::string& error, int backlog) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
    addrinfo* result = nullptr;
    std::string portText = std::to_string(port);
    int rc = ::getaddrinfo(bindAddress.empty() ? nullptr : bindAddress.c_str(), portText.c_str(), &hints, &result);
    if (rc != 0) {
        error = std::string("getaddrinfo: ") + gai_strerror(rc);
        return Socket();
    }
    error = "no usable address";
    for (addrinfo* p = result; p; p = p->ai_next) {
        Socket s(::socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (!s.valid()) {
            error = std::strerror(errno);
            continue;
        }
        int one = 1;
        ::setsockopt(s.fd(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (::bind(s.fd(), p->ai_addr, p->ai_addrlen) == 0 && ::listen(s.fd(), backlog) == 0) {
            ::freeaddrinfo(result);
            error.clear();
            return s;
        }
        error = std::string("bind/listen on ") + bindAddress + ":" + portText + ": " + std::strerror(errno);
    }
    ::freeaddrinfo(result);
    return Socket();
}

uint16_t localPort(const Socket& socket) {
    sockaddr_storage addr{};
    socklen_t len = sizeof addr;
    if (::getsockname(socket.fd(), reinterpret_cast<sockaddr*>(&addr), &len) != 0) return 0;
    if (addr.ss_family == AF_INET) return ntohs(reinterpret_cast<sockaddr_in*>(&addr)->sin_port);
    if (addr.ss_family == AF_INET6) return ntohs(reinterpret_cast<sockaddr_in6*>(&addr)->sin6_port);
    return 0;
}

Socket connectTo(const std::string& host, uint16_t port, std::string& error, int timeoutSeconds) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* result = nullptr;
    std::string portText = std::to_string(port);
    int rc = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &result);
    if (rc != 0) {
        error = std::string("getaddrinfo(") + host + "): " + gai_strerror(rc);
        return Socket();
    }
    error = "no usable address";
    for (addrinfo* p = result; p; p = p->ai_next) {
        Socket s(::socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (!s.valid()) continue;
        int r;
        do {
            r = ::connect(s.fd(), p->ai_addr, p->ai_addrlen);
        } while (r != 0 && errno == EINTR);
        if (r == 0) {
            ::freeaddrinfo(result);
            configureSocket(s.fd(), timeoutSeconds);
            error.clear();
            return s;
        }
        error = std::string("connect to ") + host + ":" + portText + ": " + std::strerror(errno);
    }
    ::freeaddrinfo(result);
    return Socket();
}

bool sendAll(int fd, const char* data, size_t length) {
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (length > 0) {
        ssize_t n = ::send(fd, data, length, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data += n;
        length -= static_cast<size_t>(n);
    }
    return true;
}

bool sendAll(int fd, const std::string& data) { return sendAll(fd, data.data(), data.size()); }

const char* toString(ReadStatus status) {
    switch (status) {
        case ReadStatus::Ok: return "ok";
        case ReadStatus::Closed: return "connection closed";
        case ReadStatus::TooLong: return "line too long";
        case ReadStatus::Timeout: return "timeout";
        case ReadStatus::Error: return "socket error";
    }
    return "unknown";
}

LineReader::LineReader(int fd, size_t maxLineLength) : fd_(fd), maxLine_(maxLineLength) {}

size_t LineReader::buffered() const { return buffer_.size() - pos_ + (tls_ ? tls_->pending() : 0); }

size_t LineReader::discardBuffered() {
    size_t dropped = buffer_.size() - pos_;
    buffer_.clear();
    pos_ = 0;
    return dropped;
}

ReadStatus LineReader::fill() {
    char chunk[16384];
    for (;;) {
        ssize_t n;
        if (tls_) {
            size_t got = 0;
            ReadStatus st = tls_->read(chunk, sizeof chunk, got);
            if (st != ReadStatus::Ok) return st;
            n = static_cast<ssize_t>(got);
        } else {
            n = ::recv(fd_, chunk, sizeof chunk, 0);
        }
        if (n > 0) {
            if (pos_ > 0 && pos_ * 2 >= buffer_.size()) {
                buffer_.erase(0, pos_);
                pos_ = 0;
            }
            buffer_.append(chunk, static_cast<size_t>(n));
            return ReadStatus::Ok;
        }
        if (n == 0) return ReadStatus::Closed;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return ReadStatus::Timeout;
        return ReadStatus::Error;
    }

}

ReadStatus LineReader::readLine(std::string& line) {
    size_t scanned = 0;
    for (;;) {
        size_t nl = buffer_.find('\n', pos_ + scanned);
        if (nl != std::string::npos) {
            size_t end = nl;
            if (end > pos_ && buffer_[end - 1] == '\r') --end;
            if (end - pos_ > maxLine_) {
                pos_ = nl + 1;
                return ReadStatus::TooLong;
            }
            line.assign(buffer_, pos_, end - pos_);
            pos_ = nl + 1;
            return ReadStatus::Ok;
        }
        scanned = buffer_.size() - pos_;
        if (scanned > maxLine_ + 2) return ReadStatus::TooLong;
        ReadStatus st = fill();
        if (st != ReadStatus::Ok) return st;
    }

}

ReadStatus LineReader::readExact(size_t n, std::string& out) {
    while (buffer_.size() - pos_ < n) {
        ReadStatus st = fill();
        if (st != ReadStatus::Ok) return st;
    }
    out.assign(buffer_, pos_, n);
    pos_ += n;
    return ReadStatus::Ok;
}

}

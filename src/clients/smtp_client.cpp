#include <poll.h>

#include "mail/client.hpp"
#include "mail/message.hpp"
#include "mail/strings.hpp"

namespace mail {
bool LineConnection::open(const std::string& host, uint16_t port, std::string& error, int timeoutSeconds) {
    ignoreSigpipe();
    socket_ = connectTo(host, port, error, timeoutSeconds);
    if (!socket_.valid()) return false;
    host_ = host;

    reader_ = std::make_unique<LineReader>(socket_.fd(), 4 * 1024 * 1024);
    return true;
}

bool LineConnection::sendLine(const std::string& line) {
    trace("C: " + line);
    return write(line + "\r\n");
}

bool LineConnection::sendRaw(const std::string& bytes) { return write(bytes); }

bool LineConnection::write(const std::string& bytes) {
    if (!socket_.valid()) return false;
    return channel_ ? channel_->writeAll(bytes) : sendAll(socket_.fd(), bytes);
}

bool LineConnection::startTls(const std::string& caFile, std::string& error) {
    if (!socket_.valid() || !reader_) {
        error = "not connected";
        return false;
    }
    if (reader_->discardBuffered() > 0) {
        error = "server sent data before the TLS handshake";
        return false;
    }
    tlsContext_ = TlsContext::forClient(caFile, error);
    if (!tlsContext_) return false;
    channel_ = TlsChannel::connect(*tlsContext_, socket_.fd(), host_, error);
    if (!channel_) return false;
    reader_->useTls(channel_.get());
    trace("-- TLS handshake done: " + channel_->summary() + " --");
    return true;
}

bool LineConnection::readLine(std::string& line) {
    if (!socket_.valid() || !reader_) return false;
    return reader_->readLine(line) == ReadStatus::Ok;
}

bool LineConnection::readExact(size_t n, std::string& out) {
    if (!socket_.valid() || !reader_) return false;
    return reader_->readExact(n, out) == ReadStatus::Ok;
}

bool LineConnection::waitReadable(int timeoutMs) {
    if (!socket_.valid() || !reader_) return false;
    if (reader_->buffered() > 0) return true;
    pollfd p{socket_.fd(), POLLIN, 0};
    return ::poll(&p, 1, timeoutMs) > 0;
}

void LineConnection::close() {
    reader_.reset();
    channel_.reset();
    socket_.close();
}

bool SmtpClient::connect(const std::string& host, uint16_t port, std::string& error) {
    if (!conn_.open(host, port, error)) return false;
    greeting_ = readReply();
    if (greeting_.code != 220) {
        error = "unexpected greeting: " + std::to_string(greeting_.code) + " " + greeting_.text;
        conn_.close();
        return false;
    }
    return true;
}

SmtpReply SmtpClient::readReply() {
    SmtpReply reply;
    std::string line;
    for (;;) {
        if (!conn_.readLine(line)) return SmtpReply{0, "connection closed"};
        conn_.trace("S: " + line);
        if (line.size() < 3) return SmtpReply{0, "malformed reply: " + line};
        try {
            reply.code = std::stoi(line.substr(0, 3));
        } catch (const std::exception&) {
            return SmtpReply{0, "malformed reply: " + line};
        }
        if (!reply.text.empty()) reply.text += "\n";
        reply.text += line.size() > 4 ? line.substr(4) : "";
        if (line.size() < 4 || line[3] != '-') break;
    }
    return reply;
}

bool SmtpClient::startTls(const std::string& caFile, std::string& error) {
    SmtpReply r = command("STARTTLS");
    if (r.code != 220) {
        error = "STARTTLS refused: " + std::to_string(r.code) + " " + r.text;
        return false;
    }
    return conn_.startTls(caFile, error);
}

SmtpReply SmtpClient::command(const std::string& line) {
    if (!conn_.sendLine(line)) return SmtpReply{0, "send failed"};
    return readReply();
}

std::string SmtpClient::prepareData(const std::string& raw) { return dotStuff(raw) + ".\r\n"; }

SmtpReply SmtpClient::sendPreparedData(const std::string& wire) {
    conn_.trace("C: [" + std::to_string(wire.size()) + " bytes of message content + <CRLF>.<CRLF>]");
    if (!conn_.sendRaw(wire)) return SmtpReply{0, "send failed"};
    return readReply();
}

SmtpReply SmtpClient::sendMail(const std::string& from, const std::vector<std::string>& to, const std::string& raw) {
    SmtpReply r = command("MAIL FROM:<" + from + ">");
    if (r.code != 250) return r;
    for (const std::string& rcpt : to) {
        r = command("RCPT TO:<" + rcpt + ">");
        if (r.code != 250) {
            command("RSET");
            return r;
        }
    }
    r = command("DATA");
    if (r.code != 354) return r;
    return sendPreparedData(prepareData(raw));
}

SmtpReply SmtpClient::quit() {
    SmtpReply r = command("QUIT");
    conn_.close();
    return r;
}

}

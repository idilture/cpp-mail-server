#include "mail/tls.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <ctime>
#include <filesystem>

namespace mail {
namespace {
std::string lastError(const std::string& what) {
    unsigned long code = ERR_get_error();
    if (code == 0) return what + " failed";
    char text[256];
    ERR_error_string_n(code, text, sizeof text);
    ERR_clear_error();
    return what + ": " + text;
}

SSL_CTX* newContext(const SSL_METHOD* method) {
    SSL_CTX* ctx = SSL_CTX_new(method);
    if (!ctx) return nullptr;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);
    return ctx;
}

bool isIpAddress(const std::string& host) {
    unsigned char buf[16];
    return inet_pton(AF_INET, host.c_str(), buf) == 1 || inet_pton(AF_INET6, host.c_str(), buf) == 1;
}

std::string commonName(const X509* cert) {
    const X509_NAME* name = X509_get_subject_name(cert);
    int index = X509_NAME_get_index_by_NID(name, NID_commonName, -1);
    if (index < 0) return {};
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, index));
    return std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(data)),
                       static_cast<size_t>(ASN1_STRING_length(data)));
}

}

std::unique_ptr<TlsContext> TlsContext::forServer(const std::string& certFile, const std::string& keyFile,
                                                  std::string& error) {
    SSL_CTX* ctx = newContext(TLS_server_method());
    if (!ctx) {
        error = lastError("SSL_CTX_new");
        return nullptr;
    }
    if (SSL_CTX_use_certificate_chain_file(ctx, certFile.c_str()) != 1) {
        error = lastError("loading certificate " + certFile);
    } else if (SSL_CTX_use_PrivateKey_file(ctx, keyFile.c_str(), SSL_FILETYPE_PEM) != 1) {
        error = lastError("loading private key " + keyFile);
    } else {
        return std::unique_ptr<TlsContext>(new TlsContext(ctx));
    }
    SSL_CTX_free(ctx);
    return nullptr;
}

std::unique_ptr<TlsContext> TlsContext::forClient(const std::string& caFile, std::string& error) {
    SSL_CTX* ctx = newContext(TLS_client_method());
    if (!ctx) {
        error = lastError("SSL_CTX_new");
        return nullptr;
    }
    if (SSL_CTX_load_verify_locations(ctx, caFile.c_str(), nullptr) != 1) {
        error = lastError("loading trusted certificate " + caFile);
        SSL_CTX_free(ctx);
        return nullptr;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    return std::unique_ptr<TlsContext>(new TlsContext(ctx));
}

TlsContext::~TlsContext() { SSL_CTX_free(ctx_); }

std::unique_ptr<TlsChannel> TlsChannel::accept(const TlsContext& ctx, int fd, std::string& error) {
    SSL* ssl = SSL_new(ctx.get());
    if (!ssl || SSL_set_fd(ssl, fd) != 1) {
        error = lastError("SSL_new");
        SSL_free(ssl);
        return nullptr;
    }
    ERR_clear_error();
    if (SSL_accept(ssl) != 1) {
        error = lastError("TLS handshake");
        SSL_free(ssl);
        return nullptr;
    }
    return std::unique_ptr<TlsChannel>(new TlsChannel(ssl));
}

std::unique_ptr<TlsChannel> TlsChannel::connect(const TlsContext& ctx, int fd, const std::string& host,
                                                std::string& error) {
    SSL* ssl = SSL_new(ctx.get());
    if (!ssl || SSL_set_fd(ssl, fd) != 1) {
        error = lastError("SSL_new");
        SSL_free(ssl);
        return nullptr;
    }
    if (isIpAddress(host)) {
        X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str());
    } else {
        SSL_set_tlsext_host_name(ssl, host.c_str());
        X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), host.c_str(), 0);
    }
    ERR_clear_error();
    if (SSL_connect(ssl) != 1) {
        long verify = SSL_get_verify_result(ssl);
        if (verify != X509_V_OK)
            error = std::string("server certificate rejected: ") + X509_verify_cert_error_string(verify);
        else
            error = lastError("TLS handshake");
        SSL_free(ssl);
        return nullptr;
    }
    return std::unique_ptr<TlsChannel>(new TlsChannel(ssl));
}

TlsChannel::~TlsChannel() {
    SSL_shutdown(ssl_);
    SSL_free(ssl_);
}

ReadStatus TlsChannel::read(char* buffer, size_t size, size_t& got) {
    for (;;) {
        ERR_clear_error();
        errno = 0;
        size_t n = 0;
        if (SSL_read_ex(ssl_, buffer, size, &n) == 1) {
            got = n;
            return ReadStatus::Ok;
        }
        int e = SSL_get_error(ssl_, 0);
        if (e == SSL_ERROR_ZERO_RETURN) return ReadStatus::Closed;
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return ReadStatus::Timeout;
        if (e == SSL_ERROR_SYSCALL) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return ReadStatus::Timeout;
            if (errno == 0) return ReadStatus::Closed;
        }
        return ReadStatus::Error;
    }
}

bool TlsChannel::writeAll(const std::string& data) {
    size_t done = 0;
    while (done < data.size()) {
        size_t n = 0;
        ERR_clear_error();
        if (SSL_write_ex(ssl_, data.data() + done, data.size() - done, &n) != 1) return false;
        done += n;
    }
    return true;
}

size_t TlsChannel::pending() const { return static_cast<size_t>(SSL_pending(ssl_)); }

std::string TlsChannel::summary() const {
    std::string text = std::string(SSL_get_version(ssl_)) + ", " + SSL_get_cipher_name(ssl_);
    if (X509* cert = SSL_get1_peer_certificate(ssl_)) {
        text += ", server certificate CN=" + commonName(cert) + " verified";
        X509_free(cert);
    }
    return text;
}

bool createSelfSignedCertificate(const std::string& certFile, const std::string& keyFile,
                                 const std::string& commonNameText, std::string& error) {
    std::error_code ec;
    for (const std::string& f : {certFile, keyFile}) {
        std::filesystem::path dir = std::filesystem::path(f).parent_path();
        if (!dir.empty()) std::filesystem::create_directories(dir, ec);
    }

    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* cert = X509_new();
    bool ok = key && cert;
    if (ok) {
        X509_set_version(cert, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(cert), static_cast<long>(std::time(nullptr)));
        X509_gmtime_adj(X509_getm_notBefore(cert), -60);
        X509_gmtime_adj(X509_getm_notAfter(cert), 365L * 24 * 3600);
        X509_set_pubkey(cert, key);
        X509_NAME* name = X509_NAME_new();
        X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("Mail system test certificate"), -1, -1, 0);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(commonNameText.c_str()), -1, -1, 0);
        X509_set_subject_name(cert, name);
        X509_set_issuer_name(cert, name);
        X509_NAME_free(name);

        X509V3_CTX v3;
        X509V3_set_ctx_nodb(&v3);
        X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
        const std::pair<int, const char*> extensions[] = {
            {NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1,IP:::1"},
            {NID_basic_constraints, "critical,CA:TRUE"},
            {NID_key_usage, "critical,digitalSignature,keyCertSign"},
            {NID_ext_key_usage, "serverAuth"},
            {NID_subject_key_identifier, "hash"},
        };
        for (const auto& [nid, value] : extensions) {
            X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &v3, nid, value);
            ok = ok && ext && X509_add_ext(cert, ext, -1) == 1;
            X509_EXTENSION_free(ext);
        }
        ok = ok && X509_sign(cert, key, EVP_sha256()) > 0;
    }
    if (!ok) error = lastError("creating certificate");

    if (ok) {
        int fd = ::open(keyFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        FILE* f = fd >= 0 ? ::fdopen(fd, "w") : nullptr;
        ok = f && PEM_write_PrivateKey(f, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
        if (f) std::fclose(f);
        else if (fd >= 0) ::close(fd);
        if (!ok) error = "cannot write " + keyFile;
    }
    if (ok) {
        FILE* f = std::fopen(certFile.c_str(), "w");
        ok = f && PEM_write_X509(f, cert) == 1;
        if (f) std::fclose(f);
        if (!ok) error = "cannot write " + certFile;
    }
    X509_free(cert);
    EVP_PKEY_free(key);
    return ok;
}

}

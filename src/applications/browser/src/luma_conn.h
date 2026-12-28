#pragma once
#include <string>
#include <cstdint>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>

#ifdef LUMA_TLS
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/error.h>
#endif

#ifndef LUMA_CA_FILE
#define LUMA_CA_FILE "/etc/ssl/ca.pem"
#endif

namespace luma {

class Conn {
public:
    bool tls = false;
    bool verified = false;

    Conn() = default;
    Conn(const Conn &) = delete;
    Conn &operator=(const Conn &) = delete;
    ~Conn() { close(); }

    bool open(const std::string &host, int port, bool https, uint32_t ip, std::string &err)
    {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) { err = "socket failed"; return false; }
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = ip;
        if (connect(fd_, (struct sockaddr *)&a, sizeof a) < 0) { err = "connect failed"; close(); return false; }
        if (!https) return true;
#ifdef LUMA_TLS
        return tls_handshake(host, err);
#else
        (void)host; err = "https:// needs TLS (build with LUMA_TLS)"; close(); return false;
#endif
    }

    int send(const char *p, size_t n)
    {
#ifdef LUMA_TLS
        if (tls) {
            int r;
            do r = mbedtls_ssl_write(&ssl_, (const unsigned char *)p, n); while (retry(r));
            return r;
        }
#endif
        return (int)::write(fd_, p, n);
    }

    int recv(char *p, size_t n)
    {
#ifdef LUMA_TLS
        if (tls) {
            int r;
            do r = mbedtls_ssl_read(&ssl_, (unsigned char *)p, n); while (retry(r));
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
            return r;
        }
#endif
        return (int)::read(fd_, p, n);
    }

    void close()
    {
#ifdef LUMA_TLS
        if (tls_inited_) {
            if (tls) mbedtls_ssl_close_notify(&ssl_);
            mbedtls_ssl_free(&ssl_); mbedtls_ssl_config_free(&conf_);
            mbedtls_ctr_drbg_free(&drbg_); mbedtls_entropy_free(&ent_);
            mbedtls_x509_crt_free(&ca_);
            tls_inited_ = false; tls = false;
        }
#endif
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }

private:
    int fd_ = -1;

#ifdef LUMA_TLS
    mbedtls_ssl_context ssl_;
    mbedtls_ssl_config conf_;
    mbedtls_ctr_drbg_context drbg_;
    mbedtls_entropy_context ent_;
    mbedtls_x509_crt ca_;
    bool tls_inited_ = false;

    static bool retry(int r)
    {
        return r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
#endif
            ;
    }
    static int bio_send(void *c, const unsigned char *b, size_t n)
    { ssize_t r = ::write(*(int *)c, b, n); return r < 0 ? -0x004E : (int)r; }
    static int bio_recv(void *c, unsigned char *b, size_t n)
    { ssize_t r = ::read(*(int *)c, b, n); return r < 0 ? -0x004C : (int)r; }

    bool tls_fail(const char *what, int ret, std::string &err)
    {
        char b[120]; mbedtls_strerror(ret, b, sizeof b);
        err = std::string("TLS ") + what + ": " + b;
        close(); return false;
    }

    bool tls_handshake(const std::string &host, std::string &err)
    {
        mbedtls_ssl_init(&ssl_); mbedtls_ssl_config_init(&conf_);
        mbedtls_ctr_drbg_init(&drbg_); mbedtls_entropy_init(&ent_);
        mbedtls_x509_crt_init(&ca_);
        tls_inited_ = true;

        int ret = mbedtls_ctr_drbg_seed(&drbg_, mbedtls_entropy_func, &ent_,
                                        (const unsigned char *)"luma", 4);
        if (ret) return tls_fail("random seed", ret, err);
        ret = mbedtls_ssl_config_defaults(&conf_, MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        if (ret) return tls_fail("config", ret, err);
        mbedtls_ssl_conf_rng(&conf_, mbedtls_ctr_drbg_random, &drbg_);

        if (mbedtls_x509_crt_parse_file(&ca_, LUMA_CA_FILE) >= 0 && ca_.version != 0) {
            mbedtls_ssl_conf_ca_chain(&conf_, &ca_, nullptr);
            mbedtls_ssl_conf_authmode(&conf_, MBEDTLS_SSL_VERIFY_REQUIRED);
            verified = true;
        } else {
            mbedtls_ssl_conf_authmode(&conf_, MBEDTLS_SSL_VERIFY_NONE);   // no CA file yet
        }

        ret = mbedtls_ssl_setup(&ssl_, &conf_);
        if (ret) return tls_fail("setup", ret, err);
        ret = mbedtls_ssl_set_hostname(&ssl_, host.c_str());
        if (ret) return tls_fail("hostname", ret, err);
        mbedtls_ssl_set_bio(&ssl_, &fd_, bio_send, bio_recv, nullptr);

        while ((ret = mbedtls_ssl_handshake(&ssl_)) != 0) {
            if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
                char vb[200];
                mbedtls_x509_crt_verify_info(vb, sizeof vb, "", mbedtls_ssl_get_verify_result(&ssl_));
                for (char *q = vb; *q; ++q) if (*q == '\n') *q = ' ';
                err = std::string("certificate rejected: ") + vb;
                close(); return false;
            }
            return tls_fail("handshake", ret, err);
        }
        tls = true;
        return true;
    }
#endif
};

} // namespace luma
#pragma once
// Non-blocking HTTP(S) fetch, driven by step() calls from the UI timer.
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include "luma_http.h"
#include "url_util.h"

#ifdef LUMA_TLS
#include <mbedtls/build_info.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/error.h>
#if defined(MBEDTLS_PSA_CRYPTO_C)
#include <psa/crypto.h>
#endif
#endif

namespace luma {

class AsyncFetch {
public:
    AsyncFetch(const std::string &url, size_t max_body) : url_(url), max_(max_body) {}
    ~AsyncFetch() { teardown(); }
    AsyncFetch(const AsyncFetch &) = delete;
    AsyncFetch &operator=(const AsyncFetch &) = delete;

    // Does a bounded amount of work. Returns true once finished (check ok()).
    bool step()
    {
        if (st_ == S_DONE) return true;
        if (++idle_ > kIdleLimit) return fail("timeout");
        switch (st_) {
        case S_START:     return do_start();
        case S_HANDSHAKE: return do_handshake();
        case S_SEND:      return do_send();
        case S_RECV:      return do_recv();
        default:          return true;
        }
    }

    bool ok() const { return ok_; }
    HttpResponse &resp() { return out_; }
    const std::string &url() const { return url_; }
    size_t received() const { return raw_.size(); }

private:
    enum St { S_START, S_HANDSHAKE, S_SEND, S_RECV, S_DONE };
    static constexpr int kAgain = -2;
    static constexpr int kIdleLimit = 8000;

    std::string url_, host_, req_, raw_, err_;
    size_t max_, sent_ = 0;
    St st_ = S_START;
    int fd_ = -1, idle_ = 0, hops_ = 0;
    bool ok_ = false, https_ = false;
    HttpResponse out_;
    char rbuf_[16384];

#ifdef LUMA_TLS
    struct Tls {
        mbedtls_ssl_context ssl;
        mbedtls_ssl_config conf;
        mbedtls_entropy_context ent;
        mbedtls_ctr_drbg_context drbg;
        mbedtls_x509_crt ca;
        bool have_ca = false;
        Tls()
        {
            mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf); mbedtls_entropy_init(&ent);
            mbedtls_ctr_drbg_init(&drbg); mbedtls_x509_crt_init(&ca);
        }
        ~Tls()
        {
            mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf); mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&ent); mbedtls_x509_crt_free(&ca);
        }
    };
    std::unique_ptr<Tls> tls_;

    static int bio_send(void *c, const unsigned char *b, size_t n)
    {
        ssize_t r = ::write(*(int *)c, b, n);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                              ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        return (int)r;
    }
    static int bio_recv(void *c, unsigned char *b, size_t n)
    {
        ssize_t r = ::read(*(int *)c, b, n);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                              ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        return (int)r;       // 0 = peer closed
    }
    bool tls_err(const char *what, int r)
    {
        char buf[128];
        mbedtls_strerror(r, buf, sizeof buf);
        err_ = std::string(what) + ": " + buf;
        return false;
    }
    bool tls_init()
    {
        static bool psa_done = false;
#if defined(MBEDTLS_PSA_CRYPTO_C)
        if (!psa_done) { psa_crypto_init(); psa_done = true; }
#endif
        (void)psa_done;
        tls_.reset(new Tls);
        Tls &t = *tls_;
        const char *pers = "luma-browser";
        int r = mbedtls_ctr_drbg_seed(&t.drbg, mbedtls_entropy_func, &t.ent,
                                      (const unsigned char *)pers, strlen(pers));
        if (r) return tls_err("TLS rng seed", r);
        r = mbedtls_ssl_config_defaults(&t.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
        if (r) return tls_err("TLS config", r);
        mbedtls_ssl_conf_rng(&t.conf, mbedtls_ctr_drbg_random, &t.drbg);
        int pr = mbedtls_x509_crt_parse_file(&t.ca, "/etc/ssl/ca.pem");
        t.have_ca = (pr >= 0 && t.ca.version != 0);
        if (t.have_ca) {
            mbedtls_ssl_conf_authmode(&t.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_ca_chain(&t.conf, &t.ca, nullptr);
        } else {
            mbedtls_ssl_conf_authmode(&t.conf, MBEDTLS_SSL_VERIFY_NONE);
        }
        r = mbedtls_ssl_setup(&t.ssl, &t.conf);
        if (r) return tls_err("TLS setup", r);
        mbedtls_ssl_set_hostname(&t.ssl, host_.c_str());
        mbedtls_ssl_set_bio(&t.ssl, &fd_, bio_send, bio_recv, nullptr);
        return true;
    }
#endif

    bool fail(const std::string &msg)
    {
        out_.error = msg;
        ok_ = false;
        st_ = S_DONE;
        teardown();
        return true;
    }

    void teardown()
    {
#ifdef LUMA_TLS
        if (tls_) { mbedtls_ssl_close_notify(&tls_->ssl); tls_.reset(); }
#endif
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
    }

    bool do_start()
    {
        teardown();
        raw_.clear();
        std::string path;
        int port = 80;
        bool https = false;
        if (!parse_url(url_, host_, port, path, https)) return fail("bad URL");
        https_ = https;

        uint32_t ip = 0;
        long rc = -1;
        for (int a = 0; a < 4 && rc != 0; ++a) rc = syscall(0x1002, host_.c_str(), &ip);
        if (rc != 0) return fail("cannot resolve " + host_);

        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) return fail("socket failed");
        sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)port);
        sa.sin_addr.s_addr = ip;
        if (::connect(fd_, (sockaddr *)&sa, sizeof sa) != 0)
            return fail("connect failed errno=" + std::to_string(errno));
        int one = 1;
        ::ioctl(fd_, FIONBIO, &one);            // from here on all I/O is non-blocking

        std::string hosthdr = host_;
        if (port != 80 && port != 443) hosthdr += ":" + std::to_string(port);
        req_ = "GET " + path + " HTTP/1.0\r\nHost: " + hosthdr +
               "\r\nUser-Agent: LumaBrowser/0.2\r\nAccept: text/html,*/*\r\nConnection: close\r\n\r\n";
        sent_ = 0;
        idle_ = 0;

        if (https_) {
#ifdef LUMA_TLS
            if (!tls_init()) return fail(err_);
            st_ = S_HANDSHAKE;
#else
            return fail("build with LUMA_TLS");
#endif
        } else {
            st_ = S_SEND;
        }
        return false;
    }

    bool do_handshake()
    {
#ifdef LUMA_TLS
        int r = mbedtls_ssl_handshake(&tls_->ssl);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return false;
        if (r == 0) {
            out_.tls = true;
            out_.verified = tls_->have_ca && mbedtls_ssl_get_verify_result(&tls_->ssl) == 0;
            st_ = S_SEND;
            idle_ = 0;
            return false;
        }
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) return fail("certificate rejected");
        tls_err("TLS", r);
        return fail(err_);
#else
        return fail("build with LUMA_TLS");
#endif
    }

    int io_write(const char *p, size_t n)
    {
#ifdef LUMA_TLS
        if (tls_) {
            int r = mbedtls_ssl_write(&tls_->ssl, (const unsigned char *)p, n);
            if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) return kAgain;
            return r > 0 ? r : -1;
        }
#endif
        ssize_t r = ::write(fd_, p, n);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? kAgain : -1;
        return (int)r;
    }

    int io_read(char *p, size_t n)
    {
#ifdef LUMA_TLS
        if (tls_) {
            for (;;) {
                int r = mbedtls_ssl_read(&tls_->ssl, (unsigned char *)p, n);
                if (r > 0) return r;
                if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return kAgain;
                if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
                if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
                return -1;
            }
        }
#endif
        ssize_t r = ::read(fd_, p, n);
        if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? kAgain : -1;
        return (int)r;
    }

    bool do_send()
    {
        for (int i = 0; i < 8 && sent_ < req_.size(); ++i) {
            int n = io_write(req_.data() + sent_, req_.size() - sent_);
            if (n == kAgain) return false;
            if (n <= 0) return fail("send failed");
            sent_ += (size_t)n;
            idle_ = 0;
        }
        if (sent_ >= req_.size()) { st_ = S_RECV; idle_ = 0; }
        return false;
    }

    bool do_recv()
    {
        for (int i = 0; i < 6; ++i) {
            int n = io_read(rbuf_, sizeof rbuf_);
            if (n == kAgain) return false;
            if (n < 0 && raw_.empty()) return fail("receive failed");
            if (n <= 0) return finish();            // EOF, or an error after some data
            raw_.append(rbuf_, (size_t)n);
            idle_ = 0;
            if (raw_.size() > max_) return finish();
        }
        return false;
    }

    bool finish()
    {
        size_t he = raw_.find("\r\n\r\n");
        if (raw_.compare(0, 5, "HTTP/") != 0 || he == std::string::npos) return fail("bad response");
        out_.headers = raw_.substr(0, he);
        size_t sp = raw_.find(' ');
        out_.status = sp == std::string::npos ? 0 : atoi(raw_.c_str() + sp + 1);
        out_.final_url = url_;
        raw_.erase(0, he + 4);
        out_.body = std::move(raw_);
        raw_.clear();

        if (out_.status == 301 || out_.status == 302 || out_.status == 303 ||
            out_.status == 307 || out_.status == 308) {
            std::string loc = header_value("\n" + out_.headers, "location");
            if (loc.empty()) return fail("redirect without Location");
            std::string next = lb::resolve_url(loc, url_);
            if (next.empty()) return fail("bad redirect");
            if (++hops_ > 5) return fail("too many redirects");
            url_ = next;
            out_ = HttpResponse();
            teardown();
            st_ = S_START;
            idle_ = 0;
            return false;
        }
        ok_ = true;
        st_ = S_DONE;
        teardown();
        return true;
    }
};

} // namespace luma
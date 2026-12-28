// luma_http.h - minimal blocking HTTP/1.0 GET client for Luma OS (plain http only)
#pragma once
#include <string>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/syscall.h>
#include "luma_conn.h"
#include "url_util.h" 

struct HttpResponse {
    int status = 0;
    std::string headers, body, final_url, error;
    bool tls = false, verified = false;
};

namespace luma {

inline bool parse_url(const std::string &url, std::string &host, int &port,
                      std::string &path, bool &https)
{
    std::string u = url;
    https = false;
    if (u.compare(0, 7, "http://") == 0) u = u.substr(7);
    else if (u.compare(0, 8, "https://") == 0) { u = u.substr(8); https = true; }
    size_t slash = u.find('/');
    std::string hp = slash == std::string::npos ? u : u.substr(0, slash);
    path = slash == std::string::npos ? "/" : u.substr(slash);
    port = https ? 443 : 80;
    size_t colon = hp.find(':');
    if (colon != std::string::npos) {
        port = atoi(hp.c_str() + colon + 1);
        hp = hp.substr(0, colon);
    }
    host = hp;
    return !host.empty() && port > 0 && port < 65536;
}

inline std::string header_value(const std::string &headers, const char *name)
{
    std::string low = headers;
    for (auto &c : low) if (c >= 'A' && c <= 'Z') c += 32;
    std::string key = std::string("\n") + name + ":";
    size_t p = low.find(key);
    if (p == std::string::npos) return "";
    p += key.size();
    while (p < headers.size() && headers[p] == ' ') p++;
    size_t e = headers.find('\r', p);
    if (e == std::string::npos) e = headers.size();
    return headers.substr(p, e - p);
}


inline bool http_get(const std::string &url0, HttpResponse &out, int max_redirects = 5)
{
    std::string url = url0;
    for (int hop = 0; hop <= max_redirects; ++hop) {
        std::string host, path; int port; bool https;
        if (!parse_url(url, host, port, path, https)) { out.error = "bad URL"; return false; }

        uint32_t ip = 0;
        long rc = -1;
        for (int attempt = 0; attempt < 4 && rc != 0; ++attempt)
            rc = syscall(0x1002, host.c_str(), &ip);
        if (rc != 0) { out.error = "cannot resolve " + host; return false; }

        luma::Conn c;
        if (!c.open(host, port, https, ip, out.error)) return false;
        out.tls = c.tls; out.verified = c.verified;

        std::string req = "GET " + path +
                          " HTTP/1.0\r\nHost: " + host +
                          "\r\nUser-Agent: LumaBrowser/0.1\r\nAccept: text/html,*/*\r\nConnection: close\r\n\r\n";
        size_t sent = 0;
        while (sent < req.size()) {
            int w = c.send(req.data() + sent, req.size() - sent);
            if (w <= 0) { out.error = "send failed"; return false; }
            sent += (size_t)w;
        }

        std::string raw; char buf[2048]; int r;
        while ((r = c.recv(buf, sizeof buf)) > 0) {
            raw.append(buf, (size_t)r);
            if (raw.size() > (4u << 20)) break;
        }
        c.close();

        size_t he = raw.find("\r\n\r\n");
        if (raw.compare(0, 5, "HTTP/") != 0 || he == std::string::npos) { out.error = "bad response"; return false; }
        out.headers = raw.substr(0, he);
        out.body = raw.substr(he + 4);
        size_t sp = raw.find(' ');
        out.status = sp == std::string::npos ? 0 : atoi(raw.c_str() + sp + 1);
        out.final_url = url;

        if (out.status == 301 || out.status == 302 || out.status == 303 ||
            out.status == 307 || out.status == 308) {
            std::string loc = header_value("\n" + out.headers, "location");
            if (loc.empty()) { out.error = "redirect without Location"; return false; }
            std::string next = lb::resolve_url(loc, url);   // keeps https, handles relative paths
            if (next.empty()) { out.error = "bad redirect"; return false; }
            url = next;
            continue;
        }
        return true;
    }
    out.error = "too many redirects";
    return false;
}

} // namespace luma
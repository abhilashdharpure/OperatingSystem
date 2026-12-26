#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include <string.h>

enum { H_IDLE, H_DNS, H_CONN, H_RECV, H_DONE, H_ERR };
static int s_state, s_len;
static struct tcp_pcb *s_pcb;
static char s_host[64], s_path[96], s_msg[64], s_buf[8192];

static void set_msg(const char *m)
{
    strncpy(s_msg, m, sizeof s_msg - 1);
    s_msg[sizeof s_msg - 1] = 0;
    log_info("HTTP", "%s", s_msg);
}

static void finish(int st, const char *m)
{
    if (st == H_DONE)
    {
        char first[100]; int i = 0;
        while (i < (int)sizeof first - 1 && i < s_len && s_buf[i] != '\r' && s_buf[i] != '\n') { first[i] = s_buf[i]; i++; }
        first[i] = 0;
        log_info("HTTP", "received %d bytes: %s", s_len, first);

        const char *body = s_buf; 
        for (int k = 0; k + 3 < s_len; k++)
            if (s_buf[k] == '\r' && s_buf[k+1] == '\n' && s_buf[k+2] == '\r' && s_buf[k+3] == '\n') { body = s_buf + k + 4; break; }
        int bl = s_len - (int)(body - s_buf);
        for (int o = 0; o < bl && o < 1500; o += 100) {
            char piece[104]; int n = bl - o < 100 ? bl - o : 100;
            for (int j = 0; j < n; j++) piece[j] = (body[o + j] == '\n' || body[o + j] == '\r') ? ' ' : body[o + j];
            piece[n] = 0;
            log_info("HTTP", "%s", piece);
        }
    }
    s_state = st; set_msg(m);
    if (s_pcb) { tcp_arg(s_pcb, NULL); tcp_recv(s_pcb, NULL); tcp_err(s_pcb, NULL); tcp_close(s_pcb); s_pcb = NULL; }
}

static err_t on_recv(void *a, struct tcp_pcb *p, struct pbuf *pb, err_t e)
{
    (void)a; (void)e;
    if (!pb) { finish(H_DONE, "done"); return ERR_OK; }           /* server closed: HTTP/1.0 ends here */
    for (struct pbuf *q = pb; q; q = q->next) {
        int n = q->len;
        if (n > (int)sizeof s_buf - 1 - s_len) n = (int)sizeof s_buf - 1 - s_len;
        if (n > 0) { memcpy(s_buf + s_len, q->payload, (size_t)n); s_len += n; }
    }
    s_buf[s_len] = 0;
    tcp_recved(p, pb->tot_len);
    pbuf_free(pb);
    s_state = H_RECV;
    return ERR_OK;
}

static void on_err(void *a, err_t e) { (void)a; (void)e; s_pcb = NULL; s_state = H_ERR; set_msg("tcp error or reset"); }

static err_t on_connected(void *a, struct tcp_pcb *p, err_t e)
{
    (void)a;
    if (e != ERR_OK) { finish(H_ERR, "connect failed"); return ERR_OK; }
    static char req[200];
    int n = 0;
    const char *parts[] = { "GET ", s_path, " HTTP/1.0\r\nHost: ", s_host, "\r\nUser-Agent: LumaOS\r\nConnection: close\r\n\r\n" };
    for (int i = 0; i < 5; i++) { int l = (int)strlen(parts[i]); if (n + l < (int)sizeof req) { memcpy(req + n, parts[i], (size_t)l); n += l; } }
    tcp_write(p, req, (u16_t)n, TCP_WRITE_FLAG_COPY);
    tcp_output(p);
    s_state = H_RECV; set_msg("request sent");
    return ERR_OK;
}

static void connect_to(const ip_addr_t *ip)
{
    s_pcb = tcp_new();
    if (!s_pcb) { finish(H_ERR, "out of memory"); return; }
    tcp_err(s_pcb, on_err); tcp_recv(s_pcb, on_recv);
    s_state = H_CONN; set_msg("connecting");
    if (tcp_connect(s_pcb, ip, 80, on_connected) != ERR_OK) finish(H_ERR, "tcp_connect failed");
}

static void on_dns(const char *name, const ip_addr_t *ip, void *a)
{
    (void)name; (void)a;
    if (!ip) { finish(H_ERR, "DNS lookup failed"); return; }
    connect_to(ip);
}

static void http_start(const char *host, const char *path)
{
    if (s_pcb) finish(H_IDLE, "cancelled");
    strncpy(s_host, host, sizeof s_host - 1); s_host[sizeof s_host - 1] = 0;
    strncpy(s_path, path && *path ? path : "/", sizeof s_path - 1); s_path[sizeof s_path - 1] = 0;
    s_len = 0; s_buf[0] = 0; s_state = H_DNS; set_msg("resolving");

    ip_addr_t ip;
    log_info("HTTP", "dns lookup for %s", s_host);
    err_t r = dns_gethostbyname(s_host, &ip, on_dns, NULL);
    log_info("HTTP", "dns rc=%d", (int)r);
    if (r == ERR_OK) connect_to(&ip);
    else if (r != ERR_INPROGRESS) finish(H_ERR, "DNS error");
}

static char s_req_host[64], s_req_path[96];
static volatile int s_req;

void wifi_http_request(const char *host, const char *path)    /* any context: only records the request */
{
    strncpy(s_req_host, host, sizeof s_req_host - 1); s_req_host[sizeof s_req_host - 1] = 0;
    strncpy(s_req_path, path, sizeof s_req_path - 1); s_req_path[sizeof s_req_path - 1] = 0;
    s_req = 1;
    log_info("HTTP", "queued %s", s_req_host);
}

void wifi_http_pump(void)
{
    if (!s_req) return;
    s_req = 0;
    log_info("HTTP", "pump: starting");                  /* new */
    http_start(s_req_host, s_req_path);
}

int wifi_http_state(void)        { return s_state; }
const char *wifi_http_msg(void)  { return s_msg; }
const char *wifi_http_data(int *len) { *len = s_len; return s_buf; }
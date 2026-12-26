/* AF_INET stream sockets on top of lwIP raw TCP + DNS resolve. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "hal/vfs.h"
#include "lwip/tcp.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "lwip/mem.h"

extern volatile uint64_t pit_ticks;   /* 1000 Hz; adjust type if different */
extern void schedule(void);
extern void wifi_lwip_poll(void);

#define E_AGAIN       11
#define E_NOMEM       12
#define E_INVAL       22
#define E_PIPE        32
#define E_ISCONN      106
#define E_NOTCONN     107
#define E_TIMEDOUT    110
#define E_CONNREFUSED 111
#define E_ALREADY     114
#define E_INPROGRESS  115
#define E_CONNRESET   104
#define O_NONBLOCK_   0x800

enum { ST_NEW, ST_CONNECTING, ST_CONNECTED, ST_ERR };

struct inet_sock {
    struct tcp_pcb *pcb;
    struct pbuf *rxq;
    size_t rx_off;
    int state;
    int err;
    int fin;
};

struct sockaddr_in_k { uint16_t family; uint16_t port; uint32_t addr; uint8_t zero[8]; };

/* ---------- waiting: poll lwIP ourselves, yield to others ---------- */
static int wait_for(int (*cond)(struct inet_sock *), struct inet_sock *s, int ms)
{
    uint64_t end = pit_ticks + (uint64_t)ms;
    while (!cond(s)) {
        if (pit_ticks >= end) return -E_TIMEDOUT;
        wifi_lwip_poll();
        schedule();
    }
    return 0;
}
static int c_conn(struct inet_sock *s)  { return s->state != ST_CONNECTING; }
static int c_read(struct inet_sock *s)  { return s->rxq || s->fin || s->state == ST_ERR; }
static int c_write(struct inet_sock *s) {
    return s->state == ST_ERR || (s->pcb && tcp_sndbuf(s->pcb) > 0);
}

/* ---------- lwIP callbacks ---------- */
static err_t cb_connected(void *a, struct tcp_pcb *pcb, err_t e)
{
    log_info("INET", "tcp connected");
    (void)pcb; (void)e;
    ((struct inet_sock *)a)->state = ST_CONNECTED;
    return ERR_OK;
}


static err_t cb_recv(void *a, struct tcp_pcb *pcb, struct pbuf *p, err_t e)
{
    struct inet_sock *s = a; (void)pcb;
    if (!p) { s->fin = 1; return ERR_OK; }
    if (e != ERR_OK) { pbuf_free(p); return e; }
    if (s->rxq) pbuf_cat(s->rxq, p); else s->rxq = p;
    return ERR_OK;
}

static void cb_err(void *a, err_t e)
{
    log_info("INET", "tcp error %d", (int)e);
    struct inet_sock *s = a; (void)e;
    s->err = (s->state == ST_CONNECTING) ? E_CONNREFUSED : E_CONNRESET;
    s->pcb = NULL;                       /* lwIP already freed it */
    s->state = ST_ERR;
}

/* ---------- file operations ---------- */
static int inet_read(struct file *f, void *buf, size_t size)
{
    struct inet_sock *s = f->private_data;
    if (!s || s->state == ST_NEW) return -E_NOTCONN;
    if (!size) return 0;
    if (!c_read(s)) {
        if (f->flags & O_NONBLOCK_) return -E_AGAIN;
        int r = wait_for(c_read, s, 30000);
        if (r) return r;
    }

    if (!s->rxq) {
        log_info("INET", "read eof/err fin=%d state=%d", s->fin, s->state);
        return s->state == ST_ERR && !s->fin ? -s->err : 0;
    }
    size_t avail = s->rxq->tot_len - s->rx_off;
    size_t n = size < avail ? size : avail;
    pbuf_copy_partial(s->rxq, buf, (u16_t)n, (u16_t)s->rx_off);
    s->rx_off += n;
    if (s->pcb) tcp_recved(s->pcb, (u16_t)n);
    if (s->rx_off >= s->rxq->tot_len) { pbuf_free(s->rxq); s->rxq = NULL; s->rx_off = 0; }
    log_info("INET", "read got=%d", (int)n);
    return (int)n;
}

static int inet_write(struct file *f, const void *buf, size_t size)
{
    struct inet_sock *s = f->private_data;
    if (!s || s->state == ST_NEW) return -E_NOTCONN;
    size_t done = 0;
    while (done < size) {
        if (!s->pcb) return done ? (int)done : -E_PIPE;
        u16_t room = tcp_sndbuf(s->pcb);
        if (!room) {
            if (f->flags & O_NONBLOCK_) return done ? (int)done : -E_AGAIN;
            int r = wait_for(c_write, s, 30000);
            if (r) return done ? (int)done : r;
            continue;
        }
        size_t n = size - done; if (n > room) n = room;
        err_t e = tcp_write(s->pcb, (const char *)buf + done, (u16_t)n, TCP_WRITE_FLAG_COPY);
        if (e == ERR_MEM) {                       /* queue full: let it drain */
            tcp_output(s->pcb);
            if (f->flags & O_NONBLOCK_) return done ? (int)done : -E_AGAIN;
            wifi_lwip_poll(); schedule(); continue;
        }
        if (e != ERR_OK) return done ? (int)done : -E_PIPE;
        done += n;
        tcp_output(s->pcb);
    }
    log_info("INET", "write req=%d sent=%d", (int)size, (int)done);
    return (int)done;
}

static int inet_can_read(struct file *f)  { struct inet_sock *s = f->private_data; return s && c_read(s); }
static int inet_can_write(struct file *f) {
    struct inet_sock *s = f->private_data;
    return s && s->state != ST_CONNECTING && s->state != ST_NEW && c_write(s);
}

static int inet_close(struct file *f)
{
    log_info("INET", "close");
    struct inet_sock *s = f->private_data;
    if (!s) return 0;
    if (s->pcb) {
        tcp_arg(s->pcb, NULL); tcp_recv(s->pcb, NULL); tcp_err(s->pcb, NULL);
        if (tcp_close(s->pcb) != ERR_OK) tcp_abort(s->pcb);
    }
    if (s->rxq) pbuf_free(s->rxq);
    mem_free(s);
    f->private_data = NULL;
    return 0;
}

static struct file_operations inet_fops = {
    .read = inet_read, .write = inet_write, .close = inet_close,
    .can_read = inet_can_read, .can_write = inet_can_write,
};

/* ---------- API for sys_socket.c / syscall layer ---------- */

/* Call from sys_socket when domain == 2 (AF_INET), type == 1 (SOCK_STREAM).
   `f` is the freshly allocated struct file for the new fd. Returns 0 or -errno. */
int inet_attach(struct file *f)
{
    f->fops = &inet_fops;
    f->private_data = NULL;
    struct inet_sock *s = mem_calloc(1, sizeof *s);
    if (!s) return -E_NOMEM;
    f->private_data = s;
    return 0;
}

int inet_is_socket(struct file *f) { return f && f->fops == &inet_fops; }

int inet_connect(struct file *f, const void *addr, int len)
{
    struct inet_sock *s = f->private_data;
    const struct sockaddr_in_k *sa = addr;
    if (!s || len < 8 || sa->family != 2) return -E_INVAL;
    if (s->state == ST_CONNECTED) return -E_ISCONN;
    if (s->state == ST_CONNECTING) return -E_ALREADY;
    if (s->state == ST_ERR) return -s->err;

    s->pcb = tcp_new();
    if (!s->pcb) return -E_NOMEM;
    tcp_arg(s->pcb, s);
    tcp_recv(s->pcb, cb_recv);
    tcp_err(s->pcb, cb_err);

    ip_addr_t ip;
    ip_addr_set_ip4_u32(&ip, sa->addr);              /* already network order */
    s->state = ST_CONNECTING;
    if (tcp_connect(s->pcb, &ip, (u16_t)((sa->port >> 8) | (sa->port << 8)), cb_connected) != ERR_OK) {
        tcp_abort(s->pcb); s->pcb = NULL; s->state = ST_NEW;
        return -E_NOMEM;
    }

    log_info("INET", "connect start ip=%x port=%d", sa->addr, (int)((sa->port >> 8) | ((sa->port & 255) << 8)));
    tcp_output(s->pcb);
    if (f->flags & O_NONBLOCK_) return -E_INPROGRESS;
    int r = wait_for(c_conn, s, 15000);
    if (r)
    {
        log_info("INET", "connect timeout");
        return r;
    }

    log_info("INET", "connect done state=%d err=%d", s->state, s->err);
    return s->state == ST_CONNECTED ? 0 : -s->err;
}

/* SO_ERROR for non-blocking connect */
int inet_so_error(struct file *f)
{
    struct inet_sock *s = f->private_data;
    return (s && s->state == ST_ERR) ? s->err : 0;
}

int inet_shutdown(struct file *f, int how)       /* 0=RD 1=WR 2=RDWR */
{
    struct inet_sock *s = f->private_data;
    if (!s || !s->pcb) return -E_NOTCONN;
    tcp_shutdown(s->pcb, how == 0 || how == 2, how == 1 || how == 2);
    return 0;
}

static void fill_sin(struct sockaddr_in_k *o, const ip_addr_t *ip, u16_t port)
{
    memset(o, 0, sizeof *o);
    o->family = 2;
    o->port = (uint16_t)((port >> 8) | (port << 8));
    o->addr = ip4_addr_get_u32(ip_2_ip4(ip));
}
int inet_getsockname(struct file *f, void *out)
{ struct inet_sock *s = f->private_data; if (!s || !s->pcb) return -E_NOTCONN;
  fill_sin(out, &s->pcb->local_ip, s->pcb->local_port); return 0; }
int inet_getpeername(struct file *f, void *out)
{ struct inet_sock *s = f->private_data; if (!s || !s->pcb) return -E_NOTCONN;
  fill_sin(out, &s->pcb->remote_ip, s->pcb->remote_port); return 0; }

/* ---------- DNS ---------- */
static volatile int dns_state;      /* 0 pending, 1 ok, 2 fail */
static volatile uint32_t dns_addr;
static void dns_cb(const char *n, const ip_addr_t *ip, void *a)
{ (void)n; (void)a;
  if (ip) { dns_addr = ip4_addr_get_u32(ip_2_ip4(ip)); dns_state = 1; } else dns_state = 2; }

/* out_be = IPv4 address in network byte order. Returns 0 or -errno. */
int inet_resolve(const char *name, uint32_t *out_be)
{
    ip_addr_t ip;
    dns_state = 0;
    err_t e = dns_gethostbyname(name, &ip, dns_cb, NULL);
    if (e == ERR_OK) { *out_be = ip4_addr_get_u32(ip_2_ip4(&ip)); return 0; }
    if (e != ERR_INPROGRESS) return -E_INVAL;
    uint64_t end = pit_ticks + 8000;
    while (!dns_state) {
        if (pit_ticks >= end) return -E_TIMEDOUT;
        wifi_lwip_poll(); schedule();
    }
    if (dns_state != 1) return -E_INVAL;
    *out_be = dns_addr;
    return 0;
}

/* syscall: luma_resolve(const char *name, uint32_t *ip_be) */
long sys_luma_resolve(const char *uname, uint32_t *uip)
{
    char name[256]; size_t i = 0;
    for (; i < sizeof name - 1 && uname[i]; i++) name[i] = uname[i];
    name[i] = 0;
    uint32_t ip; int r = inet_resolve(name, &ip);
    if (r) return r;
    *uip = ip;
    return 0;
}
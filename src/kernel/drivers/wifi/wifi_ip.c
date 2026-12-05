#include "wifi_ip.h"
#include "wifi_net.h"
#include <string.h>

extern uint64_t pit_get_ticks(void);

static uint8_t s_ip[4], s_mask[4], s_gw[4], s_dns[4], s_srv[4], s_offer_ip[4], s_gw_mac[6];
static volatile int s_offer, s_ack, s_gw_known;
static volatile uint32_t s_echo_seq, s_echo_rtt;
static uint32_t s_xid;
static uint64_t s_echo_t0;
static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t ZERO4[4] = { 0, 0, 0, 0 }, BCAST4[4] = { 255, 255, 255, 255 };

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static unsigned get16(const uint8_t *p)   { return (unsigned)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p)   { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t csum(const uint8_t *p, int n)
{
    uint32_t s = 0;
    for (; n > 1; n -= 2, p += 2) s += (uint32_t)(p[0] << 8 | p[1]);
    if (n) s += (uint32_t)(p[0] << 8);
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

static int send_ip(const uint8_t *dmac, const uint8_t *src, const uint8_t *dst, uint8_t proto, const uint8_t *pay, int pl)
{
    static uint8_t b[400];
    if (20 + pl > (int)sizeof b) return -1;
    memset(b, 0, 20);
    b[0] = 0x45; put16(b + 2, (unsigned)(20 + pl)); put16(b + 4, 0x4C55); b[8] = 64; b[9] = proto;
    memcpy(b + 12, src, 4); memcpy(b + 16, dst, 4);
    put16(b + 10, csum(b, 20));
    memcpy(b + 20, pay, pl);
    return wifi_net_send(dmac, 0x0800, b, 20 + pl);
}

static void send_arp(unsigned oper, const uint8_t *tha, const uint8_t *tpa)
{
    uint8_t a[28];
    put16(a, 1); put16(a + 2, 0x0800); a[4] = 6; a[5] = 4; put16(a + 6, oper);
    memcpy(a + 8, wifi_net_mac(), 6); memcpy(a + 14, s_ip, 4);
    memcpy(a + 18, tha, 6);           memcpy(a + 24, tpa, 4);
    wifi_net_send(oper == 1 ? BCAST : tha, 0x0806, a, 28);
}

static int dhcp_build(uint8_t *m, int type)
{
    memset(m, 0, 240);
    m[0] = 1; m[1] = 1; m[2] = 6;
    m[4] = (uint8_t)(s_xid >> 24); m[5] = (uint8_t)(s_xid >> 16); m[6] = (uint8_t)(s_xid >> 8); m[7] = (uint8_t)s_xid;
    memcpy(m + 28, wifi_net_mac(), 6);                         /* flags stay 0: ask the server for a unicast reply */
    m[236] = 99; m[237] = 130; m[238] = 83; m[239] = 99;
    int o = 240;
    m[o++] = 53; m[o++] = 1; m[o++] = (uint8_t)type;
    m[o++] = 61; m[o++] = 7; m[o++] = 1; memcpy(m + o, wifi_net_mac(), 6); o += 6;
    if (type == 3) {
        m[o++] = 50; m[o++] = 4; memcpy(m + o, s_offer_ip, 4); o += 4;
        m[o++] = 54; m[o++] = 4; memcpy(m + o, s_srv, 4);      o += 4;
    }
    m[o++] = 55; m[o++] = 4; m[o++] = 1; m[o++] = 3; m[o++] = 6; m[o++] = 51;
    m[o++] = 255;
    return o;
}

static int send_dhcp(int type)
{
    static uint8_t u[8 + 300];
    int o = dhcp_build(u + 8, type);
    put16(u, 68); put16(u + 2, 67); put16(u + 4, (unsigned)(8 + o)); put16(u + 6, 0);
    return send_ip(BCAST, ZERO4, BCAST4, 17, u, 8 + o);
}

static void dhcp_rx(const uint8_t *m, int n)
{
    if (n < 241 || m[0] != 2 || get32(m + 4) != s_xid) return;
    if (memcmp(m + 28, wifi_net_mac(), 6)) return;
    if (m[236] != 99 || m[237] != 130 || m[238] != 83 || m[239] != 99) return;
    int type = 0;
    uint8_t mask[4] = {0}, gw[4] = {0}, dns[4] = {0}, srv[4] = {0};
    for (int i = 240; i < n; ) {
        uint8_t c = m[i++];
        if (c == 255) break;
        if (c == 0) continue;
        if (i >= n) break;
        int l = m[i++];
        if (i + l > n) break;
        if (c == 53) type = m[i];
        else if (l >= 4 && c == 1)  memcpy(mask, m + i, 4);
        else if (l >= 4 && c == 3)  memcpy(gw,   m + i, 4);
        else if (l >= 4 && c == 6)  memcpy(dns,  m + i, 4);
        else if (l >= 4 && c == 54) memcpy(srv,  m + i, 4);
        i += l;
    }
    if (type == 2 && !s_offer) {
        memcpy(s_offer_ip, m + 16, 4); memcpy(s_srv, srv, 4);
        memcpy(s_mask, mask, 4); memcpy(s_gw, gw, 4); memcpy(s_dns, dns, 4);
        s_offer = 1;
    } else if (type == 5 && s_offer && !s_ack) {
        memcpy(s_ip, m + 16, 4);
        if (mask[0]) memcpy(s_mask, mask, 4);
        if (gw[0])   memcpy(s_gw, gw, 4);
        if (dns[0])  memcpy(s_dns, dns, 4);
        s_ack = 1;
    }
}

static void ip_rx(const uint8_t *src_mac, const uint8_t *p, int n)
{
    if (n < 20 || (p[0] >> 4) != 4) return;
    int ihl = (p[0] & 15) * 4, tl = (int)get16(p + 2);
    if (tl > n) tl = n;
    if (ihl < 20 || tl < ihl) return;
    const uint8_t *pay = p + ihl;
    int pl = tl - ihl;

    if (p[9] == 17 && pl >= 8) {
        if (get16(pay) == 67 && get16(pay + 2) == 68) dhcp_rx(pay + 8, pl - 8);
    } else if (p[9] == 1 && pl >= 8) {
        if (pay[0] == 8 && s_ip[0] && !memcmp(p + 16, s_ip, 4) && pl <= 360) {          /* answer pings sent to us */
            static uint8_t r[400];
            memcpy(r, pay, pl); r[0] = 0; r[2] = r[3] = 0;
            put16(r + 2, csum(r, pl));
            send_ip(src_mac, s_ip, p + 12, 1, r, pl);
        } else if (pay[0] == 0 && get16(pay + 4) == 0x4C55) {
            s_echo_rtt = (uint32_t)(pit_get_ticks() - s_echo_t0);
            s_echo_seq = get16(pay + 6);
        }
    }
}

static void eth_rx(const uint8_t *src, uint16_t et, const uint8_t *p, int n)
{
    if (et == 0x0800) ip_rx(src, p, n);
    else if (et == 0x0806 && n >= 28 && get16(p) == 1 && get16(p + 2) == 0x0800) {
        unsigned oper = get16(p + 6);
        if (oper == 2 && s_gw[0] && !memcmp(p + 14, s_gw, 4)) { memcpy(s_gw_mac, p + 8, 6); s_gw_known = 1; }
        if (oper == 1 && s_ip[0] && !memcmp(p + 24, s_ip, 4)) send_arp(2, p + 8, p + 14);   /* who has our address? */
    }
}

static int wait_for(volatile int *flag, int ms)
{
    for (int t = 0; t < ms && !*flag; t += 50) wifi_net_poll(50);
    return *flag;
}

int wifi_ip_run(wifi_ip_result_t *r)
{
    uint32_t lo, hi;
    memset(r, 0, sizeof *r);
    memset(s_ip, 0, 4); memset(s_gw, 0, 4); s_offer = s_ack = s_gw_known = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    s_xid = lo ^ 0x4C554D41u;
    wifi_net_set_rx(eth_rx);

    for (int t = 0; t < 4 && !s_offer; t++) { send_dhcp(1); r->discovers++; wait_for(&s_offer, 2500); }
    if (!s_offer) { r->code = -1; return -1; }

    for (int t = 0; t < 3 && !s_ack; t++) { send_dhcp(3); wait_for(&s_ack, 2000); }
    memcpy(r->ip, s_ip, 4); memcpy(r->mask, s_mask, 4); memcpy(r->gw, s_gw, 4); memcpy(r->dns, s_dns, 4);
    if (!s_ack) { r->code = -2; return -2; }

    for (int t = 0; t < 4 && !s_gw_known; t++) { send_arp(1, (const uint8_t[6]){0}, s_gw); wait_for(&s_gw_known, 500); }
    if (!s_gw_known) { r->code = -3; return -3; }

    for (int i = 0; i < 3; i++) {
        uint8_t e[8 + 32];
        e[0] = 8; e[1] = 0; e[2] = e[3] = 0; put16(e + 4, 0x4C55); put16(e + 6, (unsigned)(i + 1));
        for (int k = 0; k < 32; k++) e[8 + k] = (uint8_t)('a' + (k % 23));
        put16(e + 2, csum(e, sizeof e));
        s_echo_seq = 0; s_echo_t0 = pit_get_ticks();
        send_ip(s_gw_mac, s_ip, s_gw, 1, e, sizeof e);
        for (int t = 0; t < 1000 && s_echo_seq != (uint32_t)(i + 1); t += 50) wifi_net_poll(50);
        if (s_echo_seq == (uint32_t)(i + 1)) { r->ping_ms = (int)s_echo_rtt; r->code = 0; return 0; }
    }
    r->code = -4;
    return -4;
}
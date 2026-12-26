#include <string.h>
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/pbuf.h"
#include "lwip/dns.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "wifi_net.h"

static struct netif s_nif;
// extern uint64_t pit_get_ticks(void);
uint32_t sys_now(void) { return (uint32_t)pit_get_ticks(); }    /* lwIP time in milliseconds */


int atoi(const char *s)                       /* lwIP's netif_find() needs it; the kernel has no libc */
{
    int sign = 1, v = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { sign = -1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return sign * v;
}

static err_t nif_out(struct netif *n, struct pbuf *p)              /* ethernet frame -> 802.11 data frame */
{
    static uint8_t buf[600];
    (void)n;
    if (p->tot_len < 14 || p->tot_len > sizeof buf) return ERR_BUF;
    pbuf_copy_partial(p, buf, p->tot_len, 0);
    uint16_t et = (uint16_t)(buf[12] << 8 | buf[13]);
    return wifi_net_send(buf, et, buf + 14, (int)p->tot_len - 14) == 0 ? ERR_OK : ERR_IF;
}

#define RQ 8                                                       /* frames from the receive path wait here: lwIP is not re-entrant */
static struct { uint16_t len; uint8_t d[1536]; } s_rq[RQ];
static volatile int s_rh, s_rt;

static void on_rx(const uint8_t *src, uint16_t et, const uint8_t *pl, int len)
{
    int nx = (s_rh + 1) % RQ;
    if (nx == s_rt || len > 1500) return;                          /* queue full: drop, TCP resends */
    // memcpy(s_rq[s_rh].d, wifi_net_mac(), 6);
    memcpy(s_rq[s_rh].d, wifi_net_last_dst(), 6);
    memcpy(s_rq[s_rh].d + 6, src, 6);
    s_rq[s_rh].d[12] = (uint8_t)(et >> 8); s_rq[s_rh].d[13] = (uint8_t)et;
    memcpy(s_rq[s_rh].d + 14, pl, (size_t)len);
    s_rq[s_rh].len = (uint16_t)(14 + len);
    s_rh = nx;
}

static err_t nif_init(struct netif *n)
{
    n->name[0] = 'w'; n->name[1] = 'l';
    n->output = etharp_output; n->linkoutput = nif_out;
    n->mtu = 400;
    n->hwaddr_len = 6; memcpy(n->hwaddr, wifi_net_mac(), 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    return ERR_OK;
}

void wifi_lwip_up(const uint8_t ip[4], const uint8_t gw[4], const uint8_t dns[4])
{
    static int started;
    if (!started) { lwip_init(); started = 1; }
    ip4_addr_t a, m, g, d;
    IP4_ADDR(&a, ip[0], ip[1], ip[2], ip[3]);
    IP4_ADDR(&m, 255, 255, 255, 0);                                /* use the mask from DHCP if wifi_ip returns one */
    IP4_ADDR(&g, gw[0], gw[1], gw[2], gw[3]);
    IP4_ADDR(&d, dns[0], dns[1], dns[2], dns[3]);
    s_rh = s_rt = 0;
    netif_add(&s_nif, &a, &m, &g, NULL, nif_init, ethernet_input);
    netif_set_default(&s_nif);
    netif_set_up(&s_nif);
    dns_setserver(0, &d);
    wifi_net_set_rx(on_rx);                                        /* after wifi_ip_run, which has its own handler */
}

void wifi_lwip_down(void) { netif_remove(&s_nif); s_rh = s_rt = 0; }

void wifi_lwip_poll(void)                                          /* call often */
{
    static int once;
    if (!once) { once = 1; log_info("LWIP", "poll running"); }
    extern void wifi_http_pump(void);
    wifi_http_pump();
    while (s_rt != s_rh) {
        struct pbuf *p = pbuf_alloc(PBUF_RAW, s_rq[s_rt].len, PBUF_POOL);
        if (p) { pbuf_take(p, s_rq[s_rt].d, s_rq[s_rt].len); if (s_nif.input(p, &s_nif) != ERR_OK) pbuf_free(p); }
        s_rt = (s_rt + 1) % RQ;
    }
    sys_check_timeouts();
}


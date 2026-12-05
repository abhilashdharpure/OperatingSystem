#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"
#include "rtw_compat.h"
#include "rtw_consts.h"
#include "wifi.h"
#include "wifi_driver.h"

extern void msleep(uint32_t ms);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);
void *rtl8723de_dma_page(uint64_t *pa);
void rtl8723de_rx_poll(void);
extern uint8_t  *g_tx_mgmt_va;
extern uint64_t  g_tx_mgmt_pa;

#define TX_DESC_SZ      40            /* chip->tx_pkt_desc_sz: verify with the grep */
#define TX_OLD_FB_LIMIT 0             /* set to 1 if the grep shows .old_datarate_fb_limit = true */
#define TXBD_IDX_MGMT   0x3B0         /* RTK_PCI_TXBD_IDX_MGMTQ: low 12 bits host index, bits 27:16 hardware index */
#define TX_RING_LEN     16            /* equals TX_RING_ENTRIES in rtl8723de_rx.c */
#define SLOT_SZ         512
#define SLOTS           8
#define QSEL_MGMT       18            /* TX_DESC_QSEL_MGMT, from tx.h */
#define RATEID_B_20M    8             /* verify */
#define RATEID_G        7             /* verify */
#define DESC_RATE_1M    0             /* verify */
#define DESC_RATE_6M    4             /* verify */
#define RTL_REG_MACID   0x0610        /* station MAC address (6 bytes); the BSSID register follows at 0x0618 */


#define TX_OLD_FB_LIMIT 1             /* the 8723D sets .old_datarate_fb_limit = true */

struct txbd { uint16_t buf_size; uint16_t psb_len; uint32_t dma; } __attribute__((packed));

static uint8_t  *pool;
static uint64_t  pool_pa;
static uint32_t  wp;
static int       ready;

int rtl8723de_tx_init(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    if (!g_tx_mgmt_va) return -1;
    pool = rtl8723de_dma_page(&pool_pa);
    if (!pool) return -2;
    wp = 0;
    for (int i = 0; i < 6; i++)
    {
        rtl_w8(RTL_REG_MACID + i, d->mac[i]);
    }
        ready = 1;
    d->tx_ready = 1;
    return 0;
}

static void desc_checksum(uint8_t *desc)
{
    uint32_t *w = (uint32_t *)desc;
    const uint16_t *p = (const uint16_t *)desc;
    uint16_t c = 0;
    w[7] &= ~0xFFFFu;                                         /* the checksum field itself counts as zero */
    for (int i = 0; i < 16; i++) c ^= p[i];                   /* first 32 bytes, as sixteen 16-bit words */
    w[7] |= c;
}

int rtl8723de_tx_mgmt(const uint8_t *frame, size_t len, int rate)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    if (!ready) return -1;
    if (len < 24 || len + TX_DESC_SZ > SLOT_SZ) return -2;

    uint32_t hw = (rtl_r32(TXBD_IDX_MGMT) >> 16) & 0xFFF;
    uint32_t inflight = (wp + TX_RING_LEN - hw) % TX_RING_LEN;
    if (inflight >= SLOTS) { d->tx_full++; return -3; }

    uint32_t slot = wp % SLOTS;
    uint8_t *desc = pool + slot * SLOT_SZ;
    uint64_t desc_pa = pool_pa + (uint64_t)slot * SLOT_SZ;
    memset(desc, 0, TX_DESC_SZ);
    memcpy(desc + TX_DESC_SZ, frame, len);

    uint32_t *w = (uint32_t *)desc;
    uint32_t bmc = frame[4] & 1;                              /* group-addressed destination */
    uint32_t rid = rate >= DESC_RATE_6M ? RATEID_G : RATEID_B_20M;
    w[0] = (uint32_t)len | ((uint32_t)TX_DESC_SZ << 16) | (bmc << 24) | (1u << 26) | (1u << 31);   /* size, offset, BMC, LS, DISQSELSEQ */
    w[1] = (QSEL_MGMT << 8) | (rid << 16);                    /* MACID 0, queue select, rate id */
    w[3] = (1u << 8) | (1u << 10);                            /* USE_RATE | DISDATAFB */
    w[4] = (uint32_t)rate & 0x7F;
#if TX_OLD_FB_LIMIT
    w[4] |= 0x1Fu << 8;
#endif
    w[8] = 1u << 15;                                          /* EN_HWSEQ: the hardware numbers management frames */
    desc_checksum(desc);

    struct txbd *bd = (struct txbd *)(g_tx_mgmt_va + (size_t)wp * 16);
    uint32_t total = TX_DESC_SZ + (uint32_t)len;
    memset(bd, 0, 16);
    bd[0].psb_len  = (uint16_t)((total - 1) / 128 + 1);
    bd[0].buf_size = TX_DESC_SZ;
    bd[0].dma      = (uint32_t)desc_pa;
    bd[1].buf_size = (uint16_t)len;
    bd[1].dma      = (uint32_t)(desc_pa + TX_DESC_SZ);

    memcpy(d->tx_desc, desc, TX_DESC_SZ);
    wp = (wp + 1) % TX_RING_LEN;
    d->tx_wp = (uint16_t)wp;
    d->tx_sent++;
    __sync_synchronize();
    rtl_w16(TXBD_IDX_MGMT, (uint16_t)wp);                     /* kick the queue */
    return 0;
}

static size_t build_probe_req(uint8_t *f, const uint8_t *sa, const uint8_t *ssid, size_t sl, uint8_t ch)
{
    static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };   /* 1 2 5.5 11 (basic), 6 9 12 18 */
    size_t o = 0;
    if (sl > 32) sl = 32;
    f[o++] = 0x40; f[o++] = 0x00;                             /* frame control: management, probe request */
    f[o++] = 0;    f[o++] = 0;                                /* duration */
    memset(f + o, 0xFF, 6); o += 6;                           /* destination: broadcast */
    memcpy(f + o, sa, 6);   o += 6;                           /* source: our address */
    memset(f + o, 0xFF, 6); o += 6;                           /* BSSID: wildcard */
    f[o++] = 0;    f[o++] = 0;                                /* sequence control (the hardware fills it in) */
    f[o++] = 0;    f[o++] = (uint8_t)sl;                      /* SSID element */
    memcpy(f + o, ssid, sl); o += sl;
    memcpy(f + o, rates, sizeof rates); o += sizeof rates;    /* supported rates */
    f[o++] = 3;    f[o++] = 1;    f[o++] = ch;                /* DS parameter set: channel */
    f[o++] = 50;   f[o++] = 4;    f[o++] = 0x30; f[o++] = 0x48; f[o++] = 0x60; f[o++] = 0x6C;   /* extended rates 24 36 48 54 */
    return o;
}

/* Sends directed probe requests and returns how many probe responses came back addressed to us (< 0 on error). */
int rtl8723de_probe_ap(const uint8_t *ssid, size_t sl, uint8_t ch)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint8_t f[128];
    static const int rates[2] = { DESC_RATE_1M, DESC_RATE_6M };

    if (!ready) return -1;
    size_t n = build_probe_req(f, d->mac, ssid, sl, ch);
    uint32_t before = d->rx_to_us;
    int rc = 0;

    for (int r = 0; r < 2 && rc == 0; r++) {
        for (int k = 0; k < 2 && rc == 0; k++) {
            rc = rtl8723de_tx_mgmt(f, n, rates[r]);
            for (int j = 0; j < 25; j++) { rtl8723de_rx_poll(); msleep(2); }      /* listen about 50 ms */
        }
    }
    d->tx_idx_raw = rtl_r32(TXBD_IDX_MGMT);
    if (rc < 0) return -2;
    return (int)(d->rx_to_us - before);
}
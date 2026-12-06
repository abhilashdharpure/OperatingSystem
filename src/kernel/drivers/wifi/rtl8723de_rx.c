#include <stdint.h>
#include <string.h>
#include "debug.h"
#include "paging.h"
#include "pmm.h"
#include "boot_paging.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"
#include "rtw_compat.h"
#include "rtw_consts.h"
#include "wifi.h"
#include "wifi_driver.h"
#include "wifi_assoc.h"
#include "wifi_hs.h"
#include "wifi_net.h"

/* register map, from the pci.h printout */
#define PCI_CTRL         0x300
#define PCI_RST_TRXDMA   BIT(20)
#define PCI_RX_TAG_EN    BIT(15)
#define PCI_TXBD_DESA_BCNQ 0x308
#define PCI_RXBD_DESA    0x338
#define PCI_RXBD_NUM     0x382
#define PCI_RXBD_IDX     0x3B4                    /* low 12 bits: host index; bits 27:16: hardware index */
#define PCI_TXBD_RWPTR_CLR 0x39C

#define BIT_CBSSID_BCN              BIT(7)
#define BIT_CBSSID_DATA             BIT(6)
#define RX_LEN 64
#define RX_BUF 4096
#define TX_RING_ENTRIES 16

uint8_t  *g_tx_mgmt_va;
uint64_t  g_tx_mgmt_pa;

extern uint64_t pit_get_ticks(void);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);
int wifi_parse_mgmt_frame(const uint8_t *f, size_t len, int8_t rssi, uint8_t rx_channel, wifi_network_t *out);
int wifi_publish_network(const wifi_network_t *network);

static uint64_t rx_buf_pa[RX_LEN];


struct rx_bd { volatile uint16_t buf_size; volatile uint16_t total_pkt_size; volatile uint32_t dma; } __attribute__((packed));

static struct rx_bd *rx_bd;
static uint8_t *rx_buf[RX_LEN];
static uint32_t rx_rp, rx_tag;
static uint8_t cur_channel = 1;

void rtl8723de_rx_set_channel_hint(uint8_t ch) { cur_channel = ch; }

extern uint64_t g_root_image_base, g_root_image_size;

static void *dma_page(uint64_t *pa)
{
    for (int tries = 0; tries < 64; tries++) {
        uint64_t p = pmm_alloc_page();
        if (!p) return 0;
        int in_img = g_root_image_size && p + 4096 > g_root_image_base && p < g_root_image_base + g_root_image_size;
        if (in_img || p >= 0x100000000ULL) {              /* never give the chip a page it must not write, or one above 4 GiB */
            rtl8723de_diag_ptr()->rx_pa_skipped++;
            continue;
        }
        *pa = p;
        void *v = (void *)(DIRECT_MAP_BASE + p);
        memset(v, 0, 4096);
        return v;
    }
    return 0;
}

void *rtl8723de_dma_page(uint64_t *pa) { return dma_page(pa); }

int rtl8723de_rx_rings_init(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint64_t pa, bd_pa;

    rx_bd = dma_page(&bd_pa);
    d->rx_bd_pa = bd_pa;
    if (!rx_bd) { d->rx_rc = -1; return -1; }
    for (int i = 0; i < RX_LEN; i++) {
        rx_buf[i] = dma_page(&pa);
        rx_buf_pa[i] = pa;
        if (!d->rx_buf_pa_min || pa < d->rx_buf_pa_min) d->rx_buf_pa_min = pa;
        if (pa > d->rx_buf_pa_max) d->rx_buf_pa_max = pa;

        if (!rx_buf[i]) { d->rx_rc = -1; return -1; }
        rx_bd[i].buf_size = RX_BUF;
        rx_bd[i].total_pkt_size = 0;
        rx_bd[i].dma = (uint32_t)pa;
    }

    /* what Linux's rtw_pci_reset_buf_desc does */
    rtl_w8(PCI_CTRL + 3, (uint8_t)(rtl_r8(PCI_CTRL + 3) | 0xF7));
    if (!dma_page(&pa)) { d->rx_rc = -1; return -1; }
    rtl_w32(PCI_TXBD_DESA_BCNQ, (uint32_t)pa);
    static const struct { uint16_t desa, num; } txq[] = {              /* MGMT, BK, BE, VI, VO, HI0 */
        { 0x310, 0x380 }, { 0x330, 0x38A }, { 0x328, 0x388 }, { 0x320, 0x386 }, { 0x318, 0x384 }, { 0x340, 0x38C } };

    for (unsigned i = 0; i < sizeof txq / sizeof txq[0]; i++) {
        void *v = dma_page(&pa);
        if (!v) { d->rx_rc = -1; return -1; }
        if (i == 0) { g_tx_mgmt_va = v; g_tx_mgmt_pa = pa; }          /* the first entry is the MGMT queue */
        rtl_w16(txq[i].num, TX_RING_ENTRIES);
        rtl_w32(txq[i].desa, (uint32_t)pa);
    }
    rtl_w16(PCI_RXBD_NUM, RX_LEN);
    rtl_w32(PCI_RXBD_DESA, (uint32_t)bd_pa);
    rtl_w32(PCI_TXBD_RWPTR_CLR, 0xFFFFFFFFu);                           /* reset read/write pointers */
    rtl_w32(PCI_CTRL, rtl_r32(PCI_CTRL) | PCI_RST_TRXDMA | PCI_RX_TAG_EN);   /* the DMA reset of rtw_pci_dma_reset */
    rx_rp = 0; rx_tag = 0;

    d->rx_rc = 0; return 0;
}

int rtl8723de_rx_filter_enable(void)             /* passive scanning: accept management frames from every network */
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    rtl_w16(REG_RXFLTMAP0, 0xFFFF);
    rtl_w16(REG_RXFLTMAP1, 0);
    rtl_w16(REG_RXFLTMAP2, 0);
    uint32_t rcr = WLAN_RCR_CFG | BIT_AAP | BIT_AMF | BIT_AB | BIT_AM | BIT_APM | BIT_APP_PHYSTS;
    rcr &= ~(BIT_CBSSID_DATA | BIT_CBSSID_BCN);                 /* CBSSID_DATA | CBSSID_BCN: accept beacons from every access point (we are not associated) */
    rtl_w32(REG_RCR, rcr);
    d->rcr_rb   = rtl_r32(REG_RCR);
    d->rxflt_rb = rtl_r16(REG_RXFLTMAP0);
    return 0;
}

static uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void rx_process(const uint8_t *b)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint32_t w0 = ld32(b), w2 = ld32(b + 8);
    uint32_t len = w0 & 0x3FFF, drv = ((w0 >> 16) & 0xF) * 8, shift = (w0 >> 24) & 3;
    int crc = (w0 >> 14) & 1, physt = (w0 >> 26) & 1, c2h = (w2 >> 28) & 1;

    d->rx_frames++;
    if (!d->rx_first_n) { d->rx_first_w0 = w0; memcpy(d->rx_first, b, sizeof d->rx_first); d->rx_first_n = sizeof d->rx_first; }
    if (c2h) { d->rx_c2h++; return; }                                    /* a message from the firmware */
    if (crc) { d->rx_crc++; return; }
    uint32_t off = 24 + drv + shift;
    if (!len || off + len > RX_BUF) { d->rx_bad_len++; return; }

    int8_t rssi = -100;
    if (physt) {
        const uint8_t *ps = b + 24 + shift;                              /* declare ps first */
        if (!d->rx_phy_n) { memcpy(d->rx_phy, ps, 8); d->rx_phy_n = 1; }
        uint8_t page = ps[0] & 0xF, pwdb = ps[1];
        rssi = (int8_t)(page == 0 ? (int)pwdb - 97 : (int)pwdb - 110);
    }
    uint32_t flen = len;
#ifdef BIT_APP_FCS
    if (rtl_r32(REG_RCR) & BIT_APP_FCS) flen = len > 4 ? len - 4 : 0;    /* the chip appends the 4-byte FCS */
#endif

    const uint8_t *f = b + off;
    d->rx_type_cnt[(f[0] >> 2) & 3]++;
    if (((f[0] >> 2) & 3) == 0) d->rx_sub_cnt[f[0] >> 4]++;

    if (((f[0] >> 2) & 3) == 0 && (f[0] >> 4) == 5 && flen >= 24 && memcmp(f + 4, d->mac, 6) == 0)
    {
        d->rx_to_us++;
    }                                                    /* a probe response sent to our own address */
    if (!d->rx_pl_n) { memcpy(d->rx_pl, f, 32); d->rx_pl_len = (uint16_t)len; d->rx_pl_n = 1; }
    d->rx_last_rssi = rssi;
    d->ch_frames[cur_channel & 15]++;
    d->rssi_sum += rssi; d->rssi_n++;
    if (rssi > d->rssi_max) d->rssi_max = rssi;
    d->rx_last_rate = (uint8_t)(ld32(b + 12) & 0x7F);
    
    d->rx_mgmt++;
    wifi_network_t n;

    // uint8_t fc0 = b[off];
    // if (fc0 == 0xB0 || fc0 == 0x10 || fc0 == 0xC0 || fc0 == 0xA0) {   /* auth, assoc resp, deauth, disassoc */
    //     wifi_assoc_rx(b + off, flen);
    //     return;
    // }

    // if ((fc0 & 0x0C) == 0x08) {                      /* data frames, including QoS data */
    //     wifi_hs_rx_data(b + off, flen);
    //     return;
    // }

    {
        uint8_t t0 = b[off];
        if ((t0 & 0x0C) == 0x08)
        {
            wifi_hs_rx_data(b + off, flen);
            wifi_net_rx(b + off, flen);
        }
        else if (t0 == 0xB0 || t0 == 0x10 || t0 == 0xC0 || t0 == 0xA0)
            wifi_assoc_rx(b + off, flen);
        else if (t0 == 0x80)
            wifi_net_beacon(b + off, flen);
    }

    if (wifi_parse_mgmt_frame(b + off, flen, rssi, cur_channel, &n)) {
        int dch = (int)n.channel - (int)cur_channel;
        if (dch < 0) dch = -dch;
        if (dch > 3) { d->rx_offchan++; return; }     /* leaked in from a far channel: its level here says nothing about the AP */
        d->rx_beacon++;
        if (wifi_publish_network(&n) == 0) d->rx_nets++;
    }
}

static volatile int rx_mode;       /* 0 off, 1 read the hardware index only, 2 consume and re-arm buffers, 3 also parse frames */
void rtl8723de_rx_enable_poll(int mode)
{
    rx_mode = mode;
    rtl8723de_diag_ptr()->rx_ready = (mode >= 3);        /* the page then says "passive" instead of "not available" */
}

int rtl8723de_rx_mode(void) { return rx_mode; }

void rtl8723de_rx_peek(int level)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    d->peek_level = (uint8_t)level;
    if (!rx_bd || level < 2) return;
    uint32_t raw = rtl_r32(PCI_RXBD_IDX);                   /* level 2: one register read */
    d->rx_raw_idx = raw; d->rx_hw_idx = (raw >> 16) & 0xFFF;
    if (level < 3) return;
    d->rx_bd0_pkt = rx_bd[0].total_pkt_size;                /* level 3: read the descriptor ring in RAM */
    d->rx_bd0_dma = rx_bd[0].dma;
    if (level < 4) return;
    memcpy(d->rx_buf0, rx_buf[0], sizeof d->rx_buf0);       /* level 4: read a receive buffer in RAM */
}

void rtl8723de_rx_poll(void)       /* syscall context only: never from an interrupt */
{
    static volatile int busy;
    if (!rx_mode || busy || !rx_bd) return;
    busy = 1;

    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint32_t raw = rtl_r32(PCI_RXBD_IDX);
    uint32_t hw = (raw >> 16) & 0xFFF;
    d->rx_raw_idx = raw; d->rx_hw_idx = hw; d->rx_polls++;
    d->rcr_live = rtl_r32(REG_RCR);

    if (rx_mode >= 2) {
        if (hw >= RX_LEN) d->rx_hw_oob++;                                   /* an index outside the ring: skip */
        else for (int n = 0; rx_rp != hw && n < 16; n++) {                   /* at most 16 per call */
            if (rx_bd[rx_rp].total_pkt_size != rx_tag) d->rx_tag_bad++;
            rx_tag = (rx_tag + 1) & 0x1FFF;
            if (rx_mode >= 3) rx_process(rx_buf[rx_rp]); else d->rx_frames++;
            uint32_t done = rx_rp;
            rx_rp = (rx_rp + 1) % RX_LEN;
            rx_bd[done].buf_size = RX_BUF;                     /* re-arm the descriptor, as Linux does */
            rx_bd[done].dma      = (uint32_t)rx_buf_pa[done];
            __sync_synchronize();
            rtl_w16(PCI_RXBD_IDX, (uint16_t)rx_rp);            /* hand the buffer back to the chip */
        }
    }
    d->rx_rp = rx_rp;
    busy = 0;
}
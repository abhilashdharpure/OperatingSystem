#include "wifi_assoc.h"
#include "wifi_driver.h"
#include "rtl8723de.h"
#include <string.h>

extern void msleep(uint32_t ms);
uint32_t rtl_r32(uint32_t);
void     rtl_w32(uint32_t, uint32_t);
void     rtl8723de_rx_poll(void);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

static int  hw_tx(const uint8_t *f, int n) { return rtl8723de_tx_mgmt(f, (size_t)n, 0 /* 1 Mbps */); }
static void hw_rx_wait_ms(int ms)          { for (int i = 0; i < ms / 2; i++) { rtl8723de_rx_poll(); msleep(2); } }
static void hw_mac(uint8_t m[6])           { memcpy(m, rtl8723de_diag_ptr()->mac, 6); }
/* ------------------------------------------------------------------------ */

static const uint8_t RSN_IE[26] = {
    0x30, 0x14, 0x01, 0x00,
    0x00, 0x0f, 0xac, 0x02,             /* group: TKIP (what the router advertises) */
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* pairwise: CCMP */
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, /* AKM: PSK */
    0x00, 0x00,                         /* RSN capabilities */
    0x00, 0x0f, 0xac, 0x02,             /* group: TKIP (the router is in mixed mode) */
};
const uint8_t *wifi_assoc_rsn_ie(int *len) { *len = sizeof RSN_IE; return RSN_IE; }

static volatile int s_wait, s_done, s_status, s_aid;
static uint8_t s_bssid[6], s_mac[6];

static int hdr(uint8_t *f, uint8_t fc0) {
    memset(f, 0, 24);
    f[0] = fc0;
    memcpy(f + 4,  s_bssid, 6);   /* addr1 = AP */
    memcpy(f + 10, s_mac,   6);   /* addr2 = us */
    memcpy(f + 16, s_bssid, 6);   /* addr3 = AP */
    return 24;                    /* sequence number comes from EN_HWSEQ */
}

static int build_auth(uint8_t *f) {
    int n = hdr(f, 0xB0);
    f[n++] = 0; f[n++] = 0;       /* open system */
    f[n++] = 1; f[n++] = 0;       /* sequence 1 */
    f[n++] = 0; f[n++] = 0;       /* status */
    return n;
}

static int build_assoc(uint8_t *f, const uint8_t *ssid, int sl) {
    static const uint8_t rates[8]  = {0x82,0x84,0x8b,0x96,0x0c,0x12,0x18,0x24};
    static const uint8_t xrates[4] = {0x30,0x48,0x60,0x6c};
    int n = hdr(f, 0x00);
    f[n++] = 0x31; f[n++] = 0x04;           /* capabilities: ESS, privacy, short preamble, short slot */
    f[n++] = 0x0a; f[n++] = 0x00;           /* listen interval */
    f[n++] = 0; f[n++] = (uint8_t)sl; memcpy(f + n, ssid, sl); n += sl;
    f[n++] = 1; f[n++] = 8; memcpy(f + n, rates, 8);  n += 8;
    f[n++] = 50; f[n++] = 4; memcpy(f + n, xrates, 4); n += 4;
    memcpy(f + n, RSN_IE, sizeof RSN_IE); n += sizeof RSN_IE;
    return n;
}

static int s_late_assoc, s_late_deauth, s_late_reason;
void wifi_assoc_stats(int *a, int *d, int *r) { *a = s_late_assoc; *d = s_late_deauth; *r = s_late_reason; }

int wifi_assoc_link_lost(void) { return s_late_deauth > 0; }

void wifi_assoc_release(void)
{
    rtl_w32(0x618, 0); rtl_w32(0x61C, 0);
    rtl_w32(0x100, rtl_r32(0x100) & ~0x30000u);                 /* network type back to "no link" */
}

void wifi_assoc_leave(void)
{
    uint8_t f[26];
    hdr(f, 0xC0);                                               /* deauthentication */
    f[24] = 3; f[25] = 0;                                       /* reason 3: station is leaving */
    hw_tx(f, 26);
    hw_rx_wait_ms(10);
    wifi_assoc_release();
}
void wifi_assoc_rx(const uint8_t *f, int len)
{
    if (len < 26) return;
    if ((memcmp(f + 4, s_mac, 6) && !(f[4] & 1)) || memcmp(f + 10, s_bssid, 6)) return;
    uint8_t t = f[0];
    if (!s_wait) {                                           /* after the exchange: retransmissions or kicks */
        if (t == 0x10) s_late_assoc++;
        else if (t == 0xC0 || t == 0xA0) { s_late_deauth++; s_late_reason = f[24] | f[25] << 8; }
        return;
    }
    if (len < 30 && t != 0xC0 && t != 0xA0)
    {
        return;
    }
    if (t == 0xB0 && s_wait == 1) {                          /* authentication */
        if ((f[24] | f[25] << 8) == 0 && (f[26] | f[27] << 8) == 2) { s_status = f[28] | f[29] << 8; s_done = 1; }
    } else if (t == 0x10 && s_wait == 2) {                   /* association response */
        s_status = f[26] | f[27] << 8; s_aid = (f[28] | f[29] << 8) & 0x3FFF; s_done = 1;
    } else if (t == 0xC0 || t == 0xA0) {                     /* deauth / disassoc */
        s_status = f[24] | f[25] << 8; s_done = -1;
    }
}

static int exchange(int kind, const uint8_t *frame, int n, int tries, int *used) {
    s_wait = kind;
    for (int t = 0; t < tries; t++) {
        s_done = 0;
        if (hw_tx(frame, n) < 0) { s_wait = 0; return -9; }
        (*used)++;
        for (int i = 0; i < 10 && !s_done; i++) hw_rx_wait_ms(10);
        if (s_done) break;
    }
    s_wait = 0;
    return s_done;
}
void wifi_assoc_arm_link(void)
{
    s_late_assoc = s_late_deauth = s_late_reason = 0;   /* only deauths from now on count as link loss */
}
int wifi_assoc_run(const uint8_t bssid[6], const uint8_t *ssid, int sl, wifi_assoc_result_t *r)
{
    s_late_assoc = s_late_deauth = s_late_reason = 0;
    uint8_t f[160];
    memset(r, 0, sizeof *r);
    memcpy(s_bssid, bssid, 6); hw_mac(s_mac);
    s_status = s_aid = 0;

    int d = exchange(1, f, build_auth(f), 4, &r->tries);
    if (d == -9) { r->code = -1; return -1; }
    if (d == 0)  { r->code = -2; return -2; }
    r->status = s_status;
    if (d < 0)   { r->code = -6; return -6; }
    if (s_status != 0) { r->code = -3; return -3; }

    d = exchange(2, f, build_assoc(f, ssid, sl), 4, &r->tries);
    if (d == 0)  { r->code = -4; return -4; }
    r->status = s_status;
    if (d < 0)   { r->code = -6; return -6; }
    if (s_status != 0) { r->code = -5; return -5; }
    r->aid = s_aid;

    /* program the chip: BSSID, then network type "infrastructure, linked" (REG_CR bits 17:16 = 2) */
    rtl_w32(0x618, bssid[0] | bssid[1] << 8 | bssid[2] << 16 | (uint32_t)bssid[3] << 24);
    rtl_w32(0x61C, bssid[4] | bssid[5] << 8);
    rtl_w32(0x100, (rtl_r32(0x100) & ~0x30000u) | (2u << 16));
    r->code = 0;
    return 0;
}
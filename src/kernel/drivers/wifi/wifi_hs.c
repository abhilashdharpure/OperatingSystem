#include "wifi_hs.h"
#include "wifi_assoc.h"
#include "wifi_driver.h"
#include "rtl8723de.h"
#include <string.h>
#include "debug.h"
#include "wifi_crypto.h"
#include "wifi_aes.h"

extern void     msleep(uint32_t ms);
extern uint64_t pit_get_ticks(void);
void rtl8723de_rx_poll(void);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

static void hmac(const uint8_t *k, int kl, const uint8_t *m, int ml, uint8_t o[20])
{
    wifi_hmac_sha1(k, (size_t)kl, m, (size_t)ml, NULL, 0, o);     /* one message part, no second part */
}
static uint8_t s_bssid[6], s_mac[6];
static volatile int s_armed, s_pending, s_plen;
static uint8_t s_buf[256];
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
static int s_dbg_data, s_dbg_us, s_dbg_ap;

void wifi_hs_arm(const uint8_t b[6]) {
    memcpy(s_bssid, b, 6);
    memcpy(s_mac, rtl8723de_diag_ptr()->mac, 6);
    s_pending = 0; s_dbg_data = s_dbg_us = s_dbg_ap = 0;

    uint32_t rcr = rtl_r32(0x608);
    log_info("WIFI", "before: rcr=%x flt0=%x flt1=%x flt2=%x", rcr, rtl_r16(0x6A0), rtl_r16(0x6A2), rtl_r16(0x6A4));
    rtl_w16(0x6A4, 0xFFFF);                    /* accept every data frame subtype */
    rtl_w32(0x608, rcr | (1u << 11));          /* RCR_ADF: accept data frames */
    log_info("WIFI", "after:  rcr=%x flt2=%x", rtl_r32(0x608), rtl_r16(0x6A4));
    s_armed = 1;
}

void wifi_hs_rx_data(const uint8_t *f, int len)
{
    static const uint8_t llc[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };

    if (!s_armed || len < 24) return;
    s_dbg_data++;
    if (memcmp(f + 4, s_mac, 6) == 0) s_dbg_us++;
    if (memcmp(f + 10, s_bssid, 6) == 0) s_dbg_ap++;
    if (s_pending || len < 24 + 8 + 99) return;

    // if ((f[1] & 3) != 2) return;                               /* from the access point only */
    // if (memcmp(f + 4, s_mac, 6) || memcmp(f + 10, s_bssid, 6)) return;
    int hl = 24 + ((f[0] & 0x80) ? 2 : 0);                     /* QoS data has two more bytes */
    if (len < hl + 8 + 99 || memcmp(f + hl, llc, 8)) return;   /* EAPOL only */
    int el = len - hl - 8;
    if (el > (int)sizeof s_buf) el = sizeof s_buf;
    memcpy(s_buf, f + hl + 8, el);
    s_plen = el; s_pending = 1;
}

static int tx_eapol(const uint8_t *e, int el) {
    static const uint8_t llc[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };
    uint8_t f[24 + 8 + 140];
    memset(f, 0, 24);
    f[0] = 0x08; f[1] = 0x01;                                   /* data frame, to the access point */
    memcpy(f + 4, s_bssid, 6); memcpy(f + 10, s_mac, 6); memcpy(f + 16, s_bssid, 6);
    memcpy(f + 24, llc, 8); memcpy(f + 32, e, el);
    return rtl8723de_tx_mgmt(f, (size_t)(32 + el), 0);
}

static void make_ptk(const uint8_t pmk[32], const uint8_t *an, const uint8_t *sn, uint8_t ptk[48]) {
    uint8_t buf[22 + 1 + 76 + 1], t[20];
    const uint8_t *lo = memcmp(s_bssid, s_mac, 6) < 0 ? s_bssid : s_mac;
    const uint8_t *hi = lo == s_bssid ? s_mac : s_bssid;
    memcpy(buf, "Pairwise key expansion", 22); buf[22] = 0;
    memcpy(buf + 23, lo, 6); memcpy(buf + 29, hi, 6);
    int c = memcmp(an, sn, 32) < 0;
    memcpy(buf + 35, c ? an : sn, 32); memcpy(buf + 67, c ? sn : an, 32);
    for (int i = 0; i < 3; i++) {
        buf[99] = (uint8_t)i;
        hmac(pmk, 32, buf, 100, t);
        memcpy(ptk + i * 20, t, i < 2 ? 20 : 8);               /* KCK 16 | KEK 16 | TK 16 */
    }
}

static void make_snonce(uint8_t out[32]) {
    uint32_t lo, hi; uint64_t tk = pit_get_ticks();
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint8_t seed[28], t[20];                                    /* test-grade randomness; replace with a real RNG later */
    memcpy(seed, s_mac, 6); memcpy(seed + 6, s_bssid, 6);
    memcpy(seed + 12, &lo, 4); memcpy(seed + 16, &hi, 4); memcpy(seed + 20, &tk, 8);
    hmac(seed, 28, (const uint8_t *)"SNonce0", 7, t); memcpy(out, t, 20);
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    seed[12] ^= (uint8_t)lo;
    hmac(seed, 28, (const uint8_t *)"SNonce1", 7, t); memcpy(out + 20, t, 12);
}

static int send_msg2(const uint8_t *m1, const uint8_t *kck, const uint8_t *sn) {
    int rl; const uint8_t *rsn = wifi_assoc_rsn_ie(&rl);
    uint8_t e[99 + 22], mic[20];
    memset(e, 0, sizeof e);
    e[0] = m1[0]; e[1] = 3; e[3] = 95 + rl; e[4] = 2;
    e[5] = 0x01; e[6] = 0x0A;                                   /* key info 0x010A: version 2, pairwise, MIC */
    e[7] = m1[7]; e[8] = m1[8];                                 /* key length as in message 1 */
    memcpy(e + 9, m1 + 9, 8);                                   /* replay counter */
    memcpy(e + 17, sn, 32);
    e[98] = (uint8_t)rl; memcpy(e + 99, rsn, rl);
    hmac(kck, 16, e, 99 + rl, mic); memcpy(e + 81, mic, 16);
    return tx_eapol(e, 99 + rl);
}

static int send_msg4(const uint8_t *m3, const uint8_t *kck) {
    uint8_t e[99], mic[20];
    memset(e, 0, sizeof e);
    e[0] = m3[0]; e[1] = 3; e[3] = 95; e[4] = 2;
    e[5] = 0x03; e[6] = 0x0A;                                   /* key info 0x030A: version 2, pairwise, MIC, secure */
    e[7] = m3[7]; e[8] = m3[8];
    memcpy(e + 9, m3 + 9, 8);
    hmac(kck, 16, e, 99, mic); memcpy(e + 81, mic, 16);
    return tx_eapol(e, 99);
}

int wifi_hs_run(const uint8_t pmk[32], wifi_hs_result_t *r) {
    uint8_t ptk[48], an[32], sn[32], rc1[8], tmp[256], mic[20];
    int have1 = 0;
    memset(r, 0, sizeof *r);
    make_snonce(sn);

    for (int it = 0; it < 3000; it++) {                         /* about 6 s or more */
        rtl8723de_rx_poll(); msleep(2);
        if (!s_pending) continue;

        const uint8_t *b = s_buf;
        int n = 4 + (b[2] << 8 | b[3]);
        int ki = b[5] << 8 | b[6];
        if (b[1] != 3 || b[4] != 2 || n < 99 || n > s_plen) { s_pending = 0; continue; }

        if ((ki & 0x188) == 0x88) {                             /* message 1: ack, pairwise, no MIC */
            r->msg1_seen++;
            memcpy(an, b + 17, 32); memcpy(rc1, b + 9, 8); have1 = 1;
            make_ptk(pmk, an, sn, ptk);
            if (send_msg2(b, ptk, sn) < 0) { r->code = -4; break; }
            r->msg2_sent++;
        } else if (have1 && (ki & 0x1C8) == 0x1C8) {            /* message 3: ack, MIC, pairwise */
            r->msg3_seen++;
            memcpy(tmp, b, n); memset(tmp + 81, 0, 16);
            hmac(ptk, 16, tmp, n, mic);
            if (memcmp(mic, b + 81, 16))       { r->code = -3; break; }
            if (memcmp(b + 17, an, 32) || memcmp(b + 9, rc1, 8) <= 0) { r->code = -5; break; }


            memcpy(r->kck, ptk, 16); memcpy(r->kek, ptk + 16, 16);
            r->has_gtk = 0;
            if (ki & 0x1000) {                                          /* encrypted key data: RSN IE plus GTK, AES-wrapped with the KEK */
                int dl = b[97] << 8 | b[98];
                uint8_t kd[160];
                r->has_gtk = 0; r->gtk_len = 0;
                if (dl >= 24 && (dl & 7) == 0 && dl - 8 <= (int)sizeof kd && 99 + dl <= n &&
                    wifi_aes_unwrap(ptk + 16, b + 99, dl, kd) == 0)
                {
                    r->gtk_len = wifi_hs_find_gtk(kd, dl - 8, r->gtk, &r->gtk_idx);
                }
                r->has_gtk = r->gtk_len > 0;
            }

            if (send_msg4(b, ptk) < 0)         { r->code = -4; break; }
            memcpy(r->tk, ptk + 32, 16);
            r->code = 0;
            s_pending = 0; s_armed = 0;
            return 0;
        }
        s_pending = 0;
    }
    s_pending = 0; s_armed = 0;
    if (r->code == 0) r->code = r->msg1_seen ? -2 : -1;
    return r->code;
}

void wifi_hs_stats(int *data, int *to_us, int *from_ap)
{
    *data = s_dbg_data;
    *to_us = s_dbg_us;
    *from_ap = s_dbg_ap;
}

int wifi_hs_find_gtk(const uint8_t *kd, int kl, uint8_t gtk[32], int *idx)
{
    for (int p = 0; p + 2 <= kl; ) {
        int t = kd[p], l = kd[p + 1];
        if (t == 0) break;
        if (p + 2 + l > kl) break;
        if (t == 0xDD && (l == 22 || l == 38) && !memcmp(kd + p + 2, "\x00\x0f\xac\x01", 4)) {
            *idx = kd[p + 6] & 3;
            memcpy(gtk, kd + p + 8, (size_t)(l - 6));
            return l - 6;                                         /* 16 = CCMP, 32 = TKIP */
        }
        p += 2 + l;
    }
    return 0;
}
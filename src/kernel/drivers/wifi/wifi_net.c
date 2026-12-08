#include "wifi_net.h"
#include "wifi_aes.h"
#include "wifi_driver.h"
#include "rtl8723de.h"
#include "debug.h"
#include <string.h>
#include "wifi_assoc.h"

extern void msleep(uint32_t ms);
extern uint64_t pit_get_ticks(void);
extern void wifi_lwip_poll(void); 

void rtl8723de_rx_poll(void);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

#define MAX_PAYLOAD 400                     /* the management queue slot is 512 bytes including the 40-byte descriptor */

static int s_up, s_trim, s_tx, s_ok, s_bad, s_group, s_logged;
static uint8_t s_bssid[6], s_mac[6];
static aes128_ctx s_key;
static uint64_t s_pn;
static wifi_eth_rx_fn s_rx;
static uint8_t s_plain[1600];
static uint8_t s_txplain[8 + MAX_PAYLOAD];
static uint8_t s_txframe[24 + 8 + 8 + MAX_PAYLOAD + 8];
static uint64_t s_last_beacon, s_last_service;

void wifi_net_beacon(const uint8_t *f, int len)
{
    if (s_up && len >= 24 && !memcmp(f + 16, s_bssid, 6)) s_last_beacon = pit_get_ticks();
}

int wifi_net_service(void)
{
    if (!s_up) return 0;
    uint64_t now = pit_get_ticks();
    if (now - s_last_service > 2000) s_last_beacon = now;       /* nobody was polling: restart the watchdog */
    s_last_service = now;
    for (int i = 0; i < 4; i++)
    {
        rtl8723de_rx_poll();            /* each call takes up to 16 frames */
    }
    
    wifi_lwip_poll();
    now = pit_get_ticks();
    if (wifi_assoc_link_lost() || now - s_last_beacon > 8000) return 0;
    return 1;
}

void wifi_net_up(const uint8_t bssid[6], const uint8_t tk[16])
{
    memcpy(s_bssid, bssid, 6);
    memcpy(s_mac, rtl8723de_diag_ptr()->mac, 6);
    aes128_set_key(&s_key, tk);
    s_pn = 1; s_trim = 0; s_tx = s_ok = s_bad = s_group = s_logged = 0;
    s_last_beacon = s_last_service = pit_get_ticks();
    s_up = 1;
}

void wifi_net_down(void)                         { s_up = 0; s_rx = 0; memset(&s_key, 0, sizeof s_key); }
void wifi_net_set_rx(wifi_eth_rx_fn fn)          { s_rx = fn; }
const uint8_t *wifi_net_mac(void)                { return s_mac; }
void wifi_net_stats(int *t, int *o, int *b, int *g) { *t = s_tx; *o = s_ok; *b = s_bad; *g = s_group; }

void wifi_net_poll(int ms)
{
    for (int i = 0; i < ms / 2; i++) { rtl8723de_rx_poll(); msleep(2); }
}

int wifi_net_send(const uint8_t dst[6], uint16_t et, const uint8_t *pl, int len)
{
    static const uint8_t snap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };
    if (!s_up || len < 0 || len > MAX_PAYLOAD) return -1;

    uint8_t *f = s_txframe;
    memcpy(s_txplain, snap, 6);
    s_txplain[6] = (uint8_t)(et >> 8); s_txplain[7] = (uint8_t)et;
    memcpy(s_txplain + 8, pl, len);

    memset(f, 0, 24);
    f[0] = 0x08; f[1] = 0x41;                                     /* data, to the access point, protected */
    memcpy(f + 4, s_bssid, 6); memcpy(f + 10, s_mac, 6); memcpy(f + 16, dst, 6);

    uint64_t pn = s_pn++;
    uint8_t *c = f + 24;                                          /* CCMP header */
    c[0] = (uint8_t)pn; c[1] = (uint8_t)(pn >> 8); c[2] = 0; c[3] = 0x20;
    c[4] = (uint8_t)(pn >> 16); c[5] = (uint8_t)(pn >> 24); c[6] = (uint8_t)(pn >> 32); c[7] = (uint8_t)(pn >> 40);

    uint8_t nonce[13], aad[22];
    nonce[0] = 0; memcpy(nonce + 1, s_mac, 6);
    for (int i = 0; i < 6; i++) nonce[7 + i] = (uint8_t)(pn >> (8 * (5 - i)));
    aad[0] = f[0] & 0x8F; aad[1] = f[1];
    memcpy(aad + 2, f + 4, 18); aad[20] = 0; aad[21] = 0;         /* A1 A2 A3, sequence masked */
    ccm8_encrypt(&s_key, nonce, aad, 22, s_txplain, 8 + len, c + 8);

    int rc = rtl8723de_tx_mgmt(f, (size_t)(24 + 8 + 8 + len + 8), 0);
    if (rc == 0) s_tx++;
    return rc;
}

static int decrypt_try(const uint8_t *f, int len, int qos, int hl)
{
    int plen = len - hl - 8 - 8;
    if (plen < 8 || plen > (int)sizeof s_plain) return -1;
    const uint8_t *c = f + hl;
    uint8_t nonce[13], aad[26]; int al = 0;
    nonce[0] = qos ? (f[24] & 0x0F) : 0;
    memcpy(nonce + 1, f + 10, 6);                                 /* transmitter = the access point */
    nonce[7] = c[7]; nonce[8] = c[6]; nonce[9] = c[5]; nonce[10] = c[4]; nonce[11] = c[1]; nonce[12] = c[0];
    aad[al++] = f[0] & 0x8F;
    aad[al++] = (uint8_t)((f[1] & ~(0x08 | 0x10 | 0x20)) | 0x40);
    memcpy(aad + al, f + 4, 18); al += 18;
    aad[al++] = f[22] & 0x0F; aad[al++] = 0;
    if (qos) { aad[al++] = f[24] & 0x0F; aad[al++] = 0; }
    return ccm8_decrypt(&s_key, nonce, aad, al, c + 8, plen, s_plain);
}

void wifi_net_rx(const uint8_t *f, int len)
{
    if (!s_up || len < 24 + 8 + 8 + 8) return;
    if ((f[1] & 3) != 2 || !(f[1] & 0x40)) return;                /* from the access point, protected */
    if (memcmp(f + 10, s_bssid, 6)) return;
    if (memcmp(f + 4, s_mac, 6)) { s_group++; return; }           /* group frames use the group key: not handled yet */

    int qos = (f[0] & 0x80) != 0, hl = 24 + (qos ? 2 : 0);
    if (!(f[hl + 3] & 0x20)) return;                              /* no extended IV: not CCMP */

    int rc = decrypt_try(f, len - s_trim, qos, hl), used = s_trim;
    if (rc != 0) { used = s_trim ? 0 : 4; rc = decrypt_try(f, len - used, qos, hl); }   /* the chip may append the 4-byte FCS */
    if (rc != 0) {
        s_bad++;
        if (!s_logged) { s_logged = 1; log_info("WIFI", "net: first MIC failure len=%d fc=%x%x qos=%d", len, f[0], f[1], qos); }
        return;
    }
    s_trim = used; s_ok++;

    int plen = len - used - hl - 16;
    static const uint8_t snap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };
    if (plen < 8 || memcmp(s_plain, snap, 6)) return;
    uint16_t et = (uint16_t)(s_plain[6] << 8 | s_plain[7]);
    if (s_rx) s_rx(f + 16, et, s_plain + 8, plen - 8);            /* source = address 3 */
}
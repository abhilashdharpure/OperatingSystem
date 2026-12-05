#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "debug.h"
#include "wifi.h"
#include "wifi_driver.h"

static int rsn_security(const uint8_t *p, size_t n)       /* body of the RSN element */
{
    /* version(2) group cipher(4) pairwise count(2) + 4 each, AKM count(2) + 4 each */
    if (n < 8) return WIFI_SECURITY_WPA2;
    size_t o = 6;
    uint16_t pc = (uint16_t)(p[o] | (p[o + 1] << 8)); o += 2;
    if (o + (size_t)pc * 4 + 2 > n) return WIFI_SECURITY_WPA2;
    o += (size_t)pc * 4;
    uint16_t ac = (uint16_t)(p[o] | (p[o + 1] << 8)); o += 2;
    int sae = 0, other = 0;
    for (uint16_t i = 0; i < ac && o + 4 <= n; i++, o += 4) {
        if (p[o] == 0x00 && p[o + 1] == 0x0F && p[o + 2] == 0xAC && (p[o + 3] == 8 || p[o + 3] == 9)) sae = 1;
        else other = 1;
    }
    return (sae && !other) ? WIFI_SECURITY_WPA3 : WIFI_SECURITY_WPA2;
}

int wifi_parse_mgmt_frame(const uint8_t *f, size_t len, int8_t rssi, uint8_t rx_channel, wifi_network_t *out)
{
    (void)rx_channel;

    if (!f || !out || len < 36) return 0;
    int type = (f[0] >> 2) & 3, subtype = f[0] >> 4;
    if (type != 0 || (subtype != 8 && subtype != 5)) return 0;     /* beacon or probe response only */

    memset(out, 0, sizeof *out);
    memcpy(out->bssid, f + 16, 6);                                  /* address 3 */
    out->signal  = rssi;
    out->channel = 0;
    int security = (f[34] & 0x10) ? WIFI_SECURITY_WEP : WIFI_SECURITY_OPEN;   /* capability: privacy bit */

    int have_rsn = 0, have_wpa = 0;
    int have_ch = 0;
    for (size_t o = 36; o + 2 <= len; ) {
        uint8_t id = f[o], l = f[o + 1];
        if (o + 2 + l > len) break;
        const uint8_t *b = f + o + 2;
        if (id == 0 && l <= WIFI_SSID_MAX_LEN) {                    /* SSID: an all-zero name is a hidden network */
            int blank = 1;
            for (int i = 0; i < l; i++) if (b[i]) blank = 0;
            if (!blank) { memcpy(out->ssid, b, l); out->ssid_len = l; }
        }
        else if (id == 3 && l >= 1 && b[0] >= 1 && b[0] <= 14) {              /* DS parameter set */
            out->channel = b[0]; have_ch = 1;
        } 
        else if (id == 61 && l >= 1 && b[0] >= 1 && b[0] <= 14 && !have_ch) /* HT operation: primary channel */
        {
            out->channel = b[0]; have_ch = 1;
        }
        else if (id == 48)
        {                                       /* RSN: WPA2 / WPA3 */
            security = rsn_security(b, l); have_rsn = 1;
        }
        else if (id == 221 && l >= 4 && b[0] == 0x00 && b[1] == 0x50 && b[2] == 0xF2 && b[3] == 1) {
            have_wpa = 1;                                            /* the older WPA vendor element */
        }
        o += 2 + l;
    }


    if (!have_ch) return 0;

    if (!have_rsn && have_wpa) security = WIFI_SECURITY_WPA;
    out->security = security;
    return 1;
}

/* ---- self-test: builds three beacons and checks the parser ---- */
static size_t build_beacon(uint8_t *f, const char *ssid, uint8_t ch, int akm)   /* akm: 0 open, 2 PSK, 8 SAE */
{
    static const uint8_t bssid[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    memset(f, 0, 36);
    f[0] = 0x80;
    memset(f + 4, 0xFF, 6);
    memcpy(f + 10, bssid, 6); memcpy(f + 16, bssid, 6);
    f[32] = 0x64;                                                    /* beacon interval */
    f[34] = akm ? 0x11 : 0x01;                                       /* ESS, plus privacy when secured */
    size_t o = 36, n = strlen(ssid);
    f[o++] = 0; f[o++] = (uint8_t)n; memcpy(f + o, ssid, n); o += n;
    f[o++] = 3; f[o++] = 1; f[o++] = ch;
    if (akm) {
        uint8_t rsn[20] = { 1,0, 0x00,0x0F,0xAC,4, 1,0, 0x00,0x0F,0xAC,4, 1,0, 0x00,0x0F,0xAC,(uint8_t)akm, 0,0 };
        f[o++] = 48; f[o++] = sizeof rsn; memcpy(f + o, rsn, sizeof rsn); o += sizeof rsn;
    }
    return o;
}

void wifi_beacon_selftest(void)
{
    static const struct { const char *ssid; uint8_t ch; int akm; int want; } t[3] = {
        { "OpenNet", 6, 0, WIFI_SECURITY_OPEN }, { "HomeWPA2", 11, 2, WIFI_SECURITY_WPA2 }, { "NewWPA3", 1, 8, WIFI_SECURITY_WPA3 },
    };
    int ok = 1;
    for (int i = 0; i < 3; i++) {
        uint8_t f[128]; wifi_network_t n;
        size_t len = build_beacon(f, t[i].ssid, t[i].ch, t[i].akm);
        int r = wifi_parse_mgmt_frame(f, len, -55, 0, &n);
        if (!r || strcmp(n.ssid, t[i].ssid) || n.channel != t[i].ch || n.security != t[i].want) ok = 0;
        log_info("WIFI", "selftest %d: parsed=%d ssid=%s ch=%d security=%d", i, r, n.ssid, n.channel, (int)n.security);
    }
    log_info("WIFI", "beacon parser selftest: %s", ok ? "PASS" : "FAIL");
}
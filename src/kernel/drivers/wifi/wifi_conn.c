#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "debug.h"
#include "wifi.h"
#include "wifi_driver.h"
#include "wifi_conn.h"
#include "wifi_crypto.h"
#include "rtl8723de.h"

extern uint64_t pit_get_ticks(void);
extern int rtl8723de_probe_ap(const uint8_t *ssid, size_t sl, uint8_t ch);

enum { ST_IDLE, ST_BUSY, ST_CONNECTED, ST_FAILED };

static struct {
    int     state;
    uint8_t ssid[33], ssid_len;
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t pmk[32];
    char    text[200];
} g;

static void wipe(void *p, size_t n) { volatile uint8_t *v = p; while (n--) *v++ = 0; }

static void set_text(const char *s)
{
    size_t i = 0;
    while (s[i] && i < sizeof g.text - 1) { g.text[i] = s[i]; i++; }
    g.text[i] = 0;
}

static int fail(const char *why)
{
    wipe(g.pmk, sizeof g.pmk);
    g.state = ST_FAILED;
    set_text(why);
    log_info("WIFI", "connect failed: %s", why);
    return -1;
}

int wifi_conn_busy(void) { return g.state == ST_BUSY || g.state == ST_CONNECTED; }

void wifi_conn_disconnect(void)
{
    wipe(&g, sizeof g);
    g.state = ST_IDLE;
}

int wifi_conn_connect(const wifi_conn_req_t *r)
{
    if (g.state == ST_BUSY) return -1;
    wipe(&g, sizeof g);
    memcpy(g.ssid, r->ssid, r->ssid_len > 32 ? 32 : r->ssid_len);
    g.ssid_len = r->ssid_len > 32 ? 32 : r->ssid_len;
    memcpy(g.bssid, r->bssid, 6);
    g.channel = r->channel;
    g.state = ST_BUSY;
    set_text("Connecting");

    if (r->channel < 1 || r->channel > 13)       return fail("Unsupported channel");
    if (r->security == WIFI_SECURITY_WEP)        return fail("WEP is not supported");
    if (r->security == WIFI_SECURITY_WPA)        return fail("WPA (TKIP only) is not supported");
    if (r->security == WIFI_SECURITY_WPA3)       return fail("WPA3 is not supported yet");
    if (r->security == WIFI_SECURITY_OPEN)       return fail("Open networks are not supported yet");

    size_t pl = strlen(r->pass);
    if (pl < 8 || pl > 63)                       return fail("The passphrase must be 8 to 63 characters");

    uint64_t t0 = pit_get_ticks();
    wifi_pbkdf2_sha1_pmk(r->pass, pl, g.ssid, g.ssid_len, g.pmk);              /* passphrase -> PMK */
    log_info("WIFI", "WPA2 key derived in %u ms", (unsigned)(pit_get_ticks() - t0));

    rtl8723de_set_channel(r->channel);

    int ans = rtl8723de_probe_ap(g.ssid, g.ssid_len, r->channel);

    rtl8723de_diag_t dg;
    memset(&dg, 0, sizeof dg);
    rtl8723de_get_diagnostics(&dg);

    const char *verdict =
        ans == -1 ? "Transmit path not ready (boot with wifi_stage=4 or higher)." :
        ans <  0  ? "Could not queue the probe request." :
        ans == 0  ? "Nothing answered." :
                    "The access point answered: transmit works. Authentication is not implemented yet.";
    char m[190];
    ksnprintf(m, sizeof m, "Channel %d. Sent %d, queue host %d / chip %d, full %d, answers %d. %s",
              (int)r->channel, (int)dg.tx_sent, (int)(dg.tx_idx_raw & 0xFFF),
              (int)((dg.tx_idx_raw >> 16) & 0xFFF), (int)dg.tx_full, ans < 0 ? 0 : ans, verdict);
    return fail(m);
}

size_t wifi_conn_text(char *buf, size_t cap)
{
    static const char *const names[] = { "idle", "connecting", "connected", "failed" };
    char ssid[34];
    size_t i;
    for (i = 0; i < g.ssid_len && i < 32; i++) ssid[i] = g.ssid[i] < 0x20 ? '?' : (char)g.ssid[i];
    ssid[i] = 0;
    int n = ksnprintf(buf, cap, "CONN_STATE=%s\nCONN_SSID=%s\nCONN_TEXT=%s\n", names[g.state], ssid, g.text);
    if (n < 0) return 0;
    return (size_t)n >= cap ? cap - 1 : (size_t)n;
}
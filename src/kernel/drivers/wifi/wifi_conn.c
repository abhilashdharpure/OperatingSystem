#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "debug.h"
#include "wifi.h"
#include "wifi_driver.h"
#include "wifi_conn.h"
#include "wifi_crypto.h"
#include "rtl8723de.h"
#include "wifi_assoc.h"
#include "wifi_hs.h"
#include "wifi_net.h"
#include "wifi_ip.h"

extern uint64_t pit_get_ticks(void);
extern int rtl8723de_probe_ap(const uint8_t *ssid, size_t sl, uint8_t ch);
extern int rtl8723de_rx_filter_enable(void);
extern void netdev_set(const char *name, const uint8_t *mac, const uint8_t *ip, const uint8_t *gw, const uint8_t *dns);
extern void netdev_clear(void);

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
    if (g.state == ST_CONNECTED) {
        netdev_clear();
        wifi_assoc_leave();
        wifi_lwip_down();
        wifi_net_down();
        rtl8723de_rx_filter_enable();          /* close the data filter again */
    }
    wipe(&g, sizeof g);
    g.state = ST_IDLE;
}

void wifi_conn_service(void)
{
    if (g.state != ST_CONNECTED) return;
    if (wifi_net_service()) return;
    wifi_net_down();
    netdev_clear();
    wifi_assoc_release();
    rtl8723de_rx_filter_enable();
    fail("Connection lost: the router stopped answering or sent a deauthentication.");
}

static int fail_leave(const char *why)          /* for failures after the radio was armed or associated */
{
    wifi_assoc_leave();                          /* deauth, clear BSSID and link state */
    rtl8723de_rx_filter_enable();                /* close the data filter */
    return fail(why);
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
    if (ans <= 0) return fail("The access point did not answer the probe.");

    wifi_hs_arm(r->bssid);                         /* start catching EAPOL before association completes */
    wifi_assoc_result_t ar;
    wifi_assoc_run(r->bssid, g.ssid, g.ssid_len, &ar);
    char m[190];
    switch (ar.code) {
    case 0: break;
    case -2: ksnprintf(m, sizeof m, "No answer to authentication after %d tries.", ar.tries); return fail(m);
    case -3: ksnprintf(m, sizeof m, "Authentication refused, status %d.", ar.status); return fail(m);
    case -4: return fail_leave("Authenticated, but no answer to association.");
    case -5: ksnprintf(m, sizeof m, "Association refused, status %d.", ar.status); return fail_leave(m);
    case -6: ksnprintf(m, sizeof m, "The access point deauthenticated us, reason %d.", ar.status); return fail_leave(m);
    default: return fail_leave("Could not send the frame.");
    }

    wifi_hs_result_t hr;
    wifi_hs_run(g.pmk, &hr);

    
    switch (hr.code) {
    case 0: {
        wifi_assoc_arm_link();
        wifi_net_up(r->bssid, hr.tk);
        wifi_net_set_group(hr.kck, hr.kek, hr.has_gtk ? hr.gtk : NULL, hr.gtk_idx, hr.gtk_len);
        //wifi_net_set_group(hr.kck, hr.kek, NULL, 0, 0);
        if (!hr.has_gtk) log_info("WIFI", "no group key from the router");
        wifi_ip_result_t ir;
        wifi_ip_run(&ir);
        wifi_lwip_up(ir.ip, ir.gw, ir.gw);
        int tx, ok, bad, grp;
        wifi_net_stats(&tx, &ok, &bad, &grp);
        switch (ir.code) {
        case 0:  ksnprintf(m, sizeof m, "Connected. IP %d.%d.%d.%d, gateway %d.%d.%d.%d, ping %d ms.",
                ir.ip[0], ir.ip[1], ir.ip[2], ir.ip[3], ir.gw[0], ir.gw[1], ir.gw[2], ir.gw[3], ir.ping_ms);
                netdev_set("wlan0", wifi_net_mac(), ir.ip, ir.gw, ir.gw);
         break;
            case -1: ksnprintf(m, sizeof m, "Handshake done, no DHCP offer after %d discovers. Sent %d, rx ok %d, bad MIC %d, group frames ignored %d.",
                            ir.discovers, tx, ok, bad, grp); break;
            case -2: ksnprintf(m, sizeof m, "DHCP offer received but no ack. Rx ok %d, bad MIC %d.", ok, bad); break;
            case -3: ksnprintf(m, sizeof m, "IP %d.%d.%d.%d bound, but the gateway did not answer ARP.",
                            ir.ip[0], ir.ip[1], ir.ip[2], ir.ip[3]); break;
            default: ksnprintf(m, sizeof m, "IP %d.%d.%d.%d bound, gateway found, but ping was not answered.",
                            ir.ip[0], ir.ip[1], ir.ip[2], ir.ip[3]); break;
        }
        set_text(m); g.state = ST_CONNECTED; return 0;
    }
    case -1: {
        int dd, du, da, la, ld, lr;
        wifi_hs_stats(&dd, &du, &da);
        wifi_assoc_stats(&la, &ld, &lr);
        ksnprintf(m, sizeof m, "No handshake msg 1. Data frames seen %d (to us %d, from AP %d). Late assoc replies %d, deauth %d reason %d.",
                  dd, du, da, la, ld, lr);
        return fail_leave(m);
    }
    case -2: ksnprintf(m, sizeof m, "Router sent message 1 (%d times), we replied %d times, no message 3. Wrong password, or our reply did not get through.", hr.msg1_seen, hr.msg2_sent); return fail_leave(m);
    case -3: return fail_leave("Handshake message 3 failed the MIC check.");
    case -5: return fail_leave("Handshake message 3 was invalid.");
    default: return fail_leave("Could not transmit the handshake reply.");
    }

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
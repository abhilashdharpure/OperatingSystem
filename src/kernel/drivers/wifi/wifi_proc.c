// wifi_proc.c

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "debug.h"
#include "hal/vfs.h"
#include "wifi.h"
#include "wifi_driver.h"
#include "rtl8723de.h"

#include "wifi_conn.h"
extern uint64_t pit_get_ticks(void);
static uint64_t g_last_sweep_ms;
static volatile int g_force_scan;

// Maximum networks stored by the Wi-Fi manager.
// #define WIFI_NETWORK_CACHE_SIZE 256
#define WIFI_NETWORK_CACHE_SIZE 64

#define WIFI_PROC_BUFFER_SIZE 8192

static int g_wifi_driver_ready = 0;
extern int rtl8723de_mac_power_off(void);
extern void rtl8723de_rx_poll(void);
extern void msleep(uint32_t ms);
extern int wifi_peek_level(void);
extern int rtl8723de_rx_mode(void);
extern void rtl8723de_rx_peek(int level);
extern void msleep(uint32_t ms);
extern int wifi_peek_level(void);

wifi_network_t g_wifi_networks[WIFI_NETWORK_CACHE_SIZE];

static int g_wifi_network_count = 0;
static int g_radio_on = 1;
extern int rtl8723de_radio_on(void);
extern void wifi_conn_disconnect(void);

void wifi_beacon_selftest(void);
/*
 * Return number of cached networks.
 */
int wifi_get_network_count(void)
{
    return g_wifi_network_count;
}

/*
 * Return cached network.
 */
int wifi_get_network(int index, wifi_network_t *out)
{
    if (!out)
        return -1;

    if (index < 0 || index >= g_wifi_network_count)
        return -1;

    *out = g_wifi_networks[index];

    return 0;
}

/*
 * Wi-Fi driver ready status.
 */
int wifi_is_ready(void)
{
    return g_wifi_driver_ready;
}

/*
 * Update network cache.
 */
static void wifi_update_network_cache(
    wifi_network_t *networks,
    int count)
{
    if (count < 0)
        count = 0;

    if (count > WIFI_NETWORK_CACHE_SIZE)
        count = WIFI_NETWORK_CACHE_SIZE;

    memset(g_wifi_networks, 0, sizeof(g_wifi_networks));

    if (networks && count > 0)
    {
        memcpy(
            g_wifi_networks,
            networks,
            count * sizeof(wifi_network_t)
        );
    }

    g_wifi_network_count = count;
}
int wifi_radio_set(int on)
{
    if (!on) {
        if (!g_radio_on) return 0;
        wifi_conn_disconnect();                       /* deauth, close the data filter, wipe keys */
        rtl8723de_mac_power_off();
        wifi_update_network_cache(NULL, 0);
        g_wifi_driver_ready = 0;
        g_radio_on = 0;
        log_info("WIFI", "radio off");
        return 0;
    }
    if (g_radio_on) return 0;
    if (rtl8723de_radio_on() != 0) { log_error("WIFI", "radio on failed"); return -1; }
    g_radio_on = 1;
    g_wifi_driver_ready = 1;
    g_last_sweep_ms = 0; g_force_scan = 1;            /* scan as soon as the page reads */
    log_info("WIFI", "radio on");
    return 0;
}
/*
 * Refresh Wi-Fi networks.
 *
 * Physical RTL8723DE is preferred.
 * Virtual Wi-Fi is used only when RTL8723DE
 * is not detected.
 */
int wifi_refresh_networks(void)
{
    log_info("WIFI", "wifi_refresh_networks start..");

    rtl8723de_diag_t diag;
    log_info("WIFI", "memset 2 called...");

    memset(&diag, 0, sizeof(diag));

    /*
     * Check whether physical RTL8723DE exists.
     */
    int rtl_present = 0;

    if (rtl8723de_get_diagnostics(&diag) == 0)
    {
        rtl_present = diag.pci_found;
    }

    /*
     * Physical RTL8723DE path.
     */
    if (rtl_present)
    {
        log_info("WIFI", "RTL8723DE detected. Starting hardware scan.");

        wifi_network_t networks[WIFI_NETWORK_CACHE_SIZE];

        log_info("WIFI", "memset 3 called...");

        memset(networks, 0, sizeof(networks));

        if (rtl8723de_scan() != 0)
        {
            log_error("WIFI", "RTL8723DE scan failed.");

            wifi_update_network_cache(NULL, 0);

            g_wifi_driver_ready = 0;

            return -1;
        }

        int count = rtl8723de_get_networks(
            networks,
            WIFI_NETWORK_CACHE_SIZE
        );

        if (count < 0)
        {
            log_error("WIFI", "RTL8723DE network retrieval failed.");

            wifi_update_network_cache(NULL, 0);

            g_wifi_driver_ready = 0;

            return -1;
        }

        if (count > WIFI_NETWORK_CACHE_SIZE)
            count = WIFI_NETWORK_CACHE_SIZE;

        wifi_update_network_cache(networks, count);

        g_wifi_driver_ready = 1;

        log_info("WIFI", "RTL8723DE found %d networks.", count);

        return count;
    }

    /*
     * Virtual Wi-Fi fallback.
     *
     * This is for QEMU testing.
     */
    log_info("WIFI", "Physical RTL8723DE not found. Using virtual Wi-Fi.");

    virtual_wifi_scan();

    wifi_network_t networks[WIFI_NETWORK_CACHE_SIZE];

    log_info("WIFI", "memset 4 called...");

    memset(networks, 0, sizeof(networks));

    int count = virtual_wifi_get_networks(
        networks,
        WIFI_NETWORK_CACHE_SIZE
    );

    if (count < 0)
        count = 0;

    if (count > WIFI_NETWORK_CACHE_SIZE)
        count = WIFI_NETWORK_CACHE_SIZE;

    wifi_update_network_cache(networks, count);

    g_wifi_driver_ready = 1;

    log_info("WIFI", "Virtual Wi-Fi found %d networks.", count);

    for (int i = 0; i < count; i++)
    {
        log_info(
            "WIFI",
            "SSID: %s RSSI: %d Channel: %d Security: %d",
            g_wifi_networks[i].ssid,
            g_wifi_networks[i].signal,
            g_wifi_networks[i].channel,
            g_wifi_networks[i].security
        );
    }

    return count;


    // *****************************************************
    return 0;
    // ************************************************
}

/*
 * Read text from proc buffer.
 */
static int text_read(
    struct file *f,
    void *buf,
    size_t size,
    const char *txt,
    size_t len)
{
    if (f->position >= len)
        return 0;

    size_t n = len - f->position;

    if (n > size)
        n = size;

    memcpy(buf, txt + f->position, n);

    f->position += n;

    return (int)n;
}

static void fmt_hex(char *dst, uint64_t v, int digits)       /* digits 1..16, writes a NUL after them */
{
    static const char h[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) { dst[i] = h[v & 15]; v >>= 4; }
    dst[digits] = 0;
}

static void fmt_mac(char *dst, const uint8_t *b)              /* "AA:BB:CC:DD:EE:FF", 18 bytes */
{
    for (int i = 0; i < 6; i++) { fmt_hex(dst + i * 3, b[i], 2); dst[i * 3 + 2] = (i < 5) ? ':' : 0; }
}

static void wifi_append_network(char *buffer, size_t buffer_size, size_t *pos, const wifi_network_t *net)
{
    if (*pos >= buffer_size) return;
    char mac[18]; fmt_mac(mac, net->bssid);
    int w = ksnprintf(buffer + *pos, buffer_size - *pos, "NETWORK=%s,%s,%d,%d,%d\n",
                      net->ssid, mac, (int)net->signal, (int)net->channel, (int)net->security);
    if (w > 0) { *pos += (size_t)w; if (*pos >= buffer_size) *pos = buffer_size - 1; }
}

extern void rtl8723de_scan_sweep(void);

static inline uint64_t irq_save(void)
{
    uint64_t f;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(f) :: "memory");
    return f;
}
static inline void irq_restore(uint64_t f)
{
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}

extern void rtl8723de_scan_sweep(void);

static size_t wifi_build_text(char *t, size_t cap)
{
    size_t pos = 0;

    wifi_conn_service();
    memset(t, 0, cap);

    pos += ksnprintf(t + pos, cap - pos, "RADIO=%d\n", g_radio_on);
    if (!g_radio_on) {
        pos += ksnprintf(t + pos, cap - pos, "STATUS=OFF\nCOUNT=0\n");
        return pos;
    }

    if (!wifi_conn_busy())                                       /* refresh only when the radio is free */
    {
        static wifi_network_t tmp[WIFI_NETWORK_CACHE_SIZE];      /* static: too big for the kernel stack */

        int lv = wifi_peek_level();
        if (lv >= 1) msleep(100);
        rtl8723de_rx_peek(lv);

        uint64_t now = pit_get_ticks();
        if (rtl8723de_rx_mode() >= 3 && (g_force_scan || !g_last_sweep_ms || now - g_last_sweep_ms > 4000))
        {
            g_force_scan = 0;
            rtl8723de_scan_sweep();
            g_last_sweep_ms = pit_get_ticks();
        }
        else
        {
            rtl8723de_rx_poll();
        }

        uint64_t fl = irq_save();                                /* the receive path can publish from the timer interrupt */
        int n = wifi_get_networks(tmp, WIFI_NETWORK_CACHE_SIZE);
        irq_restore(fl);
        if (n > 0) wifi_update_network_cache(tmp, n);
    }

    int count = wifi_get_network_count();                        /* served from the cache, also while connected */
    if (count < 0) count = 0;
    pos += ksnprintf(t + pos, cap - pos, "STATUS=%s\nCOUNT=%d\n",
                     wifi_is_ready() ? "READY" : "NOT_READY", count);

    rtl8723de_diag_t dg;
    memset(&dg, 0, sizeof dg);
    if (rtl8723de_get_diagnostics(&dg) == 0 && dg.pci_found) {
        const char *hw = (dg.fw_rc == 0 && dg.stage == 5) ? "Firmware running"
                       : (dg.stage == 5)                  ? "Powered, no firmware"
                                                          : "Detected";
        char mac[18]; fmt_mac(mac, dg.mac);
        pos += ksnprintf(t + pos, cap - pos,
                         "ADAPTER=Realtek RTL8723DE\nHW_STATE=%s\nHW_MAC=%s\nSCAN=%s\n",
                         hw, mac, dg.rx_ready ? "passive" : "unsupported");
    }

    for (int i = 0; i < count && pos < cap - 80; i++) {
        wifi_network_t net;
        memset(&net, 0, sizeof net);
        if (wifi_get_network(i, &net) == 0) wifi_append_network(t, cap, &pos, &net);
    }
    return pos;
}
static int wifi_read(struct file *f, void *buf, size_t size)
{
    static char t[6144];                                      /* about 70 bytes per network, 64 networks */
    static size_t t_len;
    if (f->position == 0) t_len = wifi_build_text(t, sizeof t);
    return text_read(f, buf, size, t, t_len);
}

static void diag_put(char *buf, size_t size, size_t *pos, const char *name, const char *value)
{
    if (*pos >= size) return;
    int w = ksnprintf(buf + *pos, size - *pos, "DIAG=%s=%s\n", name, value);
    if (w > 0) { *pos += (size_t)w; if (*pos >= size) *pos = size - 1; }
}

static void diag_hex(char *buf, size_t size, size_t *pos, const char *name, uint64_t v, int digits)
{
    char hx[24] = "0x";
    fmt_hex(hx + 2, v, digits);
    diag_put(buf, size, pos, name, hx);
}

static void diag_int(char *buf, size_t size, size_t *pos, const char *name, int v)
{
    if (*pos >= size) return;
    int w = ksnprintf(buf + *pos, size - *pos, "DIAG=%s=%d\n", name, v);
    if (w > 0) { *pos += (size_t)w; if (*pos >= size) *pos = size - 1; }
}


static void wifi_append_diagnostics(char *buffer, size_t buffer_size, size_t *pos)
{
    static const char *const reg_names[6] =
        { "REG_0000", "REG_0004", "REG_0008", "REG_001C", "REG_0080", "REG_00F0" };

    rtl8723de_diag_t diag;
    memset(&diag, 0, sizeof(diag));
    if (rtl8723de_get_diagnostics(&diag) != 0) return;

    diag_put(buffer, buffer_size, pos, "ERROR", diag.error);
    diag_int(buffer, buffer_size, pos, "PCI_FOUND",   diag.pci_found);
    diag_int(buffer, buffer_size, pos, "BAR2_VALID",  diag.bar2_valid);
    diag_int(buffer, buffer_size, pos, "PCI_ENABLED", diag.pci_enabled);
    diag_int(buffer, buffer_size, pos, "MMIO_MAPPED", diag.mmio_mapped);

    diag_hex(buffer, buffer_size, pos, "PCI_ID",    diag.pci_id,    8);
    diag_hex(buffer, buffer_size, pos, "PCI_CLASS", diag.pci_class, 8);
    diag_hex(buffer, buffer_size, pos, "BAR0",      diag.bar0,      8);
    diag_hex(buffer, buffer_size, pos, "BAR2",      diag.bar2,      8);
    diag_hex(buffer, buffer_size, pos, "BAR3",      diag.bar3,      8);
    diag_int(buffer, buffer_size, pos, "BUS",      diag.bus);
    diag_int(buffer, buffer_size, pos, "DEVICE",   diag.device);
    diag_int(buffer, buffer_size, pos, "FUNCTION", diag.function);

    diag_hex(buffer, buffer_size, pos, "MMIO_PHYS", diag.mmio_phys, 16);
    diag_hex(buffer, buffer_size, pos, "MMIO_VIRT", (uint64_t)diag.mmio_virt, 16);
    diag_int(buffer, buffer_size, pos, "MMIO_SIZE", (int)diag.mmio_size);

    diag_hex(buffer, buffer_size, pos, "PMCSR", diag.pmcsr, 4);
    diag_int(buffer, buffer_size, pos, "ALIVE", diag.alive);
    for (int i = 0; i < 6; i++)
        diag_hex(buffer, buffer_size, pos, reg_names[i], diag.reg[i], 8);

    diag_hex(buffer, buffer_size, pos, "SYS_CFG1",  diag.cfg1, 8);
    diag_int(buffer, buffer_size, pos, "CHIP_CUT",  diag.cut);
    diag_hex(buffer, buffer_size, pos, "CR_PRE",   diag.cr_pre, 2);
    diag_hex(buffer, buffer_size, pos, "CR_OFF",   diag.cr_off, 2);
    diag_hex(buffer, buffer_size, pos, "CR_ON",    diag.cr_on, 2);
    diag_hex(buffer, buffer_size, pos, "CR_FINAL", diag.cr_final, 4);
    diag_int(buffer, buffer_size, pos, "EXEC_OFF", diag.exec_off);
    diag_int(buffer, buffer_size, pos, "SKIP_OFF", diag.skip_off);
    diag_int(buffer, buffer_size, pos, "EXEC_ON",  diag.exec_on);
    diag_int(buffer, buffer_size, pos, "SKIP_ON",  diag.skip_on);
    diag_int(buffer, buffer_size, pos, "DELAY_10MS_MEASURED", diag.delay_test_ms);
    static const char *const an[7] = { "AFTER_0000", "AFTER_0004", "AFTER_0008", "AFTER_001C", "AFTER_0080", "AFTER_00F0", "AFTER_0100" };
    for (int i = 0; i < 7; i++) diag_hex(buffer, buffer_size, pos, an[i], diag.reg_after[i], 8);
    diag_int(buffer, buffer_size, pos, "PWR_STAGE", diag.stage);
    diag_int(buffer, buffer_size, pos, "PWR_RC",    diag.pwr_rc);
    diag_hex(buffer, buffer_size, pos, "POLL_FAIL_OFFSET", diag.poll_fail_offset, 4);
    diag_hex(buffer, buffer_size, pos, "POLL_FAIL_VALUE",  diag.poll_fail_value, 2);

    diag_int(buffer, buffer_size, pos, "ON_ATTEMPTS",   diag.on_attempts);
    diag_int(buffer, buffer_size, pos, "WRITES_TRACED", diag.wr_total);
    diag_int(buffer, buffer_size, pos, "WRITES_NOT_STICKING", diag.wr_bad_n);
    diag_int(buffer, buffer_size, pos, "POLL_CALLS",    diag.poll_calls);
    diag_int(buffer, buffer_size, pos, "POLL_INSTANT",  diag.poll_instant);
    static const char *const r4[5] = { "R04_PRE", "R04_OFF", "R04_ON1", "R04_ON2", "R04_ON3" };
    for (int i = 0; i < 5; i++) diag_hex(buffer, buffer_size, pos, r4[i], diag.reg04[i], 8);
    diag_hex(buffer, buffer_size, pos, "LINK_BEFORE", diag.link_before, 8);
    diag_hex(buffer, buffer_size, pos, "LINK_AFTER",  diag.link_after, 8);
    for (int i = 0; i < diag.wr_bad_n && i < 8; i++) {
        char name[] = "BADWR_0"; name[6] = (char)('0' + i);
        char v[40] = "off=0x"; fmt_hex(v + 6, diag.wr_bad[i].off, 4);
        char *p = v + 10; const char *s = " want=0x"; while (*s) *p++ = *s++;
        fmt_hex(p, diag.wr_bad[i].want, 2); p += 2;
        s = " got=0x"; while (*s) *p++ = *s++;
        fmt_hex(p, diag.wr_bad[i].got, 2);
        diag_put(buffer, buffer_size, pos, name, v);
    }

    diag_hex(buffer, buffer_size, pos, "CR_ATT1", diag.cr_att[0], 2);
    diag_hex(buffer, buffer_size, pos, "CR_ATT2", diag.cr_att[1], 2);
    diag_hex(buffer, buffer_size, pos, "CR_ATT3", diag.cr_att[2], 2);
    diag_hex(buffer, buffer_size, pos, "RSV_BEFORE_UNLOCK", diag.rsv_before_unlock, 2);
    diag_hex(buffer, buffer_size, pos, "RSV_AFTER_UNLOCK",  diag.rsv_after_unlock, 2);

    diag_int(buffer, buffer_size, pos, "FW_RC",         diag.fw_rc);
    diag_int(buffer, buffer_size, pos, "FW_LEN",        (int)diag.fw_len);
    diag_hex(buffer, buffer_size, pos, "FW_HDR_SIG",    diag.fw_hdr_sig, 4);
    diag_hex(buffer, buffer_size, pos, "FW_VERSION",    diag.fw_ver, 4);
    diag_int(buffer, buffer_size, pos, "FW_PAGES",      diag.fw_pages);
    diag_int(buffer, buffer_size, pos, "FW_DL_READY",   diag.fw_dl_ready);
    diag_hex(buffer, buffer_size, pos, "MCUFW_BEFORE",  diag.fw_ctrl_before, 8);
    diag_hex(buffer, buffer_size, pos, "MCUFW_AFTER",   diag.fw_ctrl_after, 8);

    diag_int(buffer, buffer_size, pos, "EFUSE_RC",         diag.efuse_rc);
    diag_hex(buffer, buffer_size, pos, "EFUSE_RTL_ID",     diag.efuse_rtl_id, 4);
    diag_hex(buffer, buffer_size, pos, "EFUSE_VENDOR_ID",  diag.efuse_vid, 4);
    diag_hex(buffer, buffer_size, pos, "EFUSE_DEVICE_ID",  diag.efuse_did, 4);
    diag_int(buffer, buffer_size, pos, "EFUSE_BYTES_USED", diag.efuse_used);
    char mac[18];
    for (int i = 0; i < 6; i++) { fmt_hex(mac + i * 3, diag.mac[i], 2); mac[i * 3 + 2] = (i < 5) ? ':' : 0; }
    diag_put(buffer, buffer_size, pos, "MAC_ADDRESS", mac);

    diag_hex(buffer, buffer_size, pos, "XTAL_CAP",      diag.xtal_cap, 2);
    diag_hex(buffer, buffer_size, pos, "THERMAL_METER", diag.thermal_meter, 2);
    diag_hex(buffer, buffer_size, pos, "EFUSE_AFE",     diag.efuse_afe, 2);
    diag_int(buffer, buffer_size, pos, "PHY_PARA_WRITTEN", diag.phy_para_written);
    diag_int(buffer, buffer_size, pos, "PHY_PARA_FAILED",  diag.phy_para_failed);

    static const char *const tn[4] = { "MAC", "BB", "AGC", "RF" };
    for (int i = 0; i < 4; i++) {
        char k[24] = "TBL_", *p = k + 4; const char *s = tn[i]; while (*s) *p++ = *s++;
        const char *suf = "_WRITES"; while (*suf) *p++ = *suf++; *p = 0;
        diag_int(buffer, buffer_size, pos, k, (int)diag.tbl_writes[i]);
    }
    diag_int(buffer, buffer_size, pos, "BB_VERIFY_OK",  (int)diag.bb_ok);
    diag_int(buffer, buffer_size, pos, "BB_VERIFY_BAD", (int)diag.bb_bad);
    diag_hex(buffer, buffer_size, pos, "BB_BAD_ADDR", diag.bb_bad_addr, 4);
    diag_hex(buffer, buffer_size, pos, "BB_BAD_GOT",  diag.bb_bad_got, 8);
    diag_hex(buffer, buffer_size, pos, "BB_BAD_WANT", diag.bb_bad_want, 8);
    diag_hex(buffer, buffer_size, pos, "BB_BAD_0", diag.bb_bad_addrs[0], 4);
    diag_hex(buffer, buffer_size, pos, "BB_BAD_1", diag.bb_bad_addrs[1], 4);


    diag_int(buffer, buffer_size, pos, "MAC_INIT_RC", diag.mac_rc);
    diag_int(buffer, buffer_size, pos, "LLT_RC",      diag.llt_rc);
    diag_hex(buffer, buffer_size, pos, "CR_AFTER_MAC",  diag.cr_after_mac, 4);
    diag_hex(buffer, buffer_size, pos, "RCR_AFTER_MAC", diag.rcr_after_mac, 8);
    diag_int(buffer, buffer_size, pos, "PHY_POST",    diag.phy_post);
    diag_int(buffer, buffer_size, pos, "RX_INIT_RC",  diag.rx_rc);
    diag_hex(buffer, buffer_size, pos, "RCR_NOW",     diag.rcr_rb, 8);
    diag_hex(buffer, buffer_size, pos, "RXFLTMAP0",   diag.rxflt_rb, 4);
    diag_int(buffer, buffer_size, pos, "RX_FRAMES",   (int)diag.rx_frames);
    diag_int(buffer, buffer_size, pos, "RX_C2H",      (int)diag.rx_c2h);
    diag_int(buffer, buffer_size, pos, "RX_CRC_ERR",  (int)diag.rx_crc);
    diag_int(buffer, buffer_size, pos, "RX_MGMT",     (int)diag.rx_mgmt);
    diag_int(buffer, buffer_size, pos, "RX_BEACONS",  (int)diag.rx_beacon);
    diag_int(buffer, buffer_size, pos, "RX_NETWORKS", (int)diag.rx_nets);
    diag_int(buffer, buffer_size, pos, "RX_TAG_MISMATCH", (int)diag.rx_tag_bad);
    diag_hex(buffer, buffer_size, pos, "RX_IDX_RAW",  diag.rx_raw_idx, 8);
    diag_hex(buffer, buffer_size, pos, "RX_FIRST_W0", diag.rx_first_w0, 8);
    {
        char h[24 * 3 + 1];
        for (int i = 0; i < 24; i++) { fmt_hex(h + i * 3, diag.rx_first[i], 2); h[i * 3 + 2] = ' '; }
        h[24 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "RX_FIRST_BYTES", h);
    }

    diag_int(buffer, buffer_size, pos, "BRINGUP_LIMIT", diag.stage_limit);
    diag_int(buffer, buffer_size, pos, "BRINGUP_DONE",  diag.bringup_done);

    diag_int(buffer, buffer_size, pos, "RX_POLLS",    (int)diag.rx_polls);
    diag_int(buffer, buffer_size, pos, "RX_HW_OOB",   (int)diag.rx_hw_oob);
    diag_hex(buffer, buffer_size, pos, "RX_HW_IDX",   diag.rx_hw_idx, 4);
    diag_hex(buffer, buffer_size, pos, "RX_BD0_PKT",  diag.rx_bd0_pkt, 4);
    {
        char h[32 * 3 + 1];
        for (int i = 0; i < 32; i++) { fmt_hex(h + i * 3, diag.rx_buf0[i], 2); h[i * 3 + 2] = ' '; }
        h[32 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "RX_BUF0_BYTES", h);
    }

    extern uint64_t g_root_image_base, g_root_image_size;
    diag_int(buffer, buffer_size, pos, "PEEK_LEVEL",     diag.peek_level);
    diag_int(buffer, buffer_size, pos, "RX_PA_SKIPPED",  (int)diag.rx_pa_skipped);
    diag_hex(buffer, buffer_size, pos, "RX_BD_PA",       diag.rx_bd_pa, 9);
    diag_hex(buffer, buffer_size, pos, "RX_BUF_PA_MIN",  diag.rx_buf_pa_min, 9);
    diag_hex(buffer, buffer_size, pos, "RX_BUF_PA_MAX",  diag.rx_buf_pa_max, 9);
    diag_hex(buffer, buffer_size, pos, "RAMDISK_BASE",   g_root_image_base, 9);
    diag_hex(buffer, buffer_size, pos, "RAMDISK_END",    g_root_image_base + g_root_image_size, 9);
    diag_hex(buffer, buffer_size, pos, "RX_BD0_DMA",     diag.rx_bd0_dma, 8);

    diag_int(buffer, buffer_size, pos, "RX_TYPE_MGMT",  (int)diag.rx_type_cnt[0]);
    diag_int(buffer, buffer_size, pos, "RX_TYPE_CTRL",  (int)diag.rx_type_cnt[1]);
    diag_int(buffer, buffer_size, pos, "RX_TYPE_DATA",  (int)diag.rx_type_cnt[2]);
    diag_int(buffer, buffer_size, pos, "RX_SUB_BEACON",    (int)diag.rx_sub_cnt[8]);
    diag_int(buffer, buffer_size, pos, "RX_SUB_PROBERESP", (int)diag.rx_sub_cnt[5]);
    diag_int(buffer, buffer_size, pos, "RX_SUB_PROBEREQ",  (int)diag.rx_sub_cnt[4]);
    int other = 0; for (int i = 0; i < 16; i++) if (i != 4 && i != 5 && i != 8) other += (int)diag.rx_sub_cnt[i];
    diag_int(buffer, buffer_size, pos, "RX_SUB_OTHER",  other);
    diag_int(buffer, buffer_size, pos, "RX_LAST_RSSI",  diag.rx_last_rssi);
    diag_int(buffer, buffer_size, pos, "RX_LAST_RATE",  diag.rx_last_rate);
    diag_int(buffer, buffer_size, pos, "RX_PAYLOAD_LEN", diag.rx_pl_len);
    {
        char h[32 * 3 + 1];
        for (int i = 0; i < 32; i++) { fmt_hex(h + i * 3, diag.rx_pl[i], 2); h[i * 3 + 2] = ' '; }
        h[32 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "RX_PAYLOAD_BYTES", h);
    }

    diag_int(buffer, buffer_size, pos, "LCK_DONE", diag.lck_done);
    diag_int(buffer, buffer_size, pos, "CHANNEL",  diag.channel);
    {
        char h[24 * 3 + 1];
        for (int i = 0; i < 24; i++) { fmt_hex(h + i * 3, diag.efuse_rf[i], 2); h[i * 3 + 2] = ' '; }
        h[24 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "EFUSE_B8_CF", h);
    }

    diag_hex(buffer, buffer_size, pos, "RCR_LIVE",       diag.rcr_live, 8);
    diag_hex(buffer, buffer_size, pos, "EFUSE_C1_BOARD", diag.ef_c1, 2);
    diag_hex(buffer, buffer_size, pos, "EFUSE_C3_BT",    diag.ef_c3, 2);
    diag_hex(buffer, buffer_size, pos, "EFUSE_C9_ANT",   diag.ef_c9, 2);
    diag_hex(buffer, buffer_size, pos, "EFUSE_CA_RFE",   diag.ef_ca, 2);
    {
        char h[8 * 3 + 1];
        for (int i = 0; i < 8; i++) { fmt_hex(h + i * 3, diag.rx_phy[i], 2); h[i * 3 + 2] = ' '; }
        h[8 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "RX_PHY_BYTES", h);
    }

    diag_hex(buffer, buffer_size, pos, "ANT_SEL",  diag.ant_sel, 4);
    diag_int(buffer, buffer_size, pos, "SWEEPS",   (int)diag.sweeps);
    diag_int(buffer, buffer_size, pos, "RSSI_MAX", diag.rssi_max);
    diag_int(buffer, buffer_size, pos, "RSSI_AVG", diag.rssi_n ? diag.rssi_sum / (int)diag.rssi_n : 0);
    diag_int(buffer, buffer_size, pos, "RSSI_N",   (int)diag.rssi_n);
    for (int c = 1; c <= 13; c++) {
        char k[16];
        ksnprintf(k, sizeof k, "FRAMES_CH_%d", c);
        diag_int(buffer, buffer_size, pos, k, (int)diag.ch_frames[c]);
    }

    diag_int(buffer, buffer_size, pos, "TX_READY", diag.tx_ready);
    diag_int(buffer, buffer_size, pos, "TX_SENT",  (int)diag.tx_sent);
    diag_int(buffer, buffer_size, pos, "TX_FULL",  (int)diag.tx_full);
    diag_hex(buffer, buffer_size, pos, "TX_IDX_RAW", diag.tx_idx_raw, 8);
    diag_int(buffer, buffer_size, pos, "RX_PROBERESP_TO_US", (int)diag.rx_to_us);
    {
        char h[40 * 3 + 1];
        for (int i = 0; i < 40; i++) { fmt_hex(h + i * 3, diag.tx_desc[i], 2); h[i * 3 + 2] = ' '; }
        h[40 * 3] = 0;
        diag_put(buffer, buffer_size, pos, "TX_DESC_BYTES", h);
    }

    diag_int(buffer, buffer_size, pos, "RX_OFFCHAN", (int)diag.rx_offchan);
}


static int wifi_diag_read(struct file *f, void *buf, size_t size)
{
    static char t[8192];
    static size_t t_len;
    if (f->position == 0) {
        size_t pos = 0;
        
        if (g_radio_on)
        {
            rtl8723de_rx_peek(wifi_peek_level());
        }
        memset(t, 0, sizeof t);
        wifi_append_diagnostics(t, sizeof t, &pos);
        t_len = pos;
    }
    return text_read(f, buf, size, t, t_len);
}

static struct file_operations wifi_diag_fops = { .read = wifi_diag_read };

/*
 * Proc file operations.
 */
static struct file_operations wifi_fops =
{
    .read = wifi_read
};

static void wipe(void *p, size_t n) { volatile uint8_t *v = p; while (n--) *v++ = 0; }

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_dec(const char *s) { int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return v; }

static int parse_hex(const char *s, uint8_t *out, size_t max)         /* "-" is the empty string; returns the byte count or -1 */
{
    if (s[0] == '-' && !s[1]) return 0;
    size_t n = strlen(s);
    if ((n & 1) || n / 2 > max) return -1;
    for (size_t i = 0; i < n / 2; i++) {
        int a = hexv(s[2 * i]), b = hexv(s[2 * i + 1]);
        if (a < 0 || b < 0) return -1;
        out[i] = (uint8_t)((a << 4) | b);
    }
    return (int)(n / 2);
}

static int parse_mac(const char *s, uint8_t *mac)
{
    if (strlen(s) != 17) return -1;
    for (int i = 0; i < 6; i++) {
        int a = hexv(s[i * 3]), b = hexv(s[i * 3 + 1]);
        if (a < 0 || b < 0 || (i < 5 && s[i * 3 + 2] != ':')) return -1;
        mac[i] = (uint8_t)((a << 4) | b);
    }
    return 0;
}

static int tokenize(char *s, char **tok, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') *s++ = 0;
        if (!*s) break;
        tok[n++] = s;
        while (*s && *s != ' ' && *s != '\n' && *s != '\t' && *s != '\r') s++;
    }
    return n;
}

/* "connect <bssid> <channel> <security> <ssid-hex> <passphrase-hex>"; "-" stands for an empty string */
static int do_connect(char **tok, int n)
{
    if (!g_radio_on) return -1;


    if (n != 6) return -1;
    wifi_conn_req_t r;
    memset(&r, 0, sizeof r);
    if (parse_mac(tok[1], r.bssid) < 0) return -1;
    r.channel  = (uint8_t)parse_dec(tok[2]);
    r.security = (uint8_t)parse_dec(tok[3]);
    int sl = parse_hex(tok[4], (uint8_t *)r.ssid, 32);
    int pl = parse_hex(tok[5], (uint8_t *)r.pass, 63);
    if (sl < 0 || pl < 0) { wipe(&r, sizeof r); return -1; }
    r.ssid_len = (uint8_t)sl;
    int rc = wifi_conn_connect(&r);
    wipe(&r, sizeof r);
    return rc;
}

extern void wifi_http_request(const char *host, const char *path);

static int wifi_ctl_write(struct file *f, const void *buf, size_t size)
{
    static char s[320];
    char *tok[8];
    (void)f;
    if (size == 0 || size >= sizeof s) return -1;
    memcpy(s, buf, size);
    s[size] = 0;
    int n = tokenize(s, tok, 8);
    if (n > 0) {
        extern void rtl8723de_set_antenna_choice(int); extern void rtl8723de_rx_stats_reset(void);
        if      (!strcmp(tok[0], "off"))                  log_info("WIFI", "wifi_ctl: off -> %d", rtl8723de_mac_power_off());
        else if (!strcmp(tok[0], "ant") && n > 1)       { rtl8723de_set_antenna_choice(parse_dec(tok[1])); rtl8723de_rx_stats_reset(); }
        else if (!strcmp(tok[0], "reset"))                rtl8723de_rx_stats_reset();
        else if (!strcmp(tok[0], "scan"))                 g_force_scan = 1;
        else if (!strcmp(tok[0], "connect"))              log_info("WIFI", "wifi_ctl: connect -> %d", do_connect(tok, n));
        else if (!strcmp(tok[0], "disconnect"))           wifi_conn_disconnect();
        else if (!strcmp(tok[0], "radio") && n > 1)       log_info("WIFI", "wifi_ctl: radio -> %d", wifi_radio_set(parse_dec(tok[1])));
        else if (!strcmp(tok[0], "fetch") && n > 1)     { wifi_http_request(tok[1], n > 2 ? tok[2] : "/");
                                                          log_info("WIFI", "wifi_ctl: fetch %s", tok[1]); }
        else if (!strcmp(tok[0], "poll"))                 wifi_conn_service();
    }
    wipe(s, sizeof s);                                    /* the buffer held a passphrase */
    return (int)size;
}

static int wifi_conn_read(struct file *f, void *buf, size_t size)
{
    static char t[400];
    static size_t len;
    if (f->position == 0)
    {
        wifi_conn_service();
        len = wifi_conn_text(t, sizeof t);
    }
    return text_read(f, buf, size, t, len);
}
static struct file_operations wifi_conn_fops = { .read = wifi_conn_read };
static struct file_operations wifi_ctl_fops = { .write = wifi_ctl_write };

/*
 * Initialize Wi-Fi proc interface.
 */
int wifi_proc_init(void)
{
    wifi_beacon_selftest();
    /*
     * Initialize the network cache with an initial scan.
     */
    wifi_update_network_cache(NULL, 0);

    g_wifi_driver_ready = 0;

    VFS_RegisterDevice("/proc/net/wifi", &wifi_fops, NULL);
    log_info("WIFI", "Registered /proc/net/wifi...");

    VFS_RegisterDevice("/proc/net/wifi_diag", &wifi_diag_fops, NULL);
    
    VFS_RegisterDevice("/proc/net/wifi_ctl", &wifi_ctl_fops, NULL);
    log_info("WIFI", "Registered /proc/net/wifi_ctl...");

    VFS_RegisterDevice("/proc/net/wifi_conn", &wifi_conn_fops, NULL);
    log_info("WIFI", "Registered /proc/net/wifi_conn...");

    /*
     * Initial discovery.
     */
    wifi_refresh_networks();

    return 0;
}


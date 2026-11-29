// wifi_proc.c

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "debug.h"
#include "hal/vfs.h"
#include "wifi.h"
#include "wifi_driver.h"
#include "rtl8723de.h"

// Maximum networks stored by the Wi-Fi manager.
// #define WIFI_NETWORK_CACHE_SIZE 256
#define WIFI_NETWORK_CACHE_SIZE 20

#define WIFI_PROC_BUFFER_SIZE 8192

static int g_wifi_driver_ready = 0;
extern int rtl8723de_mac_power_off(void);

wifi_network_t g_wifi_networks[WIFI_NETWORK_CACHE_SIZE];

static int g_wifi_network_count = 0;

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

    log_info("WIFI", "memset 1 called...");
    log_info("WIFI", "wifi count = %d", count);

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

static int wifi_read(struct file *f, void *buf, size_t size)
{
    char t[2048];
    size_t pos = 0;
    memset(t, 0, sizeof t);

    int count = wifi_get_network_count();
    if (count < 0) count = 0;
    pos += ksnprintf(t + pos, sizeof(t) - pos, "STATUS=%s\nCOUNT=%d\n",
                     wifi_is_ready() ? "READY" : "NOT_READY", count);

    rtl8723de_diag_t dg;
    memset(&dg, 0, sizeof dg);
    if (rtl8723de_get_diagnostics(&dg) == 0 && dg.pci_found) {
        const char *hw = (dg.fw_rc == 0 && dg.stage == 5) ? "Firmware running"
                       : (dg.stage == 5)                  ? "Powered, no firmware"
                                                          : "Detected";
        char mac[18]; fmt_mac(mac, dg.mac);
        pos += ksnprintf(t + pos, sizeof(t) - pos,
                         "ADAPTER=Realtek RTL8723DE\nHW_STATE=%s\nHW_MAC=%s\nSCAN=unsupported\n", hw, mac);
    }

    for (int i = 0; i < count && pos < sizeof(t) - 80; i++) {
        wifi_network_t net;
        memset(&net, 0, sizeof net);
        if (wifi_get_network(i, &net) == 0) wifi_append_network(t, sizeof t, &pos, &net);
    }
    return text_read(f, buf, size, t, pos);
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
}
static int wifi_diag_read(struct file *f, void *buf, size_t size)
{
    char t[6144];
    size_t pos = 0;
    memset(t, 0, sizeof t);
    wifi_append_diagnostics(t, sizeof t, &pos);
    return text_read(f, buf, size, t, pos);
}

static struct file_operations wifi_diag_fops = { .read = wifi_diag_read };

// /*
//  * Append RTL8723DE diagnostics.
//  */
// static void wifi_append_diagnostics(
//     char *buffer,
//     size_t buffer_size,
//     size_t *pos)
// {
//     rtl8723de_diag_t diag;

//     if (!buffer || !pos || *pos >= buffer_size)
//         return;

//     memset(&diag, 0, sizeof(diag));

//     if (rtl8723de_get_diagnostics(&diag) != 0)
//         return;

//     uint32_t phys_low  = (uint32_t)diag.mmio_phys;
//     uint32_t phys_high = (uint32_t)(diag.mmio_phys >> 32);

//     uint32_t virt_low  = (uint32_t)diag.mmio_virt;
//     uint32_t virt_high = (uint32_t)(diag.mmio_virt >> 32);

//     int written = ksnprintf(
//         buffer + *pos,
//         buffer_size - *pos,

//         "DIAG=ERROR=%s "
//         "PCI_FOUND=%d "
//         "BAR2_VALID=%d "
//         "PCI_ENABLED=%d "
//         "MMIO_MAPPED=%d "
//         "PCI_ID=0x%x "
//         "PCI_CLASS=0x%x "
//         "BAR0=0x%x "
//         "BAR2=0x%x "
//         "BAR3=0x%x "
//         "BUS=%d DEVICE=%d FUNCTION=%d "
//         "MMIO_PHYS_HI=%d MMIO_PHYS_LO=%d "
//         "MMIO_VIRT_HI=%d MMIO_VIRT_LO=%d "
//         "MMIO_SIZE=%d COUNT=%d\n",

//         diag.error ? diag.error : "None",
//         (int)diag.pci_found,
//         (int)diag.bar2_valid,
//         (int)diag.pci_enabled,
//         (int)diag.mmio_mapped,
//         (unsigned int)diag.pci_id,
//         (unsigned int)diag.pci_class,
//         (unsigned int)diag.bar0,
//         (unsigned int)diag.bar2,
//         (unsigned int)diag.bar3,
//         (int)diag.bus,
//         (int)diag.device,
//         (int)diag.function,
//         (unsigned int)phys_high,
//         (unsigned int)phys_low,
//         (unsigned int)virt_high,
//         (unsigned int)virt_low,
//         (int)diag.mmio_size,
//         g_wifi_network_count
//     );

//     if (written > 0)
//     {
//         size_t remaining = buffer_size - *pos;

//         if ((size_t)written >= remaining)
//             *pos = buffer_size - 1;
//         else
//             *pos += (size_t)written;
//     }
// }

// /*
//  * /proc/net/wifi read operation.
//  */
// static int wifi_read(
//     struct file *f,
//     void *buf,
//     size_t size)
// {
//     char t[WIFI_PROC_BUFFER_SIZE];

//     size_t pos = 0;

//     log_info("WIFI", "memset 6 called...");

//     memset(t, 0, sizeof(t));

//     int count = wifi_get_network_count();

//     if (count < 0)
//         count = 0;

//     pos += ksnprintf(
//         t + pos,
//         sizeof(t) - pos,
//         "STATUS=%s\nCOUNT=%d\n",
//         wifi_is_ready() ? "READY" : "NOT_READY",
//         count
//     );

//     rtl8723de_diag_t dg;
//     memset(&dg, 0, sizeof dg);
//     if (rtl8723de_get_diagnostics(&dg) == 0 && dg.pci_found) {
//         const char *hw = (dg.fw_rc == 0 && dg.stage == 5) ? "firmware running"
//                        : (dg.stage == 5)                  ? "powered, no firmware"
//                                                           : "detected";
//         char mac[18];
//         for (int i = 0; i < 6; i++) { fmt_hex(mac + i * 3, dg.mac[i], 2); mac[i * 3 + 2] = (i < 5) ? ':' : 0; }
//         pos += ksnprintf(t + pos, sizeof(t) - pos,
//                          "NETWORK=ADAPTER=Realtek RTL8723DE\nNETWORK=HW_STATE=%s\nNETWORK=HW_MAC=%s\n", hw, mac);
//     }

//     /*
//      * Print cached networks.
//      */
//     for (int i = 0; i < count; i++)
//     {
//         wifi_network_t net;

//         log_info("WIFI", "memset 7 called...");

//         memset(&net, 0, sizeof(net));

//         if (wifi_get_network(i, &net) != 0)
//             continue;

//         wifi_append_network(
//             t,
//             sizeof(t),
//             &pos,
//             &net
//         );

//         if (pos >= sizeof(t) - 1)
//             break;
//     }

//     /*
//      * Append hardware diagnostics.
//      */
//     wifi_append_diagnostics(
//         t,
//         sizeof(t),
//         &pos
//     );

//     return text_read(
//         f,
//         buf,
//         size,
//         t,
//         pos
//     );
// }

/*
 * Proc file operations.
 */
static struct file_operations wifi_fops =
{
    .read = wifi_read
};

static int wifi_ctl_write(struct file *f, const void *buf, size_t size)
{
    const char *s = buf;
    if (size >= 3 && s[0] == 'o' && s[1] == 'f' && s[2] == 'f')
        log_info("WIFI", "wifi_ctl: off -> %d", rtl8723de_mac_power_off());
    return (int)size;
}
static struct file_operations wifi_ctl_fops = { .write = wifi_ctl_write };

/*
 * Initialize Wi-Fi proc interface.
 */
int wifi_proc_init(void)
{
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

    /*
     * Initial discovery.
     */
    wifi_refresh_networks();

    return 0;
}


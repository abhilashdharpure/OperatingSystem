#include "rtl8723de.h"
#include "wifi_driver.h"

#include "debug.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/xhci.h"
#include <stdint.h>
#include <string.h>
#include "paging.h"
#include "arch/x86_64/xhci.h"

#define RTL_VENDOR_ID 0x10EC
#define RTL_DEVICE_ID 0xD723

static rtl8723de_device_t g_rtl8723de;

static rtl8723de_diag_t g_rtl8723de_diag;
extern char g_cmdline[128];

#define RTL8723DE_MAX_NETWORKS 64

/*
 * RTL8723DE scan-result cache.
 *
 * This cache will eventually be populated by the
 * beacon/probe-response frame parser.
 */
static wifi_network_t g_rtl8723de_networks[RTL8723DE_MAX_NETWORKS];

static int g_rtl8723de_network_count = 0;

/*
 * Connection state maintained by the driver API.
 *
 * This does not mean an actual Wi-Fi connection
 * has been established.
 */
static int g_rtl8723de_connected = 0;

static char g_rtl8723de_connected_ssid[64] = {0};

extern uint64_t *kernel_pml4_virt;
extern pci_dev_t g_pci[64];
extern int g_npci;

#define PCI_BAR2_OFFSET      0x18
#define PCI_BAR3_OFFSET      0x1C

#define RTL8723DE_MMIO_SIZE  (64 * 1024)

uint8_t  rtl_r8 (uint32_t off) { return RTL_REG8 (&g_rtl8723de, off); }
uint16_t rtl_r16(uint32_t off) { return RTL_REG16(&g_rtl8723de, off); }
uint32_t rtl_r32(uint32_t off) { return RTL_REG32(&g_rtl8723de, off); }
void rtl_w8 (uint32_t off, uint8_t  v) { RTL_REG8 (&g_rtl8723de, off) = v; }
void rtl_w16(uint32_t off, uint16_t v) { RTL_REG16(&g_rtl8723de, off) = v; }
void rtl_w32(uint32_t off, uint32_t v) { RTL_REG32(&g_rtl8723de, off) = v; }
rtl8723de_diag_t *rtl8723de_diag_ptr(void) { return &g_rtl8723de_diag; }

static int rtl8723de_read_bar2(pci_dev_t *dev)
{
    uint32_t bar2_low;
    uint32_t bar3_high;

    bar2_low = pci_read32(
        dev->bus, dev->dev, dev->fn,
        PCI_BAR2_OFFSET);

    bar3_high = pci_read32(
        dev->bus, dev->dev, dev->fn,
        PCI_BAR3_OFFSET);

    /* BAR2 must be a memory BAR. */
    if (bar2_low & 1)
    {
        log_error("RTL8723DE", "BAR2 is not a memory BAR");
        return -1;
    }

    /* Memory BAR type: 10b means 64-bit. */
    if (((bar2_low >> 1) & 0x3) != 0x2)
    {
        log_error("RTL8723DE", "BAR2 is not a 64-bit BAR");
        return -1;
    }

    g_rtl8723de.mmio_phys =
        ((uint64_t)bar3_high << 32) |
        ((uint64_t)bar2_low & ~0xFULL);

    if (g_rtl8723de.mmio_phys == 0)
        return -1;

    /*
     * 64 KB is the size reported by lspci
     * for this physical adapter.
     *
     * Later, implement generic PCI BAR sizing
     * instead of relying on this observation.
     */
    g_rtl8723de.mmio_size = RTL8723DE_MMIO_SIZE;

    log_info("RTL8723DE",
             "BAR2 physical address: 0x%llx",
             (unsigned long long)g_rtl8723de.mmio_phys);

    log_info("RTL8723DE",
             "BAR2 size: %u bytes",
             (unsigned)g_rtl8723de.mmio_size);

    return 0;
}


static uint8_t pci_find_cap(const pci_dev_t *d, uint8_t id)
{
    if (!((pci_read32(d->bus, d->dev, d->fn, 0x04) >> 16) & (1u << 4))) return 0;   /* no capability list */
    uint8_t ptr = pci_read32(d->bus, d->dev, d->fn, 0x34) & 0xFC;
    for (int guard = 0; ptr && guard < 48; guard++) {
        uint32_t h = pci_read32(d->bus, d->dev, d->fn, ptr);
        if ((h & 0xFF) == id) return ptr;
        ptr = (h >> 8) & 0xFC;
    }
    return 0;
}

static void rtl8723de_wake_to_d0(void)
{
    pci_dev_t *d = &g_rtl8723de.pci;
    uint8_t pm = pci_find_cap(d, 0x01);                                   /* power management capability */
    if (!pm) { log_info("RTL8723DE", "no power-management capability"); return; }
    uint32_t pmcsr = pci_read32(d->bus, d->dev, d->fn, pm + 4);
    g_rtl8723de_diag.pmcsr = pmcsr;
    log_info("RTL8723DE", "PMCSR=%x (power state D%u)", pmcsr & 0xFFFF, pmcsr & 3);
    if (pmcsr & 3) { pci_write32(d->bus, d->dev, d->fn, pm + 4, pmcsr & ~3u); msleep(10); }
}

void rtl8723de_probe_registers(void)
{
    static const uint16_t offs[6] = { 0x00, 0x04, 0x08, 0x1C, 0x80, 0xF0 };
    for (int i = 0; i < 6; i++) {
        g_rtl8723de_diag.reg[i] = RTL_REG32(&g_rtl8723de, offs[i]);
        log_info("RTL8723DE", "reg 0x%x = %x", offs[i], g_rtl8723de_diag.reg[i]);
    }
    uint32_t cfg1 = g_rtl8723de_diag.reg[5];
    g_rtl8723de_diag.alive = (cfg1 != 0xFFFFFFFFu && cfg1 != 0);
}

void pci_debug_root(void)
{
    uint32_t id;
    uint32_t addr;

    // Check PCI host bridge: 00:00.0
    addr = 0x80000000;

    outl(0xCF8, addr);

    uint32_t cf8 = inl(0xCF8);
    id = inl(0xCFC);

    log_info("PCI", "CF8 readback = %x", cf8);
    log_info("PCI", "Root bridge ID = %x", id);

    // Check another common location
    outl(0xCF8, 0x80000800);
    id = inl(0xCFC);

    log_info("PCI", "00:01.0 ID = %x", id);
}

int pci_count(void) { return g_npci; }
const pci_dev_t *pci_get(int i) { return (i >= 0 && i < g_npci) ? &g_pci[i] : 0; }

void pci_dump_network(void)                          /* class 02: Ethernet is 02.00, Wi-Fi is 02.80 */
{
    for (int i = 0; i < g_npci; i++) {
        const pci_dev_t *p = &g_pci[i];
        if (p->cls != 0x02) continue;
        uint32_t cmd = pci_read32(p->bus, p->dev, p->fn, 0x04);
        uint32_t irq = pci_read32(p->bus, p->dev, p->fn, 0x3C);
        log_info("NET", "%x:%x.%x %x:%x class %x.%x cmd=%x irq=%u pin=%u",
                 p->bus, p->dev, p->fn, p->vendor, p->device, p->cls, p->sub, cmd & 0xFFFF, irq & 0xFF, (irq >> 8) & 0xFF);
        for (int b = 0; b < 6; b++) {
            uint32_t v = pci_read32(p->bus, p->dev, p->fn, 0x10 + b * 4);
            if (!v) continue;
            int is64 = !(v & 1) && ((v & 6) == 4);
            log_info("NET", "   BAR%d = %x %s", b, v, (v & 1) ? "(I/O)" : is64 ? "(mem64)" : "(mem)");
            if (is64) b++;                            /* a 64-bit BAR uses two slots */
        }
    }
}

void rtl8723de_set_bus_master(int on)
{
    pci_dev_t *d = &g_rtl8723de.pci;
    uint32_t c = pci_read32(d->bus, d->dev, d->fn, 0x04) & 0xFFFFu;   /* low half only: the upper half is RW1C status */
    c = on ? (c | 4u) : (c & ~4u);
    pci_write32(d->bus, d->dev, d->fn, 0x04, c);
}

static int rtl8723de_enable_pci_device(void)
{
    pci_dev_t *dev = &g_rtl8723de.pci;
    uint16_t command = (uint16_t)pci_read32(dev->bus, dev->dev, dev->fn, 0x04);

    command |= (1U << 0);                 /* I/O space */
    command |= (1U << 1);                 /* memory space */
    command &= ~(1U << 2);                /* bus master stays OFF until the receive rings exist */
    command |= (1U << 10);                /* INTx disable: we poll, and an unhandled level interrupt could hang the machine */

    /* write only the low 16 bits: the upper half is the status register, whose bits are write-1-to-clear */
    pci_write32(dev->bus, dev->dev, dev->fn, 0x04, (uint32_t)command);

    uint32_t verify = pci_read32(dev->bus, dev->dev, dev->fn, 0x04);
    if (((uint16_t)verify & 0x03) != 0x03) {
        log_error("RTL8723DE", "Failed to enable PCI command bits: 0x%x", (unsigned)(uint16_t)verify);
        return -1;
    }
    log_info("RTL8723DE", "PCI enabled: command=0x%x", (unsigned)(uint16_t)verify);
    return 0;
}

int rtl8723de_get_diagnostics(rtl8723de_diag_t *out)
{
    if (!out)
        return -1;

    *out = g_rtl8723de_diag;
    return 0;
}

static void rtl8723de_set_error(const char *error)
{
    if (!error)
        error = "Unknown error";

    size_t i = 0;

    while (error[i] && i < sizeof(g_rtl8723de_diag.error) - 1)
    {
        g_rtl8723de_diag.error[i] = error[i];
        i++;
    }

    g_rtl8723de_diag.error[i] = '\0';
}

/*
 * Update RTL8723DE scan-result cache.
 *
 * Call this from the future scan-result parser
 * after parsing valid beacon/probe-response frames.
 */
static void rtl8723de_update_network_cache(
    const wifi_network_t *networks,
    int count)
{
    if (count < 0)
        count = 0;

    if (count > RTL8723DE_MAX_NETWORKS)
        count = RTL8723DE_MAX_NETWORKS;

    memset(
        g_rtl8723de_networks,
        0,
        sizeof(g_rtl8723de_networks)
    );

    if (networks && count > 0)
    {
        memcpy(
            g_rtl8723de_networks,
            networks,
            (size_t)count * sizeof(wifi_network_t)
        );
    }

    g_rtl8723de_network_count = count;

    log_info(
        "RTL8723DE",
        "Network cache updated: %d networks",
        count
    );
}
static int cmdline_has(const char *key)
{
    for (int i = 0; g_cmdline[i]; i++) {
        int j = 0;
        while (key[j] && g_cmdline[i + j] == key[j]) j++;
        if (!key[j]) return 1;
    }
    return 0;
}

static int cmdline_int(const char *key, int def)       /* "key=NN" on the kernel line */
{
    for (int i = 0; g_cmdline[i]; i++) {
        int j = 0;
        while (key[j] && g_cmdline[i + j] == key[j]) j++;
        if (!key[j]) {
            int v = 0, n = 0;
            while (g_cmdline[i + j] >= '0' && g_cmdline[i + j] <= '9' && n < 3) { v = v * 10 + (g_cmdline[i + j] - '0'); j++; n++; }
            return n ? v : def;
        }
    }
    return def;
}

static int wifi_stage(void)          /* wifi_stage=0..7 on the kernel line; default 3: no DMA */
{
    for (int s = 0; s <= 7; s++) {
        char k[] = "wifi_stage=0"; k[11] = (char)('0' + s);
        if (cmdline_has(k)) return s;
    }
    return 7;
}

int wifi_peek_level(void)             /* wifi_peek=0..4 on the kernel line; default 0 */
{
    static int lv = -1;
    if (lv < 0) {
        lv = 0;
        for (int l = 1; l <= 4; l++) {
            char k[] = "wifi_peek=0"; k[10] = (char)('0' + l);
            if (cmdline_has(k)) lv = l;
        }
    }
    return lv;
}

void rtl8723de_read_link(uint32_t *out)
{
    pci_dev_t *d = &g_rtl8723de.pci;
    uint8_t cap = pci_find_cap(d, 0x10);                   /* PCI Express capability */
    *out = cap ? pci_read32(d->bus, d->dev, d->fn, cap + 0x10) : 0;   /* link control | link status << 16 */
}

void rtl8723de_disable_aspm(void)
{
    pci_dev_t *d = &g_rtl8723de.pci;
    uint8_t cap = pci_find_cap(d, 0x10);                       /* PCI Express capability */
    if (!cap) return;
    uint32_t lc = pci_read32(d->bus, d->dev, d->fn, cap + 0x10);
    pci_write32(d->bus, d->dev, d->fn, cap + 0x10, (uint16_t)lc & (uint16_t)~0x0103);   /* ASPM and clock PM off */
}

/* Power-on, firmware and MAC/PHY/RX/TX bring-up: the part of boot that must also run again after a radio-off. */
static int rtl8723de_hw_bringup(void)
{
    int pw = -9;
    if      (cmdline_has("wifi_poweron=2")) pw = rtl8723de_mac_power_on(1);
    else if (cmdline_has("wifi_poweron=3")) {
        rtl8723de_disable_aspm();          /* the endpoint's ASPM and clock PM off, as the BIOS value caused RxErr on this link */
        msleep(20);
        rtl8723de_pcie_phy_cfg();          /* Linux does this at probe, before any power-on */
        pw = rtl8723de_mac_power_on(0);
    }
    else if (cmdline_has("wifi_poweron=1")) pw = rtl8723de_mac_power_on(0);
    else log_info("RTL8723DE", "power-on skipped: boot the 'Wi-Fi power-on test' entry");

    if (pw != 0) return -1;

    rtl8723de_diag_t *dg = rtl8723de_diag_ptr();
    int st = wifi_stage();
    dg->stage_limit = (uint8_t)st;
    dg->bringup_done = 0;
    if (st >= 4) rtl8723de_rx_rings_init();            /* the chip must know where frames go before it can receive any */
    rtl8723de_efuse_read();
    if (rtl8723de_fw_download() != 0) return -2;

    if (st >= 1) { rtl8723de_mac_init();        dg->bringup_done = 1; }
    if (st >= 2) { rtl8723de_phy_tables_load(); dg->bringup_done = 2; }
    if (st >= 3) {
        rtl8723de_phy_post();
        if (!cmdline_has("wifi_nopost2=1")) rtl8723de_phy_post2();
        rtl8723de_lck();
        rtl8723de_set_channel((uint8_t)cmdline_int("wifi_ch=", 6));
        rtl8723de_set_antenna_choice(cmdline_int("wifi_ant=", 0));
        rtl8723de_rx_stats_reset();
        dg->bringup_done = 3;
    }
    if (st >= 4) { rtl8723de_set_bus_master(1); rtl8723de_rx_filter_enable(); rtl8723de_tx_init(); dg->bringup_done = 4; }
    if (st >= 5) { rtl8723de_rx_enable_poll(st >= 7 ? 3 : (st >= 6 ? 2 : 1)); dg->bringup_done = (uint8_t)st; }
    return 0;
}

int rtl8723de_radio_on(void)
{
    if (!g_rtl8723de.initialized) return -1;
    rtl8723de_wake_to_d0();                             /* PCI power state back to D0 if the platform changed it */
    int rc = rtl8723de_hw_bringup();
    log_info("RTL8723DE", "radio on: bring-up returned %d (stage %u)", rc, (unsigned)rtl8723de_diag_ptr()->bringup_done);
    return rc;
}

int rtl8723de_init(void)
{
    rtl8723de_update_network_cache(NULL, 0);

    g_rtl8723de_connected = 0;
    memset(
        g_rtl8723de_connected_ssid,
        0,
        sizeof(g_rtl8723de_connected_ssid)
    );


    pci_dev_t dev;

    memset(&g_rtl8723de, 0, sizeof(g_rtl8723de));
    memset(&g_rtl8723de_diag, 0, sizeof(g_rtl8723de_diag));

    g_rtl8723de.state = RTL_WIFI_OFFLINE;

    rtl8723de_set_error("Initialization started");

    if (pci_find(RTL8723DE_VENDOR_ID,
                 RTL8723DE_DEVICE_ID,
                 &dev) != 0)
    {
        rtl8723de_set_error("PCI device not found");
        g_rtl8723de.state = RTL_WIFI_ERROR;

        return -1;
    }

    g_rtl8723de.pci = dev;

    g_rtl8723de_diag.pci_found = 1;

    g_rtl8723de_diag.bus = dev.bus;
    g_rtl8723de_diag.device = dev.dev;
    g_rtl8723de_diag.function = dev.fn;

    g_rtl8723de_diag.pci_id =
        pci_read32(dev.bus, dev.dev, dev.fn, 0x00);

    g_rtl8723de_diag.pci_class =
        pci_read32(dev.bus, dev.dev, dev.fn, 0x08);

    g_rtl8723de_diag.bar0 =
        pci_read32(dev.bus, dev.dev, dev.fn, 0x10);

    g_rtl8723de_diag.bar2 =
        pci_read32(dev.bus, dev.dev, dev.fn, 0x18);

    g_rtl8723de_diag.bar3 =
        pci_read32(dev.bus, dev.dev, dev.fn, 0x1C);

    // Continue with BAR2 reading, PCI enabling and MMIO mapping.

    g_rtl8723de.pci = dev;

    // 2. Read and validate BAR2.
    // Use your existing BAR2-reading implementation here.
    if (rtl8723de_read_bar2(&g_rtl8723de.pci) != 0)
    {
        log_error("RTL8723DE", "BAR2 detection failed");
        goto error;
    }
    g_rtl8723de_diag.bar2_valid = 1;

    g_rtl8723de_diag.mmio_phys = g_rtl8723de.mmio_phys;
    g_rtl8723de_diag.mmio_size = g_rtl8723de.mmio_size;

    // 3. Enable PCI memory space and bus mastering.
    // Use your existing PCI command-register implementation here.
    if (rtl8723de_enable_pci_device() != 0)
    {
        log_error("RTL8723DE", "Failed to enable PCI device");
        goto error;
    }
    g_rtl8723de_diag.pci_enabled = 1;

    // 4. Map BAR2 into kernel virtual address space.
    if (rtl8723de_map_mmio() != 0)
    {
        log_error("RTL8723DE", "MMIO mapping failed");
        goto error;
    }

    rtl8723de_wake_to_d0();
    rtl8723de_probe_registers();

    rtl8723de_hw_bringup();

    g_rtl8723de_diag.mmio_mapped = 1;
    g_rtl8723de_diag.mmio_virt = g_rtl8723de.mmio_base;

    rtl8723de_set_error("None");

    // 5. Device detected and MMIO accessible.
    g_rtl8723de.state = RTL_WIFI_DETECTED;
    g_rtl8723de.initialized = 1;

    log_info("RTL8723DE", "Device initialization completed");

    return 0;

error:
    g_rtl8723de.state = RTL_WIFI_ERROR;
    g_rtl8723de.initialized = 0;
    return -1;
}

/*
 * Start Wi-Fi scan.
 *
 * TEMPORARY STUB:
 * Hardware scanning is not implemented yet.
 *
 * Future implementation:
 * 1. Configure RTL8723DE hardware.
 * 2. Load firmware.
 * 3. Configure DMA rings.
 * 4. Send firmware scan command.
 * 5. Receive beacon/probe-response frames.
 * 6. Parse frames and update network cache.
 */
int rtl8723de_scan(void)
{
    if (!g_rtl8723de.initialized)
    {
        log_error(
            "RTL8723DE",
            "Cannot scan: device is not initialized"
        );

        return -1;
    }

    log_error(
        "RTL8723DE",
        "Hardware scanning is not implemented"
    );

    /*
     * Do not return old or fabricated scan results.
     */
    rtl8723de_update_network_cache(NULL, 0);

    return -1;
}


/*
 * Connect to a Wi-Fi network.
 *
 * TEMPORARY STUB:
 * Authentication, association and WPA handshake
 * are not implemented.
 */
int rtl8723de_connect(
    const char *ssid,
    const char *password)
{
    if (!ssid || !password)
        return -1;

    if (!g_rtl8723de.initialized)
    {
        log_error(
            "RTL8723DE",
            "Cannot connect: device is not initialized"
        );

        return -1;
    }

    log_error(
        "RTL8723DE",
        "Wi-Fi connection is not implemented"
    );

    return -1;
}


/*
 * Disconnect from the current Wi-Fi network.
 *
 * TEMPORARY STUB.
 */
int rtl8723de_disconnect(void)
{
    if (!g_rtl8723de.initialized)
        return -1;

    log_error(
        "RTL8723DE",
        "Wi-Fi disconnection is not implemented"
    );

    return -1;
}



/*
 * Return current driver state.
 *
 * This reports the initialization state, not
 * whether a Wi-Fi connection is established.
 */
int rtl8723de_get_state(void)
{
    return (int)g_rtl8723de.state;
}

static const wifi_driver_ops_t rtl8723de_ops =
{
    .init          = rtl8723de_init,
    .scan          = rtl8723de_scan,
    .connect       = rtl8723de_connect,
    .disconnect    = rtl8723de_disconnect,
    .get_networks  = rtl8723de_get_networks,
    .get_state     = rtl8723de_get_state
};

const wifi_driver_ops_t *rtl8723de_get_ops(void)
{
    return &rtl8723de_ops;
}

int rtl8723de_get_networks(
    wifi_network_t *networks,
    int max_networks)
{
    if (!networks || max_networks <= 0)
        return -1;

    int count = g_rtl8723de_network_count;

    if (count > max_networks)
        count = max_networks;

    if (count > 0)
    {
        memcpy(
            networks,
            g_rtl8723de_networks,
            count * sizeof(wifi_network_t)
        );
    }

    return count;
}

int rtl8723de_map_mmio(void)
{
    if (!kernel_pml4_virt)
    {
        log_critical("RTL8723DE", "Kernel page table not initialized");
        return -1;
    }

    if (!g_rtl8723de.mmio_phys || !g_rtl8723de.mmio_size)
    {
        log_critical("RTL8723DE", "Invalid BAR2 information");
        return -1;
    }

    g_rtl8723de.mmio_base = (uintptr_t)RTL8723DE_MMIO_BASE;

    if (paging_map_mmio(
            kernel_pml4_virt,
            g_rtl8723de.mmio_base,
            g_rtl8723de.mmio_phys,
            g_rtl8723de.mmio_size,
            0) != 0)
    {
        log_critical("RTL8723DE", "BAR2 MMIO mapping failed");
        g_rtl8723de.mmio_base = 0;
        return -1;
    }

    log_info("RTL8723DE",
             "MMIO mapped: physical=0x%llx virtual=0x%llx size=0x%llx",
             (unsigned long long)g_rtl8723de.mmio_phys,
             (unsigned long long)g_rtl8723de.mmio_base,
             (unsigned long long)g_rtl8723de.mmio_size);

    return 0;
}

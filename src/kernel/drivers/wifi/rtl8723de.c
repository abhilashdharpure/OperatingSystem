#include "rtl8723de.h"
#include "wifi_driver.h"

#include "debug.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/xhci.h"
#include <stdint.h>
#include <string.h>
#include "paging.h"

#define RTL_VENDOR_ID 0x10EC
#define RTL_DEVICE_ID 0xD723

static rtl8723de_device_t g_rtl8723de;

static rtl8723de_diag_t g_rtl8723de_diag;

extern uint64_t *kernel_pml4_virt;
extern pci_dev_t g_pci[64];
extern int g_npci;

#define PCI_BAR2_OFFSET      0x18
#define PCI_BAR3_OFFSET      0x1C

#define RTL8723DE_MMIO_SIZE  (64 * 1024)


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

static int rtl8723de_connect(const char *ssid, const char *password);
static int rtl8723de_disconnect(void);
static int rtl8723de_get_networks(
    wifi_network_t *networks,
    int max_networks);
static int rtl8723de_get_state(void);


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

// void rtl8723de_pci_debug(void)
// {
//     pci_dev_t dev;

//     log_info("RTL8723DE", "Searching PCI devices...");

//     if (pci_find(RTL8723DE_VENDOR_ID,
//                  RTL8723DE_DEVICE_ID,
//                  &dev) != 0)
//     {
//         log_error("RTL8723DE",
//                   "RTL8723DE not present in PCI enumeration");

//         return;
//     }

//     uint32_t id = pci_read32(
//         dev.bus, dev.dev, dev.fn, 0x00);

//     uint32_t class_code = pci_read32(
//         dev.bus, dev.dev, dev.fn, 0x08);

//     uint32_t bar0 = pci_read32(
//         dev.bus, dev.dev, dev.fn, 0x10);

//     uint32_t bar2 = pci_read32(
//         dev.bus, dev.dev, dev.fn, 0x18);

//     uint32_t bar3 = pci_read32(
//         dev.bus, dev.dev, dev.fn, 0x1C);

//     log_info("RTL8723DE",
//              "PCI location: %02x:%02x.%x",
//              dev.bus, dev.dev, dev.fn);

//     log_info("RTL8723DE", "PCI ID = 0x%08x", id);
//     log_info("RTL8723DE", "CLASS = 0x%08x", class_code);
//     log_info("RTL8723DE", "BAR0 = 0x%08x", bar0);
//     log_info("RTL8723DE", "BAR2 = 0x%08x", bar2);
//     log_info("RTL8723DE", "BAR3 = 0x%08x", bar3);
// }

static int rtl8723de_enable_pci_device(void)
{
    pci_dev_t *dev = &g_rtl8723de.pci;

    uint32_t command_status =
        pci_read32(dev->bus, dev->dev, dev->fn, 0x04);

    uint16_t command = (uint16_t)command_status;

    // Enable:
    // Bit 0: I/O Space
    // Bit 1: Memory Space
    // Bit 2: Bus Master
    command |= (1U << 0);
    command |= (1U << 1);
    command |= (1U << 2);

    // Write only the lower 16 bits.
    // Avoid writing back the upper status register bits,
    // some of which are write-one-to-clear.
    pci_write32(
        dev->bus,
        dev->dev,
        dev->fn,
        0x04,
        (uint32_t)command);

    uint32_t verify =
        pci_read32(dev->bus, dev->dev, dev->fn, 0x04);

    if (((uint16_t)verify & 0x07) != 0x07)
    {
        log_error("RTL8723DE",
                  "Failed to enable PCI command bits: 0x%x",
                  (unsigned)(uint16_t)verify);
        return -1;
    }

    log_info("RTL8723DE",
             "PCI enabled: command=0x%x",
             (unsigned)(uint16_t)verify);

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

int rtl8723de_init(void)
{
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

int rtl8723de_scan(void)
{
    log_error("RTL8723DE",
              "Wi-Fi scanning is not implemented yet");

    return -1;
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

static int rtl8723de_connect(const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    return -1; // Not implemented
}

static int rtl8723de_disconnect(void)
{
    return -1; // Not implemented
}

static int rtl8723de_get_networks(
    wifi_network_t *networks,
    int max_networks)
{
    (void)networks;
    (void)max_networks;
    return -1; // Not implemented
}

static int rtl8723de_get_state(void)
{
    return -1; // Not implemented
}

#define RTL8723DE_MMIO_BASE 0xFFFFC00000000000ULL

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


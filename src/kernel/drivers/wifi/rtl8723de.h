#pragma once

#include <stdint.h>
#include <string.h>
#include "arch/x86_64/pci.h"
#include "wifi_driver.h"

#define RTL8723DE_VENDOR_ID 0x10EC
#define RTL8723DE_DEVICE_ID 0xD723


#define RTL8723DE_MMIO_BASE  0xFFFFFFFFDA000000ULL
#define RTL8723DE_MMIO_SIZE  0x10000ULL

#define RTL_REG8(dev, offset) \
    (*(volatile uint8_t *)((uintptr_t)(dev)->mmio_base + (offset)))

#define RTL_REG16(dev, offset) \
    (*(volatile uint16_t *)((uintptr_t)(dev)->mmio_base + (offset)))

#define RTL_REG32(dev, offset) \
    (*(volatile uint32_t *)((uintptr_t)(dev)->mmio_base + (offset)))

const wifi_driver_ops_t *rtl8723de_get_ops(void);

typedef enum
{
    RTL_WIFI_OFFLINE = 0,
    RTL_WIFI_DETECTED,
    RTL_WIFI_INITIALIZING,
    RTL_WIFI_FIRMWARE_READY,
    RTL_WIFI_READY,
    RTL_WIFI_ERROR
} rtl_wifi_state_t;

typedef struct
{
    pci_dev_t pci;

    uintptr_t mmio_base;
    uint64_t mmio_phys;
    size_t mmio_size;

    uint8_t mac_address[6];

    rtl_wifi_state_t state;

    int initialized;
    int firmware_loaded;
    int radio_enabled;

} rtl8723de_device_t;


void pci_debug_root(void);
// void rtl8723de_pci_debug(void);
int rtl8723de_init(void);
int rtl8723de_radio_on(void);
int rtl8723de_scan(void);

int rtl8723de_connect(const char *ssid, const char *password);
int rtl8723de_disconnect(void);
int rtl8723de_get_networks(
    wifi_network_t *networks,
    int max_networks);
int rtl8723de_get_state(void);
int rtl8723de_mac_power_on(int skip_ldo);
void rtl8723de_read_link(uint32_t *out);
void rtl8723de_disable_aspm(void);
int rtl8723de_fw_download(void);
int rtl8723de_efuse_read(void);
int rtl8723de_pcie_phy_cfg(void);
int rtl8723de_phy_tables_load(void);
int rtl8723de_mac_init(void);
int rtl8723de_phy_post(void);
int rtl8723de_rx_init(void);
void rtl8723de_rx_poll(void);
void rtl8723de_set_bus_master(int on);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);
int rtl8723de_rx_rings_init(void);
int rtl8723de_rx_filter_enable(void);
void rtl8723de_rx_enable_poll(int mode);
int wifi_peek_level(void);
int rtl8723de_rx_mode(void);
void rtl8723de_rx_peek(int level);
int rtl8723de_phy_post2(void);
void rtl8723de_lck(void);
void rtl8723de_set_channel(uint8_t ch);
void rtl8723de_scan_sweep(void);
int   rtl8723de_tx_init(void);
int   rtl8723de_tx_mgmt(const uint8_t *frame, size_t len, int rate);
int   rtl8723de_probe_ap(const uint8_t *ssid, size_t sl, uint8_t ch);
void *rtl8723de_dma_page(uint64_t *pa);
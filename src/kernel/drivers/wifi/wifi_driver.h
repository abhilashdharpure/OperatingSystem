//wifi_driver.h
#pragma once

#include <stdint.h>
#include <string.h>
#include "wifi.h"


typedef enum
{
    WIFI_STATE_NOT_PRESENT = 0,
    WIFI_STATE_DETECTED,
    WIFI_STATE_INITIALIZING,
    WIFI_STATE_READY,
    WIFI_STATE_SCANNING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_ERROR
} wifi_state_t;

typedef struct
{
    int (*init)(void);
    int (*scan)(void);

    int (*connect)(const char *ssid, const char *password);
    int (*disconnect)(void);

    int (*get_networks)(wifi_network_t *networks,
                        int max_networks);

    int (*get_state)(void);

} wifi_driver_ops_t;

int wifi_scan(void);

int wifi_publish_network(const wifi_network_t *network);


typedef struct
{
    int pci_found;
    int bar2_valid;
    int pci_enabled;
    int mmio_mapped;

    uint32_t pci_id;
    uint32_t pci_class;

    uint32_t bar0;
    uint32_t bar2;
    uint32_t bar3;

    uint8_t bus;
    uint8_t device;
    uint8_t function;

    uint64_t mmio_phys;
    uintptr_t mmio_virt;
    size_t mmio_size;

    char error[128];

} rtl8723de_diag_t;

int rtl8723de_get_diagnostics(rtl8723de_diag_t *out);
//wifi.h

#pragma once
#include <stdint.h>

#define WIFI_MAX_NETWORKS 64
#define WIFI_MAX_SSID_LEN 32
#define WIFI_SSID_MAX_LEN 32


typedef enum
{
    WIFI_SECURITY_OPEN = 0,
    WIFI_SECURITY_WEP,
    WIFI_SECURITY_WPA,
    WIFI_SECURITY_WPA2,
    WIFI_SECURITY_WPA3
} wifi_security_t;

typedef struct
{
    char ssid[WIFI_SSID_MAX_LEN + 1];
    uint8_t ssid_len;

    uint8_t bssid[6];

    int8_t signal;

    uint8_t channel;

    wifi_security_t security;

} wifi_network_t;


typedef struct
{
    int (*init)(void);

    int (*scan)(void);

    int (*get_networks)(
        wifi_network_t *networks,
        int max_networks
    );

} wifi_driver_t;

int wifi_init(void);

int wifi_scan(void);

int wifi_get_networks(
    wifi_network_t *networks,
    int max_networks
);
int wifi_refresh_networks(void);
int wifi_get_network_count(void);
int wifi_get_network(int index, wifi_network_t *out);
int wifi_is_ready(void);
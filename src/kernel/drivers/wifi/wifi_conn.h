#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t security;          /* WIFI_SECURITY_* */
    uint8_t ssid_len;
    char    ssid[33];
    char    pass[64];
} wifi_conn_req_t;

int    wifi_conn_connect(const wifi_conn_req_t *r);
void   wifi_conn_disconnect(void);
int    wifi_conn_busy(void);                         /* connecting or connected: the scan sweep must not retune the radio */
size_t wifi_conn_text(char *buf, size_t cap);        /* CONN_STATE / CONN_SSID / CONN_TEXT lines for /proc/net/wifi_conn */
void wifi_conn_service(void);
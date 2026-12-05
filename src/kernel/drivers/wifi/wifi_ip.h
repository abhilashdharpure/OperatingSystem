#pragma once
#include <stdint.h>

typedef struct {
    int code;                 /* 0 ok, -1 no DHCP offer, -2 no DHCP ack, -3 gateway ARP failed, -4 ping unanswered */
    uint8_t ip[4], mask[4], gw[4], dns[4];
    int discovers, ping_ms;
} wifi_ip_result_t;

int wifi_ip_run(wifi_ip_result_t *r);
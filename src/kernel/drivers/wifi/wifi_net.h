#pragma once
#include <stdint.h>
#include <stddef.h>

typedef void (*wifi_eth_rx_fn)(const uint8_t *src, uint16_t ethertype, const uint8_t *payload, int len);

void wifi_net_up(const uint8_t bssid[6], const uint8_t tk[16]);
void wifi_net_down(void);
void wifi_net_set_rx(wifi_eth_rx_fn fn);
int  wifi_net_send(const uint8_t dst[6], uint16_t ethertype, const uint8_t *payload, int len);   /* 0 ok */
void wifi_net_rx(const uint8_t *frame, int len);       /* from the receive hook */
void wifi_net_poll(int ms);                            /* run the receive ring for ms milliseconds */
const uint8_t *wifi_net_mac(void);
void wifi_net_stats(int *tx, int *rx_ok, int *rx_bad, int *group);
void wifi_net_beacon(const uint8_t *frame, int len);   /* beacon from the receive hook */
int  wifi_net_service(void);                           /* poll once; returns 0 when the link is lost */
void wifi_net_set_group(const uint8_t *kck, const uint8_t *kek, const uint8_t *gtk, int idx, int gl);
const uint8_t *wifi_net_last_dst(void);
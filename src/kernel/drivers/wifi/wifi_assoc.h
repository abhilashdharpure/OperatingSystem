#pragma once
#include <stdint.h>

typedef struct { int code; int status; int aid; int tries; } wifi_assoc_result_t;
/* code: 0 ok, -1 no tx, -2 auth timeout, -3 auth refused, -4 assoc timeout, -5 assoc refused, -6 deauth */

int  wifi_assoc_run(const uint8_t bssid[6], const uint8_t *ssid, int ssid_len, wifi_assoc_result_t *res);
void wifi_assoc_rx(const uint8_t *f, int len);          /* called from rx_process */
const uint8_t *wifi_assoc_rsn_ie(int *len);             /* reused later in EAPOL message 2 */
void wifi_assoc_stats(int *a, int *d, int *r);
void wifi_assoc_leave(void);        /* send a deauthentication frame, then release the chip */
void wifi_assoc_release(void);      /* clear the BSSID and link state in the chip */
int  wifi_assoc_link_lost(void);    /* a deauth or disassoc arrived after association */
void wifi_assoc_arm_link(void);
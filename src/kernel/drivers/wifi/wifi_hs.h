#pragma once
#include <stdint.h>

typedef struct {
    int code;          /* 0 ok, -1 no msg1, -2 sent msg2 but no msg3, -3 msg3 MIC bad, -4 tx failed, -5 msg3 invalid */
    int msg1_seen, msg2_sent, msg3_seen;
    uint8_t tk[16];    /* temporal key, for CCMP (P4) */
    uint8_t kck[16], kek[16], gtk[32]; int gtk_idx, has_gtk, gtk_len;
} wifi_hs_result_t;

void wifi_hs_arm(const uint8_t bssid[6]);                 /* call before association */
void wifi_hs_rx_data(const uint8_t *f, int len);          /* from rx_process */
int  wifi_hs_run(const uint8_t pmk[32], wifi_hs_result_t *r);
void wifi_hs_stats(int *data, int *to_us, int *from_ap);
int wifi_hs_find_gtk(const uint8_t *kd, int kl, uint8_t gtk[32], int *idx);
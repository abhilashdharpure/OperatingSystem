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

    int alive;
    uint32_t reg[6];
    char error[128];
    uint32_t pmcsr;

    uint32_t cfg1;
    uint8_t  cut;
    uint8_t  cr_pre, cr_off, cr_on;        /* REG_CR after pre-config / off-flow / on-flow */
    uint16_t cr_final;                     /* 16-bit REG_CR at the end */
    uint16_t exec_off, skip_off, exec_on, skip_on;   /* commands run and skipped by the masks */
    uint32_t reg_after[7];                 /* 0x00, 0x04, 0x08, 0x1C, 0x80, 0xF0, 0x100 after the sequence */
    uint32_t delay_test_ms;                /* 10 x udelay(1000) measured with the PIT: should be 10 */
    int      stage;                 /* 1 pre-config, 2 power-off flow, 3 power-on flow, 4 init, 5 done */
    int      pwr_rc;                /* 0 ok, -1 a poll timed out, -2 tables not linked */
    uint16_t poll_fail_offset;
    uint8_t  poll_fail_value;
    struct { uint16_t off; uint8_t want, got; } wr_bad[8];   /* first 8 on-flow writes that did not stick */
    uint8_t  wr_bad_n;
    uint16_t wr_total;
    uint16_t poll_calls, poll_instant;                       /* polls, and how many were already true on the first read */
    uint8_t  on_attempts;
    uint32_t reg04[5];                                       /* 32-bit reg 0x04: after pre-config, after off-flow, after each on attempt */
    uint32_t link_before, link_after;                        /* PCIe link control (low 16) | link status (high 16) */
    uint8_t cr_att[3];
    uint8_t rsv_before_unlock, rsv_after_unlock;
    int      fw_rc;                  /* 0 running, -1 no file, -2 checksum report missing, -3 not ready, -4 too big */
    uint32_t fw_len, fw_hdr_sig, fw_ver;
    uint8_t  fw_pages, fw_dl_ready;
    uint32_t fw_ctrl_before, fw_ctrl_after;
    int      efuse_rc;                                      /* 0 ok, -1 read timeout, -2 inconsistent map */
    uint16_t efuse_rtl_id, efuse_vid, efuse_did, efuse_used;
    uint8_t  mac[6];
    uint8_t xtal_cap, thermal_meter, efuse_afe;
    uint8_t phy_para_written, phy_para_failed;
    uint32_t tbl_tiles[4], tbl_conds[4], tbl_writes[4];     /* 0 MAC, 1 BB, 2 AGC, 3 RF */
    uint32_t bb_ok, bb_bad, bb_bad_addr, bb_bad_got, bb_bad_want;
    uint8_t  phy_loaded;
    uint16_t bb_bad_addrs[4];
    int      mac_rc, llt_rc, rx_rc, rx_ready;
    uint8_t  phy_post;
    uint16_t cr_after_mac;
    uint32_t rcr_after_mac, rcr_rb, rxflt_rb;
    uint32_t rx_frames, rx_c2h, rx_crc, rx_bad_len, rx_mgmt, rx_beacon, rx_nets, rx_tag_bad;
    uint32_t rx_raw_idx, rx_hw_idx, rx_rp, rx_first_w0;
    uint8_t  rx_first[24], rx_first_n;
    uint8_t stage_limit, bringup_done;
    uint32_t rx_polls, rx_hw_oob;
    uint16_t rx_bd0_pkt;
    uint8_t  rx_buf0[32];
    uint8_t  peek_level;
    uint32_t rx_bd0_dma, rx_pa_skipped;
    uint64_t rx_bd_pa, rx_buf_pa_min, rx_buf_pa_max;
    uint32_t rx_type_cnt[4];       /* 802.11 frame type of accepted frames: 0 management, 1 control, 2 data */
    uint32_t rx_sub_cnt[16];       /* management subtypes: 4 probe request, 5 probe response, 8 beacon, 11 auth, 13 action */
    uint8_t  rx_pl[32];  uint16_t rx_pl_len;  uint8_t rx_pl_n;
    int8_t   rx_last_rssi;  uint8_t rx_last_rate;
    uint8_t lck_done, channel; uint8_t efuse_rf[24];
    uint32_t rcr_live;
    uint8_t  rx_phy[8], rx_phy_n;
    uint8_t  ef_c1, ef_c3, ef_c9, ef_ca;
    uint16_t ant_sel;
    uint32_t ch_frames[16], sweeps;
    int32_t  rssi_sum;  uint32_t rssi_n;  int8_t rssi_max;
    uint8_t  tx_ready;
    uint16_t tx_wp;
    uint32_t tx_sent, tx_full, tx_idx_raw, rx_to_us;
    uint8_t  tx_desc[40];
    uint32_t rx_offchan;
} rtl8723de_diag_t;

int rtl8723de_get_diagnostics(rtl8723de_diag_t *out);
#pragma once
#include <stdint.h>
typedef uint8_t u8;  typedef int8_t s8;  typedef uint16_t u16;
typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#ifndef BIT
#define BIT(n) (1u << (n))
#endif

#define GENMASK(h, l) (((~0u) << (l)) & (~0u >> (31 - (h))))

enum rtw_rf_path { RF_PATH_A = 0, RF_PATH_B, RF_PATH_C, RF_PATH_D, RF_PATH_MAX };

struct rtw_table {
    const void *data;
    const u32   size;                                           /* number of 32-bit words */
    void (*parse)(const struct rtw_table *tbl);
    void (*do_cfg)(const struct rtw_table *tbl, u32 addr, u32 data);
    enum rtw_rf_path rf_path;
};

struct rtw_phy_pg_cfg_pair { u32 band, rf_path, tx_num, addr, bitmask, data; };
struct rtw_txpwr_lmt_cfg_pair { u8 regd, band, bw, rs, ch; s8 txpwr_lmt; };   /* verify with the grep below */

void rtw_parse_tbl_phy_cond(const struct rtw_table *tbl);
void rtw_phy_cfg_mac(const struct rtw_table *tbl, u32 addr, u32 data);
void rtw_phy_cfg_agc(const struct rtw_table *tbl, u32 addr, u32 data);
void rtw_phy_cfg_bb (const struct rtw_table *tbl, u32 addr, u32 data);
void rtw_phy_cfg_rf (const struct rtw_table *tbl, u32 addr, u32 data);

#define RTW_DECL_TABLE_PHY_COND_CORE(name, cfg, path)  \
    const struct rtw_table name ## _tbl = { .data = name, .size = ARRAY_SIZE(name), \
        .parse = rtw_parse_tbl_phy_cond, .do_cfg = cfg, .rf_path = path }
#define RTW_DECL_TABLE_PHY_COND(name, cfg)  RTW_DECL_TABLE_PHY_COND_CORE(name, cfg, RF_PATH_A)
#define RTW_DECL_TABLE_RF_RADIO(name, path) RTW_DECL_TABLE_PHY_COND_CORE(name, rtw_phy_cfg_rf, RF_PATH_ ## path)
#define RTW_DECL_TABLE_BB_PG(name)     const struct rtw_table name ## _tbl = { .data = name, .size = ARRAY_SIZE(name) }
#define RTW_DECL_TABLE_TXPWR_LMT(name) const struct rtw_table name ## _tbl = { .data = name, .size = ARRAY_SIZE(name) }
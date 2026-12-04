#include <stdint.h>
#include <string.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"
#include "rtw_compat.h"
#include "phy_table_walk.h"
#include "rtw8723d_table.h"
#include "rtw_consts.h"

extern void udelay(uint32_t us);
extern void msleep(uint32_t ms);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

#ifndef REG_SYS_FUNC_EN
#define REG_SYS_FUNC_EN   0x0002
#endif
#define PHY_FEN_EN_25_1   BIT(13)
#define PHY_FEN_BB_GLB    BIT(1)
#define PHY_FEN_BB_RSTB   BIT(0)
#define REG_RF_CTRL       0x001F
#define REG_AFE_CTRL1     0x0024
#define RF_SIPI_A         0x0840

#define BB_SEL_BTG 0x0948                         /* confirm with: grep -n "define REG_BB_SEL_BTG" reg.h rtw8723x.h */

static struct phy_drv_cond   g_cond;
static struct phy_walk_stats g_stats;

/* the four table writers (same behaviour as rtw88's rtw_phy_cfg_*) */
void rtw_phy_cfg_mac(const struct rtw_table *t, u32 a, u32 d) { (void)t; rtl_w8(a, (uint8_t)d); }
void rtw_phy_cfg_agc(const struct rtw_table *t, u32 a, u32 d) { (void)t; rtl_w32(a, d); }
void rtl8723de_rx_poll(void);

void rtw_phy_cfg_bb(const struct rtw_table *t, u32 a, u32 d)
{
    (void)t;
    switch (a) {
    case 0xFE: msleep(50); break;
    case 0xFD: msleep(5);  break;
    case 0xFC: msleep(1);  break;
    case 0xFB: udelay(50); break;
    case 0xFA: udelay(5);  break;
    case 0xF9: udelay(1);  break;
    default:   rtl_w32(a, d); break;
    }
}

void rtw_phy_cfg_rf(const struct rtw_table *t, u32 a, u32 d)
{
    (void)t;
    if (a == 0xFFE)      msleep(50);
    else if (a == 0xFE)  udelay(100);
    else {
        rtl_w32(RF_SIPI_A, ((((a & 0xFF) << 20) | (d & 0xFFFFF)) & 0x0FFFFFFF));   /* path A only */
        udelay(13);
        udelay(1);
    }
}

static void thunk(void *ctx, uint32_t a, uint32_t d)
{
    const struct rtw_table *t = ctx;
    t->do_cfg(t, a, d);
}

void rtw_parse_tbl_phy_cond(const struct rtw_table *t)
{
    phy_table_walk((const uint32_t *)t->data, t->size, &g_cond, thunk, (void *)t, &g_stats);
}

/* verification: the baseband registers (0x800..0xFFF, 32 bit) should read back what the table last wrote */
#define BB_BASE  0x800u
#define BB_SLOTS 0x400u
static uint32_t bb_final[BB_SLOTS];
static uint8_t  bb_set[BB_SLOTS];

static void mask_w32(uint32_t reg, uint32_t mask, uint32_t val)
{
    uint32_t sh = (uint32_t)__builtin_ctz(mask);
    rtl_w32(reg, (rtl_r32(reg) & ~mask) | ((val << sh) & mask));
}

int rtl8723de_phy_post(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    rtl_w8(REG_HIQ_NO_LMT_EN, (uint8_t)(rtl_r8(REG_HIQ_NO_LMT_EN) | BIT_HIQ_NO_LMT_EN_ROOT));
    rtl_w16(REG_AFE_CTRL_4, (uint16_t)(rtl_r16(REG_AFE_CTRL_4) | BIT_CK320M_AFE_EN | BIT_EN_SYN));
    uint32_t x = d->xtal_cap & 0x3F;                                  /* crystal calibration from the eFuse */
    mask_w32(REG_AFE_CTRL3, BIT_MASK_XTAL, x | (x << 6));
    rtl_w32(REG_FPGA0_RFMOD, rtl_r32(REG_FPGA0_RFMOD) | BIT_CCKEN | BIT_OFDMEN);
    rtl_w16(REG_TXDMA_OFFSET_CHK, (uint16_t)(rtl_r16(REG_TXDMA_OFFSET_CHK) | BIT_DROP_DATA_EN));
    mask_w32(REG_OFDM0_XAAGC1, MASKBYTE0, 0x50);                      /* initial gain: Linux writes 0x50 then 0x20 */
    mask_w32(REG_OFDM0_XAAGC1, MASKBYTE0, 0x20);
    d->phy_post = 1;
    return 0;
}

static void bb_collect(void *ctx, uint32_t a, uint32_t d)
{
    (void)ctx;
    if (a < BB_BASE || a >= BB_BASE + BB_SLOTS * 4 || (a & 3) || a == 0x840 || a == 0x844 || a == 0xC78) return;
    bb_final[(a - BB_BASE) >> 2] = d;
    bb_set[(a - BB_BASE) >> 2] = 1;
}

static void bb_verify(rtl8723de_diag_t *d)
{
    struct phy_walk_stats st = {0};
    memset(bb_set, 0, sizeof bb_set);
    phy_table_walk((const uint32_t *)rtw8723d_bb_tbl.data, rtw8723d_bb_tbl.size, &g_cond, bb_collect, 0, &st);
    d->bb_ok = d->bb_bad = 0;
    for (uint32_t i = 0; i < BB_SLOTS; i++) {
        if (!bb_set[i]) continue;
        uint32_t got = rtl_r32(BB_BASE + i * 4);
        if (got == bb_final[i]) { d->bb_ok++; continue; }
        if (d->bb_bad < 4) d->bb_bad_addrs[d->bb_bad] = (uint16_t)(BB_BASE + i * 4);
        d->bb_bad++;
    }
}

int rtl8723de_phy_tables_load(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    g_cond.cut  = d->cut ? d->cut : 15;
    g_cond.pkg  = 15;
    g_cond.intf = 1;                                    /* INTF_PCIE */
    g_cond.rfe  = 0;                                    /* Linux forces rfe_option = 0 for this chip */

    /* power up the BB and RF blocks first, as rtw8723d_phy_set_param does */
    rtl_w16(REG_SYS_FUNC_EN, (uint16_t)(rtl_r16(REG_SYS_FUNC_EN) | PHY_FEN_EN_25_1 | PHY_FEN_BB_GLB | PHY_FEN_BB_RSTB));
    rtl_w8(REG_RF_CTRL, (uint8_t)(rtl_r8(REG_RF_CTRL) | 0x07));                  /* RF_EN | RF_RSTB | RF_SDM_RSTB */
    rtl_w8(REG_AFE_CTRL1 + 1, 0x80);

    static const struct rtw_table *const order[4] =        /* Linux's order: MAC, BB, AGC, RF path A */
        { &rtw8723d_mac_tbl, &rtw8723d_bb_tbl, &rtw8723d_agc_tbl, &rtw8723d_rf_a_tbl };
    for (int i = 0; i < 4; i++) {
        memset(&g_stats, 0, sizeof g_stats);
        order[i]->parse(order[i]);
        d->tbl_tiles[i] = g_stats.tiles; d->tbl_conds[i] = g_stats.conds; d->tbl_writes[i] = g_stats.writes;
    }
    bb_verify(d);
    d->phy_loaded = 1;
    log_info("RTL8723DE", "tables: mac=%u bb=%u agc=%u rf=%u writes; bb readback ok=%u bad=%u",
             d->tbl_writes[0], d->tbl_writes[1], d->tbl_writes[2], d->tbl_writes[3], d->bb_ok, d->bb_bad);
    return d->bb_bad ? -1 : 0;
}

int rtl8723de_phy_post2(void)        /* MAC timing block and antenna select: the tail of rtw8723d_phy_set_param */
{
    rtl_w8 (REG_SLOT, WLAN_SLOT_TIME);
    rtl_w8 (REG_FWHW_TXQ_CTRL + 1, WLAN_TXQ_RPT_EN);
    rtl_w16(REG_RETRY_LIMIT, WLAN_RL_VAL);
    rtl_w32(REG_BAR_MODE_CTRL, WLAN_BAR_VAL);
    rtl_w8 (REG_ATIMWND, 0x2);
    rtl_w8 (REG_BCN_CTRL, BIT_DIS_TSF_UDT | BIT_EN_BCN_FUNCTION | BIT_EN_TXBCN_RPT);
    uint32_t v = rtl_r32(REG_TBTT_PROHIBIT);
    v &= ~BIT_MASK_TBTT_MASK; v |= WLAN_TBTT_TIME_STOP_BCN;
    rtl_w8 (REG_TBTT_PROHIBIT, (uint8_t)v);                    /* Linux writes only the low byte */
    rtl_w8 (REG_PIFS, WLAN_PIFS_VAL);
    rtl_w8 (REG_AGGR_BREAK_TIME, WLAN_AGG_BRK_TIME);
    rtl_w16(REG_NAV_PROT_LEN, WLAN_NAV_PROT_LEN);
    rtl_w16(REG_MAC_SPEC_SIFS, WLAN_SPEC_SIFS);
    rtl_w16(REG_SIFS, WLAN_SPEC_SIFS);
    rtl_w16(REG_SIFS + 2, WLAN_SPEC_SIFS);
    rtl_w8 (REG_SINGLE_AMPDU_CTRL, BIT_EN_SINGLE_APMDU);
    rtl_w8 (REG_RX_PKT_LIMIT, WLAN_RX_PKT_LIMIT);
    rtl_w8 (REG_MAX_AGGR_NUM, WLAN_MAX_AGG_NR);
    rtl_w8 (REG_AMPDU_MAX_TIME, WLAN_AMPDU_MAX_TIME);
    rtl_w8 (REG_LEDCFG2, WLAN_ANT_SEL);                        /* the antenna select */
    rtl_w32(REG_LTR_IDLE_LATENCY, WLAN_LTR_IDLE_LAT);
    rtl_w32(REG_LTR_ACTIVE_LATENCY, WLAN_LTR_ACT_LAT);
    rtl_w32(REG_LTR_CTRL_BASIC, WLAN_LTR_CTRL1);
    rtl_w32(REG_LTR_CTRL_BASIC + 4, WLAN_LTR_CTRL2);
    return 0;
}

static uint32_t rf18_shadow = 0x00401;               /* RF reg 0x18 after the table's own calibration: channel 1, LCK bit self-cleared */

static void rf_write(uint32_t addr, uint32_t data)   /* RF path A, as in rtw_phy_write_rf_reg_sipi for a full-mask write */
{
    rtl_w32(RF_SIPI_A, ((((addr & 0xFF) << 20) | (data & 0xFFFFF)) & 0x0FFFFFFF));
    udelay(13);
}

void rtl8723de_lck(void)                             /* LC calibration, rtw8723x_lck: fixed wait instead of polling (no RF read path yet) */
{
    uint8_t ctx = rtl_r8(REG_CTX);
    if (ctx & BIT_MASK_CTX_TYPE) rtl_w8(REG_CTX, (uint8_t)(ctx & ~BIT_MASK_CTX_TYPE));
    else                         rtl_w8(REG_TXPAUSE, 0xFF);

    rf_write(RF_CFGCH, rf18_shadow | BIT_LCK);       /* start */
    msleep(100);
    rf_write(RF_CFGCH, rf18_shadow & ~(uint32_t)BIT_LCK);      /* restore, with the trigger bit clear */

    if (ctx & BIT_MASK_CTX_TYPE) rtl_w8(REG_CTX, ctx);
    else                         rtl_w8(REG_TXPAUSE, 0x00);
    rtl8723de_diag_ptr()->lck_done = 1;
}

extern void rtl8723de_rx_set_channel_hint(uint8_t ch);

void rtl8723de_set_channel(uint8_t ch)               /* rtw8723d_set_channel for 20 MHz */
{
    static const struct { uint16_t reg; uint32_t val; } cck_dfir[3] = {      /* channels up to 13 */
        { 0xA24, 0x64B80C1C }, { 0xA28, 0x00008810 }, { 0xAAC, 0x01235667 } };
    if (ch < 1 || ch > 13) return;

    /* RF part */
    rf18_shadow = (rf18_shadow & ~(uint32_t)RFCFGCH_CHANNEL_MASK) | (ch & RFCFGCH_CHANNEL_MASK);
    rf18_shadow = (rf18_shadow & ~(uint32_t)RFCFGCH_BW_MASK) | RFCFGCH_BW_20M;
    rf_write(RF_CFGCH, rf18_shadow);

    /* MAC part (rtw_set_channel_mac, 20 MHz: no sub-channel) */
    rtl_w8(REG_DATA_SC, 0);
    rtl_w32(REG_WMAC_TRXPTCL_CTL, rtl_r32(REG_WMAC_TRXPTCL_CTL) & ~(uint32_t)BIT_RFMOD);

    /* baseband part */
    for (int i = 0; i < 3; i++) rtl_w32(cck_dfir[i].reg, cck_dfir[i].val);
    mask_w32(REG_FPGA0_RFMOD, BIT_MASK_RFMOD, 0);
    mask_w32(REG_FPGA1_RFMOD, BIT_MASK_RFMOD, 0);
    mask_w32(REG_BBRX_DFIR, BIT_RXBB_DFIR_EN, 1);
    mask_w32(REG_BBRX_DFIR, BIT_MASK_RXBB_DFIR, 0xA);

    rtl8723de_rx_set_channel_hint(ch);
    rtl8723de_diag_ptr()->channel = ch;
}


void rtl8723de_scan_sweep(void)                     /* passive scan of channels 1..13 */
{
    rtl8723de_diag_ptr()->sweeps++;
    for (uint8_t ch = 1; ch <= 13; ch++) {
        rtl8723de_set_channel(ch);
        msleep(3);                                    /* let the synthesizer settle */
        for (int i = 0; i < 24; i++) { rtl8723de_rx_poll(); msleep(5); }    /* about 125 ms */
    }
}


void rtl8723de_set_antenna_choice(int choice)     /* 0: derive from the eFuse like Linux, 1: 0x80, 2: 0x200, 3: 0x280, 4: 0x000 */
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint8_t bt = (d->ef_c3 == 0xFF) ? 0xBF : d->ef_c3;        /* Linux replaces 0xFF by "shared, main" */
    int share = bt & 1, aux = (bt & 0x40) != 0;
    uint16_t sel;
    switch (choice) {
    case 1:  sel = 0x80;  break;
    case 2:  sel = 0x200; break;
    case 3:  sel = 0x280; break;
    case 4:  sel = 0x000; break;
    default: sel = share ? (aux ? 0x80 : 0x200) : (aux ? 0x280 : 0x000); break;
    }
    rtl_w16(BB_SEL_BTG, sel);                                  /* low half only: the upper half (0x9900) stays */
    d->ant_sel = rtl_r16(BB_SEL_BTG);
}

void rtl8723de_rx_stats_reset(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    d->rssi_sum = 0; d->rssi_n = 0; d->rssi_max = -127;
    for (int i = 0; i < 16; i++) d->ch_frames[i] = 0;
}
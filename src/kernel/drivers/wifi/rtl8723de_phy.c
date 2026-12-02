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

static struct phy_drv_cond   g_cond;
static struct phy_walk_stats g_stats;

/* the four table writers (same behaviour as rtw88's rtw_phy_cfg_*) */
void rtw_phy_cfg_mac(const struct rtw_table *t, u32 a, u32 d) { (void)t; rtl_w8(a, (uint8_t)d); }
void rtw_phy_cfg_agc(const struct rtw_table *t, u32 a, u32 d) { (void)t; rtl_w32(a, d); }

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
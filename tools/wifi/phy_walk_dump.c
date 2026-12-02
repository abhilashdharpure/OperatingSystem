#include <stdio.h>
#include "rtw_compat.h"
#include "phy_table_walk.h"
#include "rtw8723d_table.h"

static const struct phy_drv_cond cond = { .cut = 3, .pkg = 15, .intf = 1, .rfe = 0 };
static uint32_t shown;

static void trace(uint32_t c, int m) { if (shown < 12) { shown++; printf("    cond %08x rfe=%x intf=%x pkg=%x cut=%x -> %s\n", c, PC_RFE(c), PC_INTF(c), PC_PKG(c), PC_CUT(c), m ? "match" : "no match"); } }
static uint32_t n;
static void cfg(void *ctx, uint32_t a, uint32_t d) { n++; if (n <= 5) printf("    write %03x = %08x\n", a, d); }

void rtw_parse_tbl_phy_cond(const struct rtw_table *t)
{
    struct phy_walk_stats st = {0};
    n = 0; shown = 0;
    phy_table_walk(t->data, t->size, &cond, cfg, 0, &st);
    printf("    tiles=%u conditions=%u writes=%u\n", st.tiles, st.conds, st.writes);
}
void rtw_phy_cfg_mac(const struct rtw_table *t, u32 a, u32 d) {}
void rtw_phy_cfg_agc(const struct rtw_table *t, u32 a, u32 d) {}
void rtw_phy_cfg_bb (const struct rtw_table *t, u32 a, u32 d) {}
void rtw_phy_cfg_rf (const struct rtw_table *t, u32 a, u32 d) {}

int main(void)
{
    phy_trace = trace;
    puts("MAC"); rtw8723d_mac_tbl.parse(&rtw8723d_macl);
    puts("BB");  rtw8723d_bb_tbl.parse(&rtw8723d_bb_tbl);
    puts("AGC"); rtw8723d_agc_tbl.parse(&rtw8723d_agc_tbl);
    puts("RF A"); rtw8723d_rf_a_tbl.parse(&rtw8723d_rf_a_tbl);
    return 0;
}
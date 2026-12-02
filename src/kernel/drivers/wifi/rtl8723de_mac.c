#include <stdint.h>
#include <stdbool.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"
#include "arch/x86_64/xhci.h"
#include "rtw_consts.h"

extern void udelay(uint32_t us);
extern void msleep(uint32_t ms);
extern uint64_t pit_get_ticks(void);
extern uint64_t pit_get_frequency(void);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);
const struct rtw_pwr_seq_cmd *const *rtl8723d_pwr_on_flow(void);
const struct rtw_pwr_seq_cmd *const *rtl8723d_pwr_off_flow(void);

#define PWR_POLL_COUNT 20000                     /* x 50 us = about 1 second */

static int g_trace;                                        /* 1 while the on-flow runs */

static void trace_write(rtl8723de_diag_t *d, uint16_t off, uint8_t mask, uint8_t want)
{
    uint8_t got = rtl_r8(off);
    d->wr_total++;
    if ((got & mask) != (want & mask) && d->wr_bad_n < 8) {
        d->wr_bad[d->wr_bad_n].off  = off;
        d->wr_bad[d->wr_bad_n].want = want;
        d->wr_bad[d->wr_bad_n].got  = got;
        d->wr_bad_n++;
    }
}

static int pwr_poll(const struct rtw_pwr_seq_cmd *c)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    d->poll_calls++;
    uint8_t want = c->value & c->mask;
    for (int pass = 0; pass < 2; pass++) {
        for (int n = 0; n < PWR_POLL_COUNT; n++) {
            if ((rtl_r8(c->offset) & c->mask) == want) 
            {
                if (pass == 0 && n == 0) 
                {
                    d->poll_instant++;
                }
                return 0; 
            }
            udelay(50);
        }
        if (pass == 0) {                         /* same PCIe retry as Linux's rtw_pwr_cmd_polling for the 8723D */
            uint8_t v = rtl_r8(REG_SYS_PW_CTRL);
            rtl_w8(REG_SYS_PW_CTRL, v & ~BIT_PFM_WOWL);
            rtl_w8(REG_SYS_PW_CTRL, v |  BIT_PFM_WOWL);
            rtl_w8(REG_SYS_PW_CTRL, v & ~BIT_PFM_WOWL);
            rtl_w8(REG_SYS_PW_CTRL, v |  BIT_PFM_WOWL);
        }
    }
    d->poll_fail_offset = c->offset;
    d->poll_fail_value  = rtl_r8(c->offset);
    log_error("RTL8723DE", "poll timeout: offset=%x mask=%x want=%x got=%x",
              c->offset, c->mask, want, d->poll_fail_value);
    return -1;
}

static int pwr_run_table(const struct rtw_pwr_seq_cmd *c, uint8_t cut_mask, int *exec, int *skip)
{
    for (; c->cmd != RTW_PWR_CMD_END; c++) {              /* END is tested first, as in Linux */
        if (!(c->cut_mask & cut_mask) || !(c->intf_mask & RTW_PWR_INTF_PCI_MSK)) { (*skip)++; continue; }
        (*exec)++;
        switch (c->cmd) {
        case RTW_PWR_CMD_WRITE: {
            uint8_t v  = rtl_r8(c->offset);
            uint8_t nv = (uint8_t)((v & ~c->mask) | (c->value & c->mask));
            rtl_w8(c->offset, nv);
            if (g_trace) trace_write(rtl8723de_diag_ptr(), c->offset, c->mask, nv);
            break; 
        }
        case RTW_PWR_CMD_POLLING:
            if (pwr_poll(c)) return -1;
            break;
        case RTW_PWR_CMD_DELAY:                           /* amount in 'offset', unit in 'value' */
            if (c->value == RTW_PWR_DELAY_US) udelay(c->offset); else msleep(c->offset);
            break;
        default:
            break;                                        /* READ: nothing to do */
        }
    }
    return 0;
}

static int pwr_run_flow(const struct rtw_pwr_seq_cmd *const *flow, uint8_t cut_mask,
                        uint16_t *exec_out, uint16_t *skip_out)
{
    int exec = 0, skip = 0, r = 0;
    for (; *flow && !r; flow++) r = pwr_run_table(*flow, cut_mask, &exec, &skip);
    *exec_out = (uint16_t)exec; *skip_out = (uint16_t)skip;
    return r;
}

static void reg_snapshot(rtl8723de_diag_t *d)
{
    static const uint16_t offs[7] = { 0x00, 0x04, 0x08, 0x1C, 0x80, 0xF0, 0x100 };
    for (int i = 0; i < 7; i++) d->reg_after[i] = rtl_r32(offs[i]);
}

static void pwr_pfm_toggle(void)
{
    uint8_t v = rtl_r8(REG_SYS_PW_CTRL);
    rtl_w8(REG_SYS_PW_CTRL, v & ~BIT_PFM_WOWL);
    rtl_w8(REG_SYS_PW_CTRL, v |  BIT_PFM_WOWL);
    rtl_w8(REG_SYS_PW_CTRL, v & ~BIT_PFM_WOWL);
    rtl_w8(REG_SYS_PW_CTRL, v |  BIT_PFM_WOWL);
}

int rtl8723de_mac_power_on(int skip_ldo)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    const struct rtw_pwr_seq_cmd *const *on  = rtl8723d_pwr_on_flow();
    const struct rtw_pwr_seq_cmd *const *off = rtl8723d_pwr_off_flow();
    if (!on || !off) { d->pwr_rc = -2; return -2; }

    uint64_t t0 = pit_get_ticks();                        /* are udelay/msleep honest? */
    for (int i = 0; i < 10; i++) udelay(1000);
    d->delay_test_ms = (uint32_t)((pit_get_ticks() - t0) * 1000 / pit_get_frequency());

    d->cfg1 = rtl_r32(REG_SYS_CFG1);
    d->cut  = (d->cfg1 >> 12) & 0xF;                      /* A = 0, B = 1, ... */
    uint8_t cut_mask = (uint8_t)(1u << (d->cut + 1));     /* cut_version_to_mask() */
    log_info("RTL8723DE", "cfg1=%x cut=%u mask=%x delay10ms=%u skip_ldo=%d",
             d->cfg1, d->cut, cut_mask, d->delay_test_ms, skip_ldo);

    d->stage = 1;
    rtl8723de_read_link(&d->link_before);                 /* see section 3 */
    rtl_w8(REG_RSV_CTRL, 0);
    if (!skip_ldo) rtl_w8(REG_LDO_SWR_CTRL, (d->cfg1 & BIT_LDO) ? LDO_SEL : SPS_SEL);
    d->cr_pre = rtl_r8(REG_CR);
    d->reg04[0] = rtl_r32(REG_SYS_PW_CTRL);

    if ((d->reg04[0] >> 8) & 1) {                          /* ONMAC trigger already pending: the chip is stuck */
        d->pwr_rc = -5;
        log_error("RTL8723DE", "power state machine stuck (reg04=%x): power-cycle the laptop", d->reg04[0]);
        return -5;
    }

    int rc = 0;
    if (d->cr_pre != 0xEA) {
        d->stage = 2;
        rc = pwr_run_flow(off, cut_mask, &d->exec_off, &d->skip_off);
        d->cr_off = rtl_r8(REG_CR);
        d->reg04[1] = rtl_r32(REG_SYS_PW_CTRL);
        if (rc) { d->pwr_rc = rc; return rc; }
        if (d->cr_off != 0xEA) { d->pwr_rc = -3; return -3; }
    }

    d->stage = 3;
    d->rsv_before_unlock = rtl_r8(REG_RSV_CTRL);          /* expect 0x0E: the off-flow locked it */
    g_trace = 1;
    for (int a = 1; a <= 3; a++) {
        d->on_attempts = (uint8_t)a;
        if (a == 2) pwr_pfm_toggle();                     /* fallbacks, only if the plain unlock is not enough */
        if (a == 3) msleep(100);
        rtl_w8(REG_RSV_CTRL, 0);                          /* unlock ISO/CLK/power registers again */
        if (!skip_ldo) rtl_w8(REG_LDO_SWR_CTRL, (d->cfg1 & BIT_LDO) ? LDO_SEL : SPS_SEL);
        d->rsv_after_unlock = rtl_r8(REG_RSV_CTRL);
        rc = pwr_run_flow(on, cut_mask, &d->exec_on, &d->skip_on);
        d->reg04[1 + a] = rtl_r32(REG_SYS_PW_CTRL);
        d->cr_att[a - 1] = rtl_r8(REG_CR);
        d->cr_on = d->cr_att[a - 1];
        if (rc || d->cr_on != 0xEA) break;
    }
    g_trace = 0;
    rtl8723de_read_link(&d->link_after);
    if (rc) { d->pwr_rc = rc; return rc; }

    d->stage = 4;                                         /* init system config */
    rtl_w8(REG_CR, 0xFF);               msleep(2);
    rtl_w8(REG_HWSEQ_CTRL, 0x7F);       msleep(2);
    rtl_w8(REG_SYS_CLK_CTRL, rtl_r8(REG_SYS_CLK_CTRL) | BIT_WAKEPAD_EN);
    rtl_w16(REG_GPIO_MUXCFG, (uint16_t)(rtl_r16(REG_GPIO_MUXCFG) & ~BIT_EN_SIC));
    rtl_w16(REG_CR, 0x02FF);

    d->cr_final = rtl_r16(REG_CR);
    reg_snapshot(d);
    d->stage = 5;
    d->pwr_rc = 0;
    log_info("RTL8723DE", "power-on: CR pre=%x off=%x on=%x final=%x, exec_on=%u skip_on=%u",
             d->cr_pre, d->cr_off, d->cr_on, d->cr_final, d->exec_on, d->skip_on);

    return 0;
}
int rtl8723de_mac_power_off(void)
{
    rtl_w32(REG_RCR, 0);                         /* stop accepting frames */
    rtl8723de_set_bus_master(0);                 /* no DMA from now on */

    if (rtl_r8(REG_CR) == 0xEA) return 0;                         /* already off */
    uint8_t cut_mask = (uint8_t)(1u << (((rtl_r32(REG_SYS_CFG1) >> 12) & 0xF) + 1));
    rtl_w8(REG_RSV_CTRL, 0);                                      /* unlock first, as the on path does */
    uint16_t ex, sk;
    int rc = pwr_run_flow(rtl8723d_pwr_off_flow(), cut_mask, &ex, &sk);
    log_info("RTL8723DE", "power off: rc=%d exec=%u cr=%x", rc, ex, rtl_r8(REG_CR));
    return rc;
}
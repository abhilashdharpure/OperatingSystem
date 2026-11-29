#include <stdio.h>
#include <stdint.h>
#include "../../src/kernel/drivers/wifi/rtl8723de_regs.h"
const struct rtw_pwr_seq_cmd *const *rtl8723d_pwr_on_flow(void);
const struct rtw_pwr_seq_cmd *const *rtl8723d_pwr_off_flow(void);

static void dump(const char *title, const struct rtw_pwr_seq_cmd *const *flow, uint8_t cut_mask)
{
    static const char *nm[] = { "READ", "WRITE", "POLL", "DELAY", "END" };
    int exec = 0, skip = 0, t = 0;
    printf("== %s (cut mask %02x, PCI) ==\n", title, cut_mask);
    for (; *flow; flow++, t++)
        for (const struct rtw_pwr_seq_cmd *c = *flow; c->cmd != RTW_PWR_CMD_END; c++) {
            if (!(c->cut_mask & cut_mask) || !(c->intf_mask & RTW_PWR_INTF_PCI_MSK)) { skip++; continue; }
            exec++;
            printf("t%d %-5s off=%04x mask=%02x val=%02x\n", t, nm[c->cmd % 5], c->offset, c->mask, c->value);
        }
    printf("executed=%d skipped=%d\n", exec, skip);
}
int main(void)
{
    uint8_t m = 1u << (3 + 1);                       /* cut D */
    dump("power off", rtl8723d_pwr_off_flow(), m);
    dump("power on",  rtl8723d_pwr_on_flow(),  m);
    return 0;
}
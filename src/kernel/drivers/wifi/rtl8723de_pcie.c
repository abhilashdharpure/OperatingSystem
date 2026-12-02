#include <stdint.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"

extern void udelay(uint32_t us);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

#define REG_MDIO_V1       0x03F4
#define REG_PCIE_MIX_CFG  0x03F8
#define MDIO_ADDR_MASK    0x1F
#define MDIO_WFLAG        BIT(5)
#define MDIO_PG_SZ        32
#define MDIO_PG_OFFS_G1   0
#define PCI_WR_RETRY      20

static int mdio_write(uint8_t addr, uint16_t data, int gen1)
{
    rtl_w16(REG_MDIO_V1, data);
    uint8_t page = (uint8_t)((addr < MDIO_PG_SZ ? 0 : 1) + (gen1 ? MDIO_PG_OFFS_G1 : 2));
    rtl_w8(REG_PCIE_MIX_CFG, addr & MDIO_ADDR_MASK);
    rtl_w8(REG_PCIE_MIX_CFG + 3, page);
    rtl_w32(REG_PCIE_MIX_CFG, rtl_r32(REG_PCIE_MIX_CFG) | MDIO_WFLAG);          /* start the write */
    for (int i = 0; i < PCI_WR_RETRY; i++) {
        if (!(rtl_r32(REG_PCIE_MIX_CFG) & MDIO_WFLAG)) return 0;
        udelay(10);
    }
    log_error("RTL8723DE", "MDIO write timeout, addr=%x", addr);
    return -1;
}

struct phy_para { uint16_t off, val, cut_mask; };
static const struct phy_para gen1_8723d[] = {                    /* from pcie_gen1_param_8723d */
    { 0x0008, 0x4A22, 0xFFFF },
    { 0x0009, 0x1000, (uint16_t)~(BIT(0) | BIT(1)) },            /* every cut except A and B: verify BIT(0)/BIT(1) in main.h */
};

int rtl8723de_pcie_phy_cfg(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    uint32_t cut = BIT(0) << ((rtl_r32(0x00F0) >> 12) & 0xF);    /* chip revision as a mask */
    d->phy_para_written = 0; d->phy_para_failed = 0;
    for (unsigned i = 0; i < sizeof gen1_8723d / sizeof gen1_8723d[0]; i++) {
        if (!(gen1_8723d[i].cut_mask & cut)) continue;
        if (mdio_write((uint8_t)gen1_8723d[i].off, gen1_8723d[i].val, 1)) d->phy_para_failed++;
        else d->phy_para_written++;
    }
    return d->phy_para_failed ? -1 : 0;
}
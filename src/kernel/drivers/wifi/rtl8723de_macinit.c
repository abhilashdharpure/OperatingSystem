#include <stdint.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"
#include "rtw_compat.h"
#include "rtw_consts.h"

extern void udelay(uint32_t us);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

/* the PCIe row of Linux's page_table_8723d: hq, nq, lq, exq, gapq */
#define PG_HQ 12
#define PG_NQ 2
#define PG_LQ 2
#define PG_EXQ 0
#define PG_GAPQ 1
#define RSVD_DRV_PG 8

static int wait_bit_clear(uint32_t reg, uint32_t mask)
{
    for (int i = 0; i < 1000; i++) { if (!(rtl_r32(reg) & mask)) return 0; udelay(10); }
    return -1;
}

int rtl8723de_mac_init(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();

    /* txdma_queue_mapping: PCIe row of rqpn_table_8723d = { vo NORMAL, vi NORMAL, be LOW, bk LOW, mg EXTRA, hi HIGH } */
    uint16_t pq = (uint16_t)(BIT_TXDMA_HIQ_MAP(RTW_DMA_MAPPING_HIGH)   | BIT_TXDMA_MGQ_MAP(RTW_DMA_MAPPING_EXTRA) |
                             BIT_TXDMA_BKQ_MAP(RTW_DMA_MAPPING_LOW)    | BIT_TXDMA_BEQ_MAP(RTW_DMA_MAPPING_LOW)   |
                             BIT_TXDMA_VIQ_MAP(RTW_DMA_MAPPING_NORMAL) | BIT_TXDMA_VOQ_MAP(RTW_DMA_MAPPING_NORMAL));
    rtl_w16(REG_TXDMA_PQ_MAP, pq);
    rtl_w8(REG_CR, 0);
    rtl_w8(REG_CR, MAC_TRX_ENABLE);

    /* priority_queue_cfg, legacy variant */
    uint32_t txff_pg = RTW8723D_TXFF_SIZE >> 7;
    if (!RTW8723D_TXFF_SIZE || !RTW8723D_RXFF_SIZE || txff_pg <= RSVD_DRV_PG) { d->mac_rc = -1; return -1; }
    uint32_t boundary = txff_pg - RSVD_DRV_PG;
    uint32_t pubq = boundary - PG_HQ - PG_LQ - PG_NQ - PG_EXQ - PG_GAPQ;
    rtl_w32(REG_RQPN_NPQ, BIT_RQPN_NE(PG_NQ, PG_EXQ));
    rtl_w32(REG_RQPN, BIT_RQPN_HLP(PG_HQ, PG_LQ, pubq));
    rtl_w8(REG_TRXFF_BNDY, (uint8_t)boundary);
    rtl_w16(REG_TRXFF_BNDY + 2, (uint16_t)(RTW8723D_RXFF_SIZE - REPORT_BUF - 1));
    rtl_w8(REG_DWBCN0_CTRL + 1, (uint8_t)boundary);
    rtl_w8(REG_BCNQ_BDNY, (uint8_t)boundary);
    rtl_w8(REG_MGQ_BDNY, (uint8_t)boundary);
    rtl_w8(REG_WMAC_LBK_BF_HD, (uint8_t)boundary);
    rtl_w32(REG_AUTO_LLT, rtl_r32(REG_AUTO_LLT) | BIT_AUTO_INIT_LLT);
    d->llt_rc = wait_bit_clear(REG_AUTO_LLT, BIT_AUTO_INIT_LLT);

    /* chip mac_init (rtw8723x) */
    rtl_w32(REG_TCR, BIT_TCR_CFG);
    rtl_w16(REG_RXFLTMAP0, WLAN_RX_FILTER0);
    rtl_w16(REG_RXFLTMAP1, WLAN_RX_FILTER1);
    rtl_w16(REG_RXFLTMAP2, WLAN_RX_FILTER2);
    rtl_w32(REG_RCR, WLAN_RCR_CFG);
    rtl_w32(REG_INT_MIG, 0);
    rtl_w32(REG_MCUTST_1, 0);
    rtl_w8(REG_MISC_CTRL, BIT_DIS_SECOND_CCA);
    rtl_w8(REG_2ND_CCA_CTRL, 0);

    /* rtw_drv_info_cfg */
    rtl_w8(REG_RX_DRVINFO_SZ, PHY_STATUS_SIZE);
    rtl_w32(REG_RCR, rtl_r32(REG_RCR) | BIT_APP_PHYSTS);
    rtl_w32(REG_WMAC_OPTION_FUNCTION + 4, rtl_r32(REG_WMAC_OPTION_FUNCTION + 4) & ~(BIT(8) | BIT(9)));

    /* mac_postinit */
    rtl_w8(REG_FWHW_TXQ_CTRL + 1, WLAN_TXQ_RPT_EN);

    d->cr_after_mac  = rtl_r16(REG_CR);
    d->rcr_after_mac = rtl_r32(REG_RCR);
    d->mac_rc = 0;
    return d->llt_rc ? -2 : 0;
}
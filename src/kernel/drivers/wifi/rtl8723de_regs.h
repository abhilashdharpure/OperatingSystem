#pragma once
#include <stdint.h>

#ifndef BIT
#define BIT(n) (1u << (n))
#endif

struct rtw_pwr_seq_cmd {            /* the tables initialize these fields positionally */
    uint16_t offset;
    uint8_t  cut_mask;
    uint8_t  intf_mask;
    uint8_t  base : 4;
    uint8_t  cmd  : 4;
    uint8_t  mask;
    uint8_t  value;
};

#define RTW_PWR_CUT_TEST_MSK BIT(0)
#define RTW_PWR_CUT_A_MSK    BIT(1)
#define RTW_PWR_CUT_B_MSK    BIT(2)
#define RTW_PWR_CUT_C_MSK    BIT(3)
#define RTW_PWR_CUT_D_MSK    BIT(4)
#define RTW_PWR_CUT_E_MSK    BIT(5)
#define RTW_PWR_CUT_F_MSK    BIT(6)
#define RTW_PWR_CUT_G_MSK    BIT(7)
#define RTW_PWR_CUT_ALL_MSK  0xFF
#define RTW_PWR_INTF_SDIO_MSK BIT(0)
#define RTW_PWR_INTF_USB_MSK  BIT(1)
#define RTW_PWR_INTF_PCI_MSK  BIT(2)
#define RTW_PWR_INTF_ALL_MSK  (BIT(0) | BIT(1) | BIT(2))
#define RTW_PWR_ADDR_MAC  0x00
#define RTW_PWR_ADDR_USB  0x01
#define RTW_PWR_ADDR_PCIE 0x02
#define RTW_PWR_ADDR_SDIO 0x03
#define RTW_PWR_CMD_READ    0x00
#define RTW_PWR_CMD_WRITE   0x01
#define RTW_PWR_CMD_POLLING 0x02
#define RTW_PWR_CMD_DELAY   0x03
#define RTW_PWR_CMD_END     0x04
#define RTW_PWR_DELAY_US 0
#define RTW_PWR_DELAY_MS 1

/* registers: verified against rtw88's reg.h */
#define REG_SYS_PW_CTRL   0x0004
#define BIT_PFM_WOWL      BIT(3)
#define REG_SYS_CLK_CTRL  0x0008
#define REG_GPIO_MUXCFG   0x0040
#define BIT_EN_SIC        BIT(12)
#define REG_CR            0x0100
#define REG_HWSEQ_CTRL    0x0423
#define REG_SYS_CFG1      0x00F0

/* from my memory of mac.c/reg.h: CHECK each with the grep above before the first run */
#define REG_RSV_CTRL      0x001C
#define REG_LDO_SWR_CTRL  0x007C
#define BIT_LDO           BIT(24)       /* in REG_SYS_CFG1 */
#define LDO_SEL           0xC3
#define SPS_SEL           0x83
#define BIT_WAKEPAD_EN    BIT(3)        /* in REG_SYS_CLK_CTRL: confirm the bit number */
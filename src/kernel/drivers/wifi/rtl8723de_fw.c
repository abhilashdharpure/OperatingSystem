#include <stdint.h>
#include <string.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"

extern const unsigned char rtw8723d_fw_bin[];
extern const unsigned int  rtw8723d_fw_bin_len;
extern void udelay(uint32_t us);
extern void msleep(uint32_t ms);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

#define REG_SYS_FUNC_EN    0x0002
#define BIT_FEN_CPUEN      BIT(2)             /* used on byte 0x03: verify */
#define BIT_WLMCU_IOIF     BIT(0)             /* used on byte 0x1D: verify */

#define REG_MCUFW_CTRL     0x0080
#define FW_DL_EN           BIT(0)             /* MCUFWDL_EN */
#define FW_DL_RDY          BIT(1)             /* MCUFWDL_RDY */
#define FW_CHK_RPT         BIT(2)             /* FWDL_CHK_RPT */
#define FW_WINTINI_RDY     BIT(6)
#define FW_RAM_DL_SEL      BIT(7)
#define FW_ROM_DLEN        BIT(19)            /* verify */
#define FW_ROM_PGE_SHIFT   16
#define FW_ROM_PGE_MASK    (7u << 16)
#define FW_READY_LEGACY    (FW_DL_RDY | FW_CHK_RPT | FW_WINTINI_RDY | FW_RAM_DL_SEL)

#define FW_WINDOW          0x1000             /* register window the pages are written into */
#define FW_PAGE_SIZE       0x1000
#define FW_HDR_SIZE        32                 /* the legacy firmware header is not downloaded */

static void cpu_enable(int en)
{
    if (en) {
        rtl_w8(REG_RSV_CTRL + 1,    rtl_r8(REG_RSV_CTRL + 1)    |  BIT_WLMCU_IOIF);
        rtl_w8(REG_SYS_FUNC_EN + 1, rtl_r8(REG_SYS_FUNC_EN + 1) |  BIT_FEN_CPUEN);
    } else {
        rtl_w8(REG_SYS_FUNC_EN + 1, rtl_r8(REG_SYS_FUNC_EN + 1) & ~BIT_FEN_CPUEN);
        rtl_w8(REG_RSV_CTRL + 1,    rtl_r8(REG_RSV_CTRL + 1)    & ~BIT_WLMCU_IOIF);
    }
}

static int wait_bit(uint32_t reg, uint32_t mask, int want)      /* up to about 10 ms, like Linux's check_hw_ready */
{
    for (int i = 0; i < 1000; i++) {
        if (((rtl_r32(reg) & mask) != 0) == (want != 0)) return 0;
        udelay(10);
    }
    return -1;
}

static void write_page(uint32_t page, const uint8_t *data, uint32_t size)
{
    uint32_t v = rtl_r32(REG_MCUFW_CTRL);
    v = (v & ~FW_ROM_PGE_MASK) | ((page << FW_ROM_PGE_SHIFT) & FW_ROM_PGE_MASK);
    rtl_w32(REG_MCUFW_CTRL, v);                                   /* select the page */

    uint32_t addr = FW_WINDOW, words = size >> 2;
    for (uint32_t i = 0; i < words; i++, addr += 4) {
        uint32_t w; memcpy(&w, data + i * 4, 4);
        rtl_w32(addr, w);
    }
    if (size & 3) {                                               /* a last partial word, zero padded */
        uint32_t w = 0; memcpy(&w, data + words * 4, size & 3);
        rtl_w32(addr, w);
    }
}

int rtl8723de_fw_download(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    const uint8_t *fw = rtw8723d_fw_bin;
    uint32_t len = rtw8723d_fw_bin_len;

    d->fw_len = len;
    d->fw_ctrl_before = rtl_r32(REG_MCUFW_CTRL);
    if (len <= FW_HDR_SIZE) { d->fw_rc = -1; return -1; }
    d->fw_hdr_sig = (uint32_t)(fw[0] | (fw[1] << 8));             /* shown for checking: is this the right file? */
    d->fw_ver     = (uint32_t)(fw[4] | (fw[5] << 8));

    const uint8_t *body = fw + FW_HDR_SIZE;
    uint32_t size = len - FW_HDR_SIZE;
    if (size > 8 * FW_PAGE_SIZE) { d->fw_rc = -4; return -4; }    /* only 3 page bits exist */

    /* 1. enter download mode */
    cpu_enable(0);
    cpu_enable(1);
    rtl_w8(REG_MCUFW_CTRL, rtl_r8(REG_MCUFW_CTRL) | FW_DL_EN);
    d->fw_dl_ready = 0;
    for (int t = 0; t < 10; t++) {
        if (rtl_r8(REG_MCUFW_CTRL) & FW_DL_EN) { d->fw_dl_ready = 1; break; }
        rtl_w8(REG_MCUFW_CTRL, rtl_r8(REG_MCUFW_CTRL) | FW_DL_EN);
        msleep(20);
    }
    rtl_w32(REG_MCUFW_CTRL, rtl_r32(REG_MCUFW_CTRL) & ~FW_ROM_DLEN);

    /* 2. write the pages */
    rtl_w8(REG_MCUFW_CTRL, rtl_r8(REG_MCUFW_CTRL) | FW_CHK_RPT);
    uint32_t pages = size / FW_PAGE_SIZE, last = size % FW_PAGE_SIZE, p;
    for (p = 0; p < pages; p++) write_page(p, body + p * FW_PAGE_SIZE, FW_PAGE_SIZE);
    if (last) write_page(p, body + p * FW_PAGE_SIZE, last);
    d->fw_pages = (uint8_t)(pages + (last ? 1 : 0));

    int rpt = wait_bit(REG_MCUFW_CTRL, FW_CHK_RPT, 1);            /* the chip's own checksum report */
    rtl_w8(REG_MCUFW_CTRL, rtl_r8(REG_MCUFW_CTRL) & ~FW_DL_EN);   /* leave download mode */
    if (rpt) { d->fw_ctrl_after = rtl_r32(REG_MCUFW_CTRL); d->fw_rc = -2; return -2; }

    /* 3. start it and wait for it to say it is running */
    uint32_t v = rtl_r32(REG_MCUFW_CTRL);
    v |= FW_DL_RDY; v &= ~FW_WINTINI_RDY;
    rtl_w32(REG_MCUFW_CTRL, v);
    cpu_enable(0);
    cpu_enable(1);
    for (int t = 0; t < 10; t++) {
        v = rtl_r32(REG_MCUFW_CTRL);
        if ((v & FW_READY_LEGACY) == FW_READY_LEGACY) { d->fw_ctrl_after = v; d->fw_rc = 0; return 0; }
        msleep(20);
    }
    d->fw_ctrl_after = v;
    d->fw_rc = -3;
    return -3;
}
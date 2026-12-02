#include <stdint.h>
#include <string.h>
#include "debug.h"
#include "rtl8723de.h"
#include "rtl8723de_regs.h"

extern void udelay(uint32_t us);
uint8_t  rtl_r8(uint32_t);   void rtl_w8(uint32_t, uint8_t);
uint16_t rtl_r16(uint32_t);  void rtl_w16(uint32_t, uint16_t);
uint32_t rtl_r32(uint32_t);  void rtl_w32(uint32_t, uint32_t);
rtl8723de_diag_t *rtl8723de_diag_ptr(void);

#ifndef REG_SYS_FUNC_EN
#define REG_SYS_FUNC_EN    0x0002
#endif
#define REG_EFUSE_CTRL     0x0030
#define EF_FLAG            BIT(31)
#define EF_ADDR_SHIFT      8
#define EF_ADDR_MASK       0x3FFu
#define EF_DATA_MASK       0xFFu
#define REG_LDO_EFUSE_CTRL 0x0034
#define EFUSE_BANK_SEL     (BIT(8) | BIT(9))              /* verify */
#define LDO25_EN           BIT(7)                         /* byte 0x37: verify */
#define REG_EFUSE_ACCESS   0x00CF                         /* verify */
#define EFUSE_ACCESS_ON    0x69
#define EFUSE_ACCESS_OFF   0x00
#define EF_FEN_ELDR        BIT(12)                        /* REG_SYS_FUNC_EN, 16 bit */
#define EF_LOADER_CLK_EN   BIT(5)                         /* REG_SYS_CLK_CTRL, 16 bit */
#define EF_ANA8M           BIT(1)

#define EFUSE_PHY_SIZE     512                            /* verify: grep efuse_size rtw8723d.c */
#define EFUSE_LOG_SIZE     512
#define EFUSE_PROTECT      (96 + 1)

static uint8_t g_efuse_phy[EFUSE_PHY_SIZE];
static uint8_t g_efuse_log[EFUSE_LOG_SIZE];

const uint8_t *rtl8723de_efuse_log(void) { return g_efuse_log; }    /* for the later RF setup */

static void efuse_grant(int on)
{
    if (on) {
        rtl_w8(REG_EFUSE_ACCESS, EFUSE_ACCESS_ON);
        rtl_w16(REG_SYS_FUNC_EN,  (uint16_t)(rtl_r16(REG_SYS_FUNC_EN)  | EF_FEN_ELDR));
        rtl_w16(REG_SYS_CLK_CTRL, (uint16_t)(rtl_r16(REG_SYS_CLK_CTRL) | EF_LOADER_CLK_EN | EF_ANA8M));
    } else {
        rtl_w8(REG_EFUSE_ACCESS, EFUSE_ACCESS_OFF);
    }
}

static int efuse_dump_physical(uint8_t *map, uint32_t size)
{
    efuse_grant(1);
    rtl_w32(REG_LDO_EFUSE_CTRL, rtl_r32(REG_LDO_EFUSE_CTRL) & ~EFUSE_BANK_SEL);       /* the Wi-Fi bank */
    rtl_w8(REG_LDO_EFUSE_CTRL + 3, (uint8_t)(rtl_r8(REG_LDO_EFUSE_CTRL + 3) & ~LDO25_EN));   /* 2.5 V regulator off: reading only */

    uint32_t ctl = rtl_r32(REG_EFUSE_CTRL);
    for (uint32_t a = 0; a < size; a++) {
        ctl &= ~(EF_DATA_MASK | (EF_ADDR_MASK << EF_ADDR_SHIFT));
        ctl |= (a & EF_ADDR_MASK) << EF_ADDR_SHIFT;
        rtl_w32(REG_EFUSE_CTRL, ctl & ~EF_FLAG);                    /* start the read */
        int n = 100000;
        do { udelay(1); ctl = rtl_r32(REG_EFUSE_CTRL); } while (!(ctl & EF_FLAG) && --n);
        if (!n) { efuse_grant(0); return -1; }
        map[a] = (uint8_t)(ctl & EF_DATA_MASK);
    }
    efuse_grant(0);
    return 0;
}

/* Block format: header byte 1 (optional) | header byte 2 | up to four 16-bit words.
 * 1-byte header: block = hdr >> 4, word enables = hdr & 0xF.
 * 2-byte header: first byte has 0xF in its low five bits, block = ((h2 & 0xF0) >> 1) | (h1 >> 5), enables = h2 & 0xF.
 * A word-enable bit that is 1 means that word is NOT present. A block holds 8 logical bytes. */
static int efuse_to_logical(const uint8_t *phy, uint32_t psize, uint32_t protect, uint8_t *log, uint32_t lsize)
{
    uint32_t pi = 0, limit = psize - protect;
    while (pi < limit) {
        uint8_t h1 = phy[pi], h2 = phy[pi + 1];
        if (h1 == 0xFF || ((h1 & 0x1F) == 0x0F && h2 == 0xFF)) break;      /* end of the written area */

        uint32_t blk; uint8_t en;
        if ((h1 & 0x1F) == 0x0F) { blk = ((h2 & 0xF0) >> 1) | ((h1 >> 5) & 7); en = h2 & 0xF; pi += 2; }
        else                     { blk = (h1 & 0xF0) >> 4;                     en = h1 & 0xF; pi += 1; }

        for (int i = 0; i < 4; i++) {
            if (en & (1u << i)) continue;
            uint32_t li = (blk << 3) + ((uint32_t)i << 1);
            if (pi + 1 > limit || li + 1 > lsize)
            {
                return -1;       /* same bounds check as Linux */
            }
            log[li]     = phy[pi];
            log[li + 1] = phy[pi + 1];
            pi += 2;
        }
    }
    return 0;
}

static void hex_line(char *dst, const uint8_t *p, int n)
{
    static const char h[] = "0123456789ABCDEF";
    for (int i = 0; i < n; i++) { dst[i * 3] = h[p[i] >> 4]; dst[i * 3 + 1] = h[p[i] & 15]; dst[i * 3 + 2] = ' '; }
    dst[n * 3] = 0;
}

int rtl8723de_efuse_read(void)
{
    rtl8723de_diag_t *d = rtl8723de_diag_ptr();
    memset(g_efuse_phy, 0xFF, sizeof g_efuse_phy);
    memset(g_efuse_log, 0xFF, sizeof g_efuse_log);

    if (efuse_dump_physical(g_efuse_phy, EFUSE_PHY_SIZE)) { d->efuse_rc = -1; log_error("RTL8723DE", "efuse read timeout"); return -1; }
    if (efuse_to_logical(g_efuse_phy, EFUSE_PHY_SIZE, EFUSE_PROTECT, g_efuse_log, EFUSE_LOG_SIZE)) { d->efuse_rc = -2; return -2; }

    const uint8_t *l = g_efuse_log;
    d->efuse_rtl_id = (uint16_t)(l[0] | (l[1] << 8));
    memcpy(d->mac, l + 0xD0, 6);

    d->ef_c1 = l[0xC1]; d->ef_c3 = l[0xC3]; d->ef_c9 = l[0xC9]; d->ef_ca = l[0xCA];

    memcpy(d->efuse_rf, l + 0xB8, 24);            /* RF-related eFuse bytes 0xB8..0xCF: antenna and Bluetooth settings */                        /* the PCIe variant's MAC address */
    d->efuse_vid = (uint16_t)(l[0xD6] | (l[0xD7] << 8));
    d->efuse_did = (uint16_t)(l[0xD8] | (l[0xD9] << 8));
    d->efuse_used = 0;
    for (int i = 0; i < EFUSE_PHY_SIZE; i++) if (g_efuse_phy[i] != 0xFF) d->efuse_used++;

    for (int off = 0; off < EFUSE_LOG_SIZE; off += 16) {           /* full logical map into the log: dmesg EFUSE */
        char line[16 * 3 + 1];
        hex_line(line, l + off, 16);
        log_info("EFUSE", "%x: %s", off, line);
    }
    d->efuse_rc = 0;

    uint8_t xtal = l[0xB9];
    d->xtal_cap      = (uint8_t)(((xtal == 0xFF) ? 0x20 : xtal) & 0x3F);
    d->thermal_meter = l[0xBA];
    d->efuse_afe     = l[0x04];
    return 0;
}
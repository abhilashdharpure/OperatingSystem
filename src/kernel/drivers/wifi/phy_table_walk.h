#pragma once
#include <stdint.h>

/* rtw88 condition word, little endian: rfe[7:0] intf[11:8] pkg[15:12] plat[19:16] rsvd[23:20]
 * cut[27:24] branch[29:28] neg[30] pos[31]. A tile is two 32-bit words: (cond, cond2) or (address, data). */
#define PC_RFE(w)    ((w) & 0xFFu)
#define PC_INTF(w)   (((w) >> 8)  & 0xFu)
#define PC_PKG(w)    (((w) >> 12) & 0xFu)
#define PC_CUT(w)    (((w) >> 24) & 0xFu)
#define PC_BRANCH(w) (((w) >> 28) & 0x3u)
#define PC_NEG(w)    (((w) >> 30) & 1u)
#define PC_POS(w)    (((w) >> 31) & 1u)
#define PHY_BR_IF 0
#define PHY_BR_ELIF 1
#define PHY_BR_ELSE 2
#define PHY_BR_ENDIF 3

struct phy_drv_cond { uint32_t cut, pkg, intf, rfe; };
struct phy_walk_stats { uint32_t tiles, conds, writes; };

static void (*phy_trace)(uint32_t cond, int matched);            /* host tool only */

static inline int phy_check_positive(uint32_t c, const struct phy_drv_cond *d)   /* the 8723D branch of rtw88's check_positive */
{
    int ok = 1;
    if (PC_CUT(c)  && PC_CUT(c)  != d->cut)  ok = 0;
    if (PC_PKG(c)  && PC_PKG(c)  != d->pkg)  ok = 0;
    if (PC_INTF(c) && PC_INTF(c) != d->intf) ok = 0;
    if (PC_RFE(c) != d->rfe) ok = 0;
    if (phy_trace) phy_trace(c, ok);
    return ok;
}

typedef void (*phy_cfg_fn)(void *ctx, uint32_t addr, uint32_t data);

static inline void phy_table_walk(const uint32_t *w, uint32_t nwords, const struct phy_drv_cond *d,
                                  phy_cfg_fn fn, void *ctx, struct phy_walk_stats *st)
{
    uint32_t pos_cond = 0;
    int matched = 1, skipped = 0;
    for (uint32_t i = 0; i + 1 < nwords; i += 2) {
        uint32_t a = w[i], b = w[i + 1];
        st->tiles++;
        if (PC_POS(a)) {                                          /* IF / ELIF / ELSE / ENDIF header */
            st->conds++;
            switch (PC_BRANCH(a)) {
            case PHY_BR_ENDIF: matched = 1; skipped = 0; break;
            case PHY_BR_ELSE:  matched = skipped ? 0 : 1; break;
            default:           pos_cond = a; break;               /* IF / ELIF: remember the condition */
            }
        } else if (PC_NEG(a)) {                                   /* "then": evaluate the remembered condition */
            if (!skipped) {
                if (phy_check_positive(pos_cond, d)) { matched = 1; skipped = 1; }
                else                                 { matched = 0; skipped = 0; }
            } else {
                matched = 0;
            }
        } else if (matched) {                                     /* an ordinary (address, data) pair */
            st->writes++;
            fn(ctx, a, b);
        }
    }
}
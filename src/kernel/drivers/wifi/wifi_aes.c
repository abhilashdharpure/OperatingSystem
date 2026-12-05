#include "wifi_aes.h"
#include <string.h>

static uint8_t sbox[256];
static int sbox_ready;

static uint8_t rotl8(uint8_t x, int s) { return (uint8_t)((x << s) | (x >> (8 - s))); }
static uint8_t xtime(uint8_t x)        { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

static void make_sbox(void)
{
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));        /* p *= 3 */
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;                                      /* q /= 3 */
        sbox[p] = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    sbox_ready = 1;
}

void aes128_set_key(aes128_ctx *c, const uint8_t key[16])
{
    if (!sbox_ready) make_sbox();
    memcpy(c->rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, c->rk + i - 4, 4);
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = sbox[t[1]] ^ rcon; t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[u];
            rcon = xtime(rcon);
        }
        for (int j = 0; j < 4; j++) c->rk[i + j] = c->rk[i - 16 + j] ^ t[j];
    }
}

void aes128_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ c->rk[i];
    for (int round = 1; round <= 10; round++) {
        for (int col = 0; col < 4; col++)                            /* SubBytes + ShiftRows */
            for (int row = 0; row < 4; row++)
                t[col * 4 + row] = sbox[s[((col + row) & 3) * 4 + row]];
        if (round < 10) {                                            /* MixColumns */
            for (int col = 0; col < 4; col++) {
                uint8_t a0 = t[col * 4], a1 = t[col * 4 + 1], a2 = t[col * 4 + 2], a3 = t[col * 4 + 3];
                s[col * 4]     = xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3;
                s[col * 4 + 1] = a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3;
                s[col * 4 + 2] = a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3);
                s[col * 4 + 3] = (xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3);
            }
        } else memcpy(s, t, 16);
        for (int i = 0; i < 16; i++) s[i] ^= c->rk[round * 16 + i];
    }
    memcpy(out, s, 16);
}

static void cbc_mac(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *aad, size_t al,
                    const uint8_t *msg, size_t ml, uint8_t mac[8])
{
    uint8_t x[16], b[16];
    memset(b, 0, 16);
    b[0] = (uint8_t)((al ? 0x40 : 0) | (((8 - 2) / 2) << 3) | (2 - 1));
    memcpy(b + 1, nonce, 13);
    b[14] = (uint8_t)(ml >> 8); b[15] = (uint8_t)ml;
    aes128_encrypt(c, b, x);

    if (al) {
        size_t i = 0; int first = 1;
        while (i < al || first) {
            size_t o = 0;
            memset(b, 0, 16);
            if (first) { b[0] = (uint8_t)(al >> 8); b[1] = (uint8_t)al; o = 2; first = 0; }
            while (o < 16 && i < al) b[o++] = aad[i++];
            for (int k = 0; k < 16; k++) x[k] ^= b[k];
            aes128_encrypt(c, x, x);
        }
    }
    for (size_t i = 0; i < ml; i += 16) {
        size_t n = ml - i < 16 ? ml - i : 16;
        memset(b, 0, 16); memcpy(b, msg + i, n);
        for (int k = 0; k < 16; k++) x[k] ^= b[k];
        aes128_encrypt(c, x, x);
    }
    memcpy(mac, x, 8);
}

static void ctr_block(const aes128_ctx *c, const uint8_t nonce[13], uint16_t n, uint8_t s[16])
{
    uint8_t a[16];
    a[0] = 1; memcpy(a + 1, nonce, 13); a[14] = (uint8_t)(n >> 8); a[15] = (uint8_t)n;
    aes128_encrypt(c, a, s);
}

static void ctr_xor(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t s[16];
    for (size_t i = 0, blk = 1; i < len; i += 16, blk++) {
        size_t n = len - i < 16 ? len - i : 16;
        ctr_block(c, nonce, (uint16_t)blk, s);
        for (size_t k = 0; k < n; k++) out[i + k] = in[i + k] ^ s[k];
    }
}

void ccm8_encrypt(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *aad, size_t al,
                  const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t mac[8], s0[16];
    cbc_mac(c, nonce, aad, al, in, len, mac);
    ctr_xor(c, nonce, in, len, out);
    ctr_block(c, nonce, 0, s0);
    for (int i = 0; i < 8; i++) out[len + i] = mac[i] ^ s0[i];
}

int ccm8_decrypt(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *aad, size_t al,
                 const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t mac[8], s0[16], diff = 0;
    ctr_xor(c, nonce, in, len, out);
    cbc_mac(c, nonce, aad, al, out, len, mac);
    ctr_block(c, nonce, 0, s0);
    for (int i = 0; i < 8; i++) diff |= (uint8_t)((mac[i] ^ s0[i]) ^ in[len + i]);
    return diff ? -1 : 0;
}
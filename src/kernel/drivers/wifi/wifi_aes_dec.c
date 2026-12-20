#include "wifi_aes.h"
#include <string.h>

static uint8_t sbox[256], isbox[256];
static int tab_ready;

static uint8_t rl(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }
static uint8_t xt(uint8_t x)        { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b) { uint8_t p = 0; while (b) { if (b & 1) p ^= a; a = xt(a); b >>= 1; } return p; }

static void make_tables(void)
{
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        sbox[p] = (uint8_t)(q ^ rl(q, 1) ^ rl(q, 2) ^ rl(q, 3) ^ rl(q, 4) ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; i++) isbox[sbox[i]] = (uint8_t)i;
    tab_ready = 1;
}

static void expand(const uint8_t key[16], uint8_t rk[176])
{
    memcpy(rk, key, 16);
    uint8_t rc = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4]; memcpy(t, rk + i - 4, 4);
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rc); t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[u];
            rc = xt(rc);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
    }
}

static void dec_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[160 + i]);
    for (int round = 9; round >= 0; round--) {
        for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) t[4 * ((c + r) % 4) + r] = s[4 * c + r];   /* InvShiftRows */
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(isbox[t[i]] ^ rk[16 * round + i]);                  /* InvSubBytes + key */
        if (round > 0)
            for (int c = 0; c < 4; c++) {                                                                  /* InvMixColumns */
                uint8_t a0 = s[4*c], a1 = s[4*c+1], a2 = s[4*c+2], a3 = s[4*c+3];
                s[4*c]   = (uint8_t)(gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3, 9));
                s[4*c+1] = (uint8_t)(gmul(a0, 9) ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13));
                s[4*c+2] = (uint8_t)(gmul(a0,13) ^ gmul(a1, 9) ^ gmul(a2,14) ^ gmul(a3,11));
                s[4*c+3] = (uint8_t)(gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2, 9) ^ gmul(a3,14));
            }
    }
    memcpy(out, s, 16);
}

void wifi_aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176];
    if (!tab_ready) make_tables();
    expand(key, rk);
    dec_block(rk, in, out);
}

/* RFC 3394: len = wrapped length (multiple of 8, at least 24); output is len - 8 bytes. Returns 0 if the integrity check passes. */
int wifi_aes_unwrap(const uint8_t kek[16], const uint8_t *in, int len, uint8_t *out)
{
    if (len < 24 || (len & 7)) return -1;
    uint8_t rk[176], a[8], b[16];
    int n = len / 8 - 1;
    if (!tab_ready) make_tables();
    expand(kek, rk);
    memcpy(a, in, 8); memcpy(out, in + 8, (size_t)(8 * n));
    for (int j = 5; j >= 0; j--)
        for (int i = n; i >= 1; i--) {
            unsigned t = (unsigned)(n * j + i);
            a[7] ^= (uint8_t)t; a[6] ^= (uint8_t)(t >> 8);
            memcpy(b, a, 8); memcpy(b + 8, out + 8 * (i - 1), 8);
            dec_block(rk, b, b);
            memcpy(a, b, 8); memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    for (int i = 0; i < 8; i++) if (a[i] != 0xA6) return -1;
    return 0;
}

uint8_t wifi_aes_sbox(uint8_t x)
{
    if (!tab_ready)
    {
        make_tables();
    }
    return sbox[x];
}
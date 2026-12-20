#include "wifi_aes.h"
#include <string.h>
#include <stdint.h>

static uint16_t tab[256]; static int ready;
static void init(void)
{
    for (int i = 0; i < 256; i++) {
        uint8_t s = wifi_aes_sbox((uint8_t)i), s2 = (uint8_t)((s << 1) ^ ((s & 0x80) ? 0x1B : 0));
        tab[i] = (uint16_t)(s2 << 8 | (s2 ^ s));
    }
    ready = 1;
}
static uint16_t S(uint16_t v) { uint16_t t = tab[v >> 8]; return (uint16_t)(tab[v & 0xff] ^ (uint16_t)((t >> 8) | (t << 8))); }
#define LE(p)   ((uint16_t)((p)[1] << 8 | (p)[0]))
#define ROR1(x) ((uint16_t)(((x) >> 1) | ((x) << 15)))

static void phase1(uint16_t T[5], const uint8_t *tk, const uint8_t *ta, uint32_t iv32)
{
    T[0] = (uint16_t)iv32; T[1] = (uint16_t)(iv32 >> 16);
    T[2] = LE(ta); T[3] = LE(ta + 2); T[4] = LE(ta + 4);
    for (int i = 0; i < 8; i++) {
        int j = 2 * (i & 1);
        T[0] = (uint16_t)(T[0] + S(T[4] ^ LE(tk + j)));
        T[1] = (uint16_t)(T[1] + S(T[0] ^ LE(tk + 4 + j)));
        T[2] = (uint16_t)(T[2] + S(T[1] ^ LE(tk + 8 + j)));
        T[3] = (uint16_t)(T[3] + S(T[2] ^ LE(tk + 12 + j)));
        T[4] = (uint16_t)(T[4] + S(T[3] ^ LE(tk + j)) + i);
    }
}

static void phase2(uint8_t k[16], const uint8_t *tk, const uint16_t T[5], uint16_t iv16)
{
    uint16_t P[6];
    for (int i = 0; i < 5; i++) P[i] = T[i];
    P[5] = (uint16_t)(T[4] + iv16);
    P[0] = (uint16_t)(P[0] + S(P[5] ^ LE(tk)));
    P[1] = (uint16_t)(P[1] + S(P[0] ^ LE(tk + 2)));
    P[2] = (uint16_t)(P[2] + S(P[1] ^ LE(tk + 4)));
    P[3] = (uint16_t)(P[3] + S(P[2] ^ LE(tk + 6)));
    P[4] = (uint16_t)(P[4] + S(P[3] ^ LE(tk + 8)));
    P[5] = (uint16_t)(P[5] + S(P[4] ^ LE(tk + 10)));
    P[0] = (uint16_t)(P[0] + ROR1(P[5] ^ LE(tk + 12)));
    P[1] = (uint16_t)(P[1] + ROR1(P[0] ^ LE(tk + 14)));
    P[2] = (uint16_t)(P[2] + ROR1(P[1]));
    P[3] = (uint16_t)(P[3] + ROR1(P[2]));
    P[4] = (uint16_t)(P[4] + ROR1(P[3]));
    P[5] = (uint16_t)(P[5] + ROR1(P[4]));
    k[0] = (uint8_t)(iv16 >> 8);
    k[1] = (uint8_t)(((iv16 >> 8) | 0x20) & 0x7f);
    k[2] = (uint8_t)iv16;
    k[3] = (uint8_t)((P[5] ^ LE(tk)) >> 1);
    for (int i = 0; i < 6; i++) { k[4 + 2 * i] = (uint8_t)P[i]; k[5 + 2 * i] = (uint8_t)(P[i] >> 8); }
}

static uint32_t crc32(const uint8_t *p, int n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1)); }
    return ~c;
}

/* f: frame start, hl: 802.11 header length, len: frame length without the FCS.
   Writes the decrypted data (LLC onward, without Michael MIC and ICV) to out.
   Returns its length, or -1 if the CRC fails. The Michael MIC is not verified. */
int wifi_tkip_decrypt(const uint8_t tk[16], const uint8_t *f, int hl, int len, uint8_t *out)
{
    const uint8_t *iv = f + hl;
    int el = len - hl - 8;
    if (el < 12 || el > 2400) return -1;
    if (!ready) init();
    uint16_t T[5]; uint8_t key[16];
    uint16_t iv16 = (uint16_t)(iv[0] << 8 | iv[2]);
    uint32_t iv32 = (uint32_t)iv[4] | (uint32_t)iv[5] << 8 | (uint32_t)iv[6] << 16 | (uint32_t)iv[7] << 24;
    phase1(T, tk, f + 10, iv32);                                  /* TA = address 2 */
    phase2(key, tk, T, iv16);

    uint8_t s[256], x, y = 0; int i, j = 0;
    for (i = 0; i < 256; i++) s[i] = (uint8_t)i;
    for (i = 0; i < 256; i++) { j = (j + s[i] + key[i & 15]) & 255; x = s[i]; s[i] = s[j]; s[j] = x; }
    static uint8_t tmp[2400];
    i = 0; j = 0;
    for (int n = 0; n < el; n++) {
        i = (i + 1) & 255; j = (j + s[i]) & 255; x = s[i]; s[i] = s[j]; s[j] = x;
        tmp[n] = (uint8_t)(iv[8 + n] ^ s[(s[i] + s[j]) & 255]);
    }
    (void)y;
    uint32_t icv = (uint32_t)tmp[el - 4] | (uint32_t)tmp[el - 3] << 8 | (uint32_t)tmp[el - 2] << 16 | (uint32_t)tmp[el - 1] << 24;
    if (crc32(tmp, el - 4) != icv) return -1;
    int dl = el - 12;                                             /* minus 8 byte MIC and 4 byte ICV */
    memcpy(out, tmp, (size_t)dl);
    return dl;
}
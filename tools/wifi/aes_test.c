#include <stdio.h>
#include <string.h>
#include "wifi_aes.h"

int main(void)
{
    int bad = 0;

    /* FIPS-197 appendix C.1 */
    uint8_t k1[16], pt[16], ct[16];
    static const uint8_t want1[16] = { 0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a };
    for (int i = 0; i < 16; i++) { k1[i] = (uint8_t)i; pt[i] = (uint8_t)(i * 0x11); }
    aes128_ctx c;
    aes128_set_key(&c, k1); aes128_encrypt(&c, pt, ct);
    if (memcmp(ct, want1, 16)) { puts("AES block FAILED"); bad = 1; }

    /* RFC 3610 packet vector #1 (the same parameters as WPA2 CCMP) */
    uint8_t k2[16], pkt[31], out[31], back[23];
    static const uint8_t nonce[13] = { 0,0,0,3,2,1,0,0xA0,0xA1,0xA2,0xA3,0xA4,0xA5 };
    static const uint8_t want2[23 + 8] = {
        0x58,0x8C,0x97,0x9A,0x61,0xC6,0x63,0xD2,0xF0,0x66,0xD0,0xC2,0xC0,0xF9,0x89,0x80,
        0x6D,0x5F,0x6B,0x61,0xDA,0xC3,0x84,0x17,0xE8,0xD1,0x2C,0xFD,0xF9,0x26,0xE0 };
    for (int i = 0; i < 16; i++) k2[i] = (uint8_t)(0xC0 + i);
    for (int i = 0; i < 31; i++) pkt[i] = (uint8_t)i;
    aes128_set_key(&c, k2);
    ccm8_encrypt(&c, nonce, pkt, 8, pkt + 8, 23, out);
    if (memcmp(out, want2, 31)) { puts("CCM encrypt FAILED"); bad = 1; }
    if (ccm8_decrypt(&c, nonce, pkt, 8, want2, 23, back) != 0 || memcmp(back, pkt + 8, 23)) { puts("CCM decrypt FAILED"); bad = 1; }
    uint8_t broken[31]; memcpy(broken, want2, 31); broken[30] ^= 1;
    if (ccm8_decrypt(&c, nonce, pkt, 8, broken, 23, back) == 0) { puts("CCM accepted a bad MIC"); bad = 1; }

    puts(bad ? "AES FAIL" : "AES OK");
    return bad;
}
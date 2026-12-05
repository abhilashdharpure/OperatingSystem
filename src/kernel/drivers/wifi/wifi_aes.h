#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct { uint8_t rk[176]; } aes128_ctx;

void aes128_set_key(aes128_ctx *c, const uint8_t key[16]);
void aes128_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]);

/* AES-CCM with an 8-byte MIC, 2-byte length field and 13-byte nonce: the 802.11 CCMP parameters. out has len+8 bytes. */
void ccm8_encrypt(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                  const uint8_t *in, size_t len, uint8_t *out);
/* in has len+8 bytes (payload then MIC); out gets len bytes. Returns 0 if the MIC verifies. */
int  ccm8_decrypt(const aes128_ctx *c, const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                  const uint8_t *in, size_t len, uint8_t *out);
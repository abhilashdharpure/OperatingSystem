#pragma once
#include <stdint.h>
#include <stddef.h>

void wifi_sha1(const void *data, size_t len, uint8_t out[20]);
void wifi_hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *d1, size_t l1,
                    const uint8_t *d2, size_t l2, uint8_t out[20]);
void wifi_pbkdf2_sha1_pmk(const char *pass, size_t plen, const uint8_t *ssid, size_t slen, uint8_t pmk[32]);
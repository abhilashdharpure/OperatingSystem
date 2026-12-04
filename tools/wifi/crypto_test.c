#include <stdio.h>
#include <string.h>
#include "wifi_crypto.h"

static int expect(const char *name, const uint8_t *b, size_t n, const char *want)
{
    char hex[80];
    for (size_t i = 0; i < n; i++) sprintf(hex + 2 * i, "%02x", b[i]);
    int bad = strcmp(hex, want) != 0;
    printf("%-22s %s\n", name, bad ? "FAIL" : "ok");
    if (bad) printf("  got  %s\n  want %s\n", hex, want);
    return bad;
}

int main(void)
{
    uint8_t d[32], key[20];
    int bad = 0;

    wifi_sha1("abc", 3, d);
    bad += expect("sha1(abc)", d, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");

    memset(key, 0x0b, sizeof key);                                           /* RFC 2202, case 1 */
    wifi_hmac_sha1(key, 20, (const uint8_t *)"Hi There", 8, NULL, 0, d);
    bad += expect("hmac-sha1 rfc2202 #1", d, 20, "b617318655057264e28bc0b6fb378c8ef146be00");

    wifi_pbkdf2_sha1_pmk("password", 8, (const uint8_t *)"IEEE", 4, d);       /* IEEE 802.11i Annex H.4 */
    bad += expect("pmk 802.11i H.4 #1", d, 32, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");

    wifi_pbkdf2_sha1_pmk("ThisIsAPassword", 15, (const uint8_t *)"ThisIsASSID", 11, d);
    bad += expect("pmk 802.11i H.4 #2", d, 32, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af");

    puts(bad ? "CRYPTO FAIL" : "CRYPTO OK");
    return bad != 0;
}
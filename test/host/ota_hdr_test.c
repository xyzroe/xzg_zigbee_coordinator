// Host test: cc -I host_test/stub -I include test/host/ota_hdr_test.c core/ota_hdr.c && ./a.out
#include <stdio.h>
#include <string.h>
#include "zb_ota.h"
static int fails;
#define CHK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static void w16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void w32(uint8_t *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static size_t mk(uint8_t *b, uint16_t fc, uint32_t total)
{
    memset(b, 0, 80);
    w32(b, ZB_OTA_MAGIC); w16(b + 4, 0x100);
    size_t len = 56 + ((fc & 1) ? 1 : 0) + ((fc & 2) ? 8 : 0) + ((fc & 4) ? 4 : 0);
    w16(b + 6, len); w16(b + 8, fc); w16(b + 10, 0x1234); w16(b + 12, 0x0042);
    w32(b + 14, 0x01020304); w16(b + 18, 2); strcpy((char *)b + 20, "test image"); w32(b + 52, total);
    uint8_t *q = b + 56;
    if (fc & 1) *q++ = 7;
    if (fc & 2) { for (int i = 0; i < 8; i++) *q++ = 0x10 + i; }
    if (fc & 4) { w16(q, 3); w16(q + 2, 9); }
    return len;
}
int main(void)
{
    uint8_t b[80]; zb_ota_hdr_t h;
    size_t len = mk(b, 0, 1000);
    CHK(zb_ota_hdr_parse(b, 56, &h) == ESP_OK);
    CHK(len == 56 && h.manuf == 0x1234 && h.img_type == 0x42 && h.file_ver == 0x01020304 && h.total_size == 1000);
    CHK(h.stack_ver == 2 && h.hdr_ver == 0x100 && !strcmp(h.hdr_str, "test image") && !h.has_dst);
    len = mk(b, 7, 5000);
    CHK(len == 69 && zb_ota_hdr_parse(b, 69, &h) == ESP_OK);
    CHK(h.sec_cred == 7 && h.has_dst && h.dst_ieee == 0x1716151413121110ull && h.hw_min == 3 && h.hw_max == 9);
    mk(b, 7, 5000);
    CHK(zb_ota_hdr_parse(b, 60, &h) == ESP_ERR_INVALID_SIZE);   // truncated optional fields
    CHK(zb_ota_hdr_parse(b, 55, &h) == ESP_ERR_INVALID_ARG);    // short
    CHK(zb_ota_hdr_parse(NULL, 69, &h) == ESP_ERR_INVALID_ARG);
    mk(b, 0, 1000); b[0] ^= 1;
    CHK(zb_ota_hdr_parse(b, 56, &h) == ESP_ERR_INVALID_ARG);    // bad magic
    mk(b, 0, 40);
    CHK(zb_ota_hdr_parse(b, 56, &h) == ESP_ERR_INVALID_SIZE);   // total < hdr_len
    mk(b, 4, 1000); w16(b + 6, 56);
    CHK(zb_ota_hdr_parse(b, 60, &h) == ESP_ERR_INVALID_SIZE);   // hdr_len too small for field_ctl
    mk(b, 0, 1000); memset(b + 20, 'A', 32);
    CHK(zb_ota_hdr_parse(b, 56, &h) == ESP_OK && h.hdr_str[32] == 0 && strlen(h.hdr_str) == 32);
    printf(fails ? "ota_hdr: %d FAILED\n" : "ota_hdr: all OK\n", fails);
    return fails != 0;
}

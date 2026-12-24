// Zigbee OTA upgrade image header parser (ZCL OTA cluster 0x0019, little endian).
#include <string.h>
#include "zb_ota.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

esp_err_t zb_ota_hdr_parse(const uint8_t *p, size_t n, zb_ota_hdr_t *out)
{
    if (!p || !out || n < 56) return ESP_ERR_INVALID_ARG;
    if (rd32(p) != ZB_OTA_MAGIC) return ESP_ERR_INVALID_ARG;
    zb_ota_hdr_t h;
    memset(&h, 0, sizeof h);
    h.hdr_ver = rd16(p + 4);
    h.hdr_len = rd16(p + 6);
    h.field_ctl = rd16(p + 8);
    h.manuf = rd16(p + 10);
    h.img_type = rd16(p + 12);
    h.file_ver = rd32(p + 14);
    h.stack_ver = rd16(p + 18);
    memcpy(h.hdr_str, p + 20, 32);
    h.hdr_str[32] = 0;
    h.total_size = rd32(p + 52);
    size_t need = 56 + ((h.field_ctl & 1) ? 1 : 0) + ((h.field_ctl & 2) ? 8 : 0) + ((h.field_ctl & 4) ? 4 : 0);
    if (h.hdr_len < need || h.hdr_len > n) return ESP_ERR_INVALID_SIZE;
    if (h.total_size < h.hdr_len) return ESP_ERR_INVALID_SIZE;
    const uint8_t *q = p + 56;
    if (h.field_ctl & 1) h.sec_cred = *q++;
    if (h.field_ctl & 2) {
        h.has_dst = true;
        h.dst_ieee = (uint64_t)rd32(q) | ((uint64_t)rd32(q + 4) << 32);
        q += 8;
    }
    if (h.field_ctl & 4) { h.hw_min = rd16(q); h.hw_max = rd16(q + 2); }
    *out = h;
    return ESP_OK;
}

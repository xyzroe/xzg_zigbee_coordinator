#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#define ZB_OTA_MAGIC 0x0BEEF11Eu
typedef struct {
    uint16_t hdr_ver, hdr_len, field_ctl, manuf, img_type, stack_ver;
    uint32_t file_ver, total_size;   // total_size = whole file incl. header
    char     hdr_str[33];            // NUL terminated
    uint8_t  sec_cred;               // valid if field_ctl & 1
    uint16_t hw_min, hw_max;         // valid if field_ctl & 4
    bool     has_dst; uint64_t dst_ieee; // field_ctl & 2
} zb_ota_hdr_t;
// p: first n bytes of the file (>= 56; 69 with all optional fields). Returns ESP_OK or ESP_ERR_INVALID_ARG/SIZE.
esp_err_t zb_ota_hdr_parse(const uint8_t *p, size_t n, zb_ota_hdr_t *out);

typedef enum { ZB_OTA_IDLE, ZB_OTA_QUERYING, ZB_OTA_WAIT_QUERY, ZB_OTA_TRANSFER, ZB_OTA_VERIFY,
               ZB_OTA_DONE, ZB_OTA_FAILED, ZB_OTA_CANCELLED } zb_ota_state_t;
typedef struct {
    uint64_t ieee; zb_ota_state_t state;
    uint32_t offset, total;          // bytes sent / file size
    uint8_t  pct;                    // 0..100
    uint8_t  zcl_status;             // last status from Upgrade End / error
    bool     dev_known;              // device attrs below are valid
    uint16_t dev_manuf, dev_img_type; uint32_t dev_file_ver; uint8_t dev_upg_status;
} zb_ota_status_t;
esp_err_t zb_ota_query(uint64_t ieee);            // read attrs + Image Notify; async, result via hook/status
esp_err_t zb_ota_start(uint64_t ieee, const char *path, bool force); // force: ignore manuf/type mismatch
esp_err_t zb_ota_cancel(void);                    // answer next request with ABORT, close file
void      zb_ota_get(zb_ota_status_t *out);       // snapshot (one session; state IDLE when none)
void      zb_hook_ota(const zb_ota_status_t *s) __attribute__((weak)); // on every state change + each >=1% step

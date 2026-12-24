#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#define ZB_OTA_MAGIC 0x0BEEF11Eu
#define ZB_OTA_BLOCK_MIN 8
#define ZB_OTA_BLOCK_MAX 64      // 64 B data + 17 B ZCL/Block header = 81 B: the most that fits one unfragmented APS frame on every stack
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
    // transfer speed (valid in TRANSFER/VERIFY/DONE; appended, older callers unaffected)
    uint8_t  block_size;             // data bytes of the last Image Block Response
    uint16_t block_period_ms;        // effective pacing: max(tuning, device Minimum Block Period)
    uint32_t bytes_per_s;            // average since the first block of the session
    uint32_t eta_s;                  // remaining bytes / bytes_per_s (0 = unknown)
    // Image Page Request (appended)
    bool     use_page;               // tuning.use_page at the time of the snapshot
    bool     page_mode;              // the device used Image Page Requests in this session (and they were served)
} zb_ota_status_t;
esp_err_t zb_ota_query(uint64_t ieee);            // read attrs + Image Notify; async, result via hook/status
esp_err_t zb_ota_start(uint64_t ieee, const char *path, bool force); // force: ignore manuf/type mismatch
esp_err_t zb_ota_cancel(void);                    // answer next request with ABORT, close file
void      zb_ota_get(zb_ota_status_t *out);       // snapshot (one session; state IDLE when none)
void      zb_hook_ota(const zb_ota_status_t *s) __attribute__((weak)); // on every state change + each >=1% step

// Tuning, kept across sessions, applied to the running one too. Defaults {64, 0}.
typedef struct {
    uint8_t  block_size;             // ZB_OTA_BLOCK_MIN..ZB_OTA_BLOCK_MAX; also capped by the device's Maximum Data Size
    uint16_t min_block_period_ms;    // server waits this long between Image Block Responses (0 = as fast as the device asks);
                                     // granularity is the 100 ms tick; the device's own Minimum Block Period (request field) is honoured too
} zb_ota_tuning_t;
esp_err_t zb_ota_set_tuning(const zb_ota_tuning_t *t);  // ESP_ERR_INVALID_ARG when block_size out of range
void      zb_ota_get_tuning(zb_ota_tuning_t *t);
// Image Page Request (cmd 0x04), default OFF, kept across sessions. On: a page request is served as a burst of Image Block
// Responses (each <= min(block_size, device Maximum Data Size)) spaced by max(device Response Spacing, min_block_period_ms).
// Off: answered UNSUP_CLUSTER_COMMAND, the device falls back to Image Block Requests.
void      zb_ota_set_page(bool on);
bool      zb_ota_get_page(void);

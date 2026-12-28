// Internal: the flash job and the per-family engines behind include/zb_flash.h.
// zb_flash.c (dispatcher) owns: kind sniffing, CRC-32 + size over the fed bytes, progress, expect_crc32 check API.
// Each engine (zb_flash_ti.c / zb_flash_gecko.c / zb_flash_esp.c) owns its state (j->st, st_size bytes, zeroed).
#pragma once
#include "zb_flash.h"
#include "zb_radio_int.h"

typedef struct {
    size_t st_size;                                        // engine state bytes (calloc'ed by the dispatcher)
    int (*begin)(zb_flash_t *j);                           // 0 ok
    int (*feed)(zb_flash_t *j, const uint8_t *d, size_t n); // 0 ok, < 0 error (set j->chk->err)
    int (*end)(zb_flash_t *j, bool abort);                 // 0 success
} zb_flash_engine_t;

struct zb_flash {
    zb_flash_cfg_t cfg;
    zb_fw_check_t *chk;
    const zb_flash_engine_t *e;
    zb_flash_phase_t phase;
    uint32_t crc;   // running CRC-32 state (dispatcher)
    uint32_t done;  // bytes fed
    void *st;       // engine state
};

extern const zb_flash_engine_t zb_flash_ti, zb_flash_gecko, zb_flash_esp;

// helpers for engines (zb_flash.c)
void zb_flash_set_phase(zb_flash_t *j, zb_flash_phase_t ph);   // + progress callback
int zb_flash_fail(zb_flash_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3))); // sets chk->err, ERROR, returns -1
uint32_t zb_crc32_update(uint32_t crc, const uint8_t *d, size_t n); // IEEE, crc starts at 0 (pre/post inverted inside)
// CRC-32 of the bytes fed so far (equals chk->crc32 at the end). TI compares it with cfg.expect_crc32 before CCFG.
uint32_t zb_flash_crc_now(const zb_flash_t *j);

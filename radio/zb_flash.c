// Radio firmware flashing: job dispatcher (owner: lead). Engines: zb_flash_ti.c, zb_flash_gecko.c, zb_flash_esp.c.
#include "zb_flash_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *zb_fw_type_name(zb_fw_type_t t)
{
    static const char *n[] = {"unknown", "coordinator", "router", "thread", "multipan", "bootloader"};
    return (unsigned)t < sizeof(n) / sizeof(n[0]) ? n[t] : "unknown";
}

const char *zb_fw_kind_name(zb_fw_kind_t k)
{
    static const char *n[] = {"unknown", "hex", "gbl", "bin"};
    return (unsigned)k < sizeof(n) / sizeof(n[0]) ? n[k] : "unknown";
}

const char *zb_flash_phase_name(zb_flash_phase_t p)
{
    static const char *n[] = {"idle", "check", "enter", "erase", "write", "verify", "done", "error"};
    return (unsigned)p < sizeof(n) / sizeof(n[0]) ? n[p] : "error";
}

zb_fw_kind_t zb_fw_kind_sniff(const uint8_t *d, size_t n)
{
    if (n < 16)
        return ZB_FW_KIND_UNKNOWN;
    if (d[0] == ':')
        return ZB_FW_KIND_TI_HEX;
    if (d[0] == 0xEB && d[1] == 0x17 && d[2] == 0xA6 && d[3] == 0x03) // GBL header tag 0x03A617EB (LE)
        return ZB_FW_KIND_SL_GBL;
    if (d[0] == 0xE9)
        return ZB_FW_KIND_ESP_BIN;
    return ZB_FW_KIND_UNKNOWN;
}

uint32_t zb_crc32_update(uint32_t crc, const uint8_t *d, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *d++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

uint32_t zb_flash_crc_now(const zb_flash_t *j) { return j->crc; }

void zb_flash_set_phase(zb_flash_t *j, zb_flash_phase_t ph)
{
    j->phase = ph;
    if (j->cfg.progress)
        j->cfg.progress(j->cfg.ctx, ph, j->done, j->cfg.total);
}

int zb_flash_fail(zb_flash_t *j, const char *fmt, ...)
{
    if (!j->chk->err[0]) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(j->chk->err, sizeof(j->chk->err), fmt, ap);
        va_end(ap);
    }
    zb_flash_set_phase(j, ZB_FLASH_ERROR);
    return -1;
}

static const zb_flash_engine_t *engine_of(zb_fw_kind_t k)
{
    switch (k) {
    case ZB_FW_KIND_TI_HEX: return &zb_flash_ti;
    case ZB_FW_KIND_SL_GBL: return &zb_flash_gecko;
    case ZB_FW_KIND_ESP_BIN: return &zb_flash_esp;
    default: return NULL;
    }
}

zb_flash_t *zb_flash_begin(const zb_flash_cfg_t *cfg, zb_fw_check_t *chk)
{
    memset(chk, 0, sizeof(*chk));
    chk->bl_pin = -1;
    chk->bl_level = -1;
    if (!cfg || (!cfg->io && !cfg->dry_run)) {
        snprintf(chk->err, sizeof(chk->err), "bad config");
        return NULL;
    }
    zb_flash_t *j = calloc(1, sizeof(*j));
    if (!j) {
        snprintf(chk->err, sizeof(chk->err), "out of memory");
        return NULL;
    }
    j->cfg = *cfg;
    j->chk = chk;
    chk->kind = cfg->kind;
    return j; // engine chosen on the first feed (kind may need sniffing)
}

static int start_engine(zb_flash_t *j, const uint8_t *d, size_t n)
{
    if (j->chk->kind == ZB_FW_KIND_UNKNOWN)
        j->chk->kind = zb_fw_kind_sniff(d, n);
    j->e = engine_of(j->chk->kind);
    if (!j->e)
        return zb_flash_fail(j, "unknown file format");
    if (j->e->st_size && !(j->st = calloc(1, j->e->st_size)))
        return zb_flash_fail(j, "out of memory");
    zb_flash_set_phase(j, ZB_FLASH_CHECK);
    return j->e->begin(j);
}

int zb_flash_feed(zb_flash_t *j, const uint8_t *d, size_t n)
{
    if (!j || j->phase == ZB_FLASH_ERROR)
        return -1;
    if (!n)
        return 0;
    if (!j->e) {
        if (n < 16)
            return zb_flash_fail(j, "first chunk too short");
        if (start_engine(j, d, n) < 0)
            return -1;
    }
    j->crc = zb_crc32_update(j->crc, d, n);
    j->done += (uint32_t)n;
    j->chk->size = j->done;
    j->chk->crc32 = j->crc;
    int r = j->e->feed(j, d, n);
    if (r < 0 && j->phase != ZB_FLASH_ERROR)
        zb_flash_fail(j, "write failed");
    else if (r >= 0 && j->cfg.progress && (j->done >> 13) != ((j->done - (uint32_t)n) >> 13))
        j->cfg.progress(j->cfg.ctx, j->phase, j->done, j->cfg.total); // byte progress every 8 KB
    return r < 0 ? -1 : 0;
}

int zb_flash_end(zb_flash_t *j, bool abort)
{
    if (!j)
        return -1;
    int r = -1;
    if (j->e)
        r = j->e->end(j, abort || j->phase == ZB_FLASH_ERROR);
    else if (!abort)
        zb_flash_fail(j, "empty file");
    if (r == 0 && !abort && !j->chk->err[0])
        zb_flash_set_phase(j, ZB_FLASH_DONE);
    else
        r = r ? r : -1;
    free(j->st);
    free(j);
    return r;
}

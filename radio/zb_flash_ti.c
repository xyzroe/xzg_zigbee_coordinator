// TI ROM BSL writer + Intel HEX / CCFG check (owner: task-B).
// HEX is decoded byte by byte (no line buffer), records must be ascending. dry_run = check only (pass 1).
// Write (pass 2): BSL entry on the first data byte, each page erased right before its first write, data sent as
// DOWNLOAD + SEND_DATA streams; the CCFG page (last page of the chip class) is held back in RAM and only written
// in end() after the file checks and expect_crc32 passed. Then CRC32 per region and SEQ_RUN.
// CCFG BL_CONFIG (CC26x2/CC13x2, TI ccfg.h CCFG_O_BL_CONFIG 0x1FD8 = CCFG+0x30): LE bytes
// [BL_ENABLE 0xC5][BL_PIN][BL_LEVEL][BOOTLOADER_ENABLE 0xC5]. CC26x4 (M33): separate CCFG sector 0x50000000,
// BL_CONFIG at +0x28. CC2538: CCA word 0x0027FFD4, top byte = bit4 enable, bit3 level, bits2:0 PA pin.
#include "zb_flash_int.h"
#include <stdlib.h>
#include <string.h>

enum { C_NONE = 0, C_352, C_704, C_1M, C_2538 };
enum { W_352, W_704, W_M33, W_2538, W_N }; // BL_CONFIG candidates (family known only at the end)
static const uint32_t blc_addr[W_N] = {0x57FD8, 0xAFFD8, 0x50000028, 0x27FFD4};
static const char *const fam_name[] = {"", "CC26X2-352K", "CC26X2-704K", "CC2674-1M", "CC2538"};

#define REG_MAX 16
#define BLK 248

typedef struct {
    // HEX decoder
    uint8_t rec[262];
    uint16_t rn;
    uint8_t nib, hv, in_rec, eof, m2538, m26, m33;
    uint32_t base, next; // segment base, lowest acceptable next address
    uint8_t blc[W_N][4], blc_m[W_N];
    // writer
    uint8_t cls, entered, cc2538;
    uint32_t ccfg_pg, pg_sz, erased_to; // erased_to: end of the last erased page
    uint8_t blk[BLK];
    uint32_t baddr, blen, snext; // current stream: block address/length, next stream address
    uint8_t *ccfg;               // held-back CCFG page (lazy)
    uint32_t c_lo, c_hi;
    uint8_t nreg, reg_over, started;
    struct { uint32_t a, n, crc; } reg[REG_MAX];
} st_t;

// ---------------------------------------------------------------- chip class
static int chip_class(const char *c)
{
    if (!c || strncmp(c, "CC", 2) || strlen(c) < 6)
        return C_NONE;
    if (!strncmp(c, "CC2538", 6))
        return C_2538;
    if (!strncmp(c, "CC2674", 6) || !strncmp(c, "CC26x4", 6) || !strncmp(c, "CC1354", 6) || !strncmp(c, "CC2654", 6))
        return C_1M;
    if (strncmp(c + 2, "2652", 4) && strncmp(c + 2, "1352", 4) && strncmp(c + 2, "2642", 4) && strncmp(c + 2, "1312", 4))
        return C_NONE;
    return strlen(c) >= 8 && c[7] == '7' ? C_704 : C_352;
}

// ---------------------------------------------------------------- BSL packets
static uint8_t sum8(const uint8_t *d, size_t n)
{
    uint8_t s = 0;
    while (n--)
        s += *d++;
    return s;
}

static int wait_ack(const zb_radio_io_t *io, int ms) // 1 ACK, 0 NACK, -1 timeout
{
    int64_t dl = zr_now_ms() + ms;
    for (int b; (b = zr_rd(io, dl)) >= 0;)
        if (b == 0xCC || b == 0x33)
            return b == 0xCC;
    return -1;
}

// cmd + payload (n <= 253) -> ACK; rsp != NULL: read [size][chk][data] (<= 4 bytes kept) and ACK it.
static int bsl(const zb_radio_io_t *io, uint8_t cmd, const uint8_t *p, size_t n, uint8_t *rsp, int ms)
{
    uint8_t h[3] = {(uint8_t)(n + 3), (uint8_t)(cmd + sum8(p, n)), cmd};
    if (io->write(io->ctx, h, 3) < 0 || (n && io->write(io->ctx, p, n) < 0) || wait_ack(io, ms) != 1)
        return -1;
    if (!rsp)
        return 0;
    int64_t dl = zr_now_ms() + 1500;
    int size;
    while ((size = zr_rd(io, dl)) == 0) {
    }
    int chk = zr_rd(io, dl), got = 0;
    uint8_t s = 0;
    if (size < 3 || size > 16 || chk < 0)
        return -1;
    for (int i = 0; i < size - 2; i++) {
        int b = zr_rd(io, dl);
        if (b < 0)
            return -1;
        s += (uint8_t)b;
        if (got < 4)
            rsp[got++] = (uint8_t)b;
    }
    static const uint8_t ack[2] = {0x00, 0xCC};
    io->write(io->ctx, ack, 2);
    return s == (uint8_t)chk ? got : -1;
}

static bool bsl_ok(const zb_radio_io_t *io)
{
    uint8_t st[4];
    return bsl(io, 0x23, NULL, 0, st, 2000) >= 1 && st[0] == 0x40;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = (uint8_t)v;
}

static int bsl_erase(zb_flash_t *j, uint32_t a)
{
    st_t *s = j->st;
    uint8_t p[8];
    be32(p, a);
    be32(p + 4, s->pg_sz);
    zb_flash_set_phase(j, ZB_FLASH_ERASE);
    if (bsl(j->cfg.io, 0x26, p, s->cc2538 ? 8 : 4, NULL, 10000) < 0 || !bsl_ok(j->cfg.io))
        return zb_flash_fail(j, "ti: erase 0x%05X failed", (unsigned)a);
    zb_flash_set_phase(j, ZB_FLASH_WRITE);
    return 0;
}

static int bsl_write(zb_flash_t *j, uint32_t a, const uint8_t *d, uint32_t n) // a, n multiples of 4
{
    const zb_radio_io_t *io = j->cfg.io;
    uint8_t p[8];
    be32(p, a);
    be32(p + 4, n);
    if (bsl(io, 0x21, p, 8, NULL, 2000) < 0 || !bsl_ok(io))
        return zb_flash_fail(j, "ti: download 0x%05X failed", (unsigned)a);
    for (uint32_t o = 0; o < n; o += BLK) {
        uint32_t c = n - o < BLK ? n - o : BLK;
        if (bsl(io, 0x24, d + o, c, NULL, 5000) < 0 || !bsl_ok(io))
            return zb_flash_fail(j, "ti: write 0x%05X failed", (unsigned)(a + o));
    }
    return 0;
}

// ---------------------------------------------------------------- write streams
static int enter(zb_flash_t *j)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    zb_flash_set_phase(j, ZB_FLASH_ENTER);
    if (!zb_radio_seq_run(io, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_BSL))
        return zb_flash_fail(j, "ti: BSL lines not wired");
    zr_drain(io);
    static const uint8_t sync[2] = {0x55, 0x55};
    io->write(io->ctx, sync, 2);
    uint8_t id[4];
    if (wait_ack(io, 2500) != 1 || bsl(io, 0x28, NULL, 0, id, 2000) < 4 || !bsl_ok(io))
        return zb_flash_fail(j, "ti: no BSL answer");
    uint32_t cid = (uint32_t)id[2] << 8 | id[3];
    if ((cid == 0xB964 || cid == 0xB965) != s->cc2538)
        return zb_flash_fail(j, "ti: BSL chip id %04X does not match %s", (unsigned)cid, j->cfg.chip);
    s->entered = 1;
    zb_flash_set_phase(j, ZB_FLASH_WRITE);
    return 0;
}

static int flush(zb_flash_t *j) // send the current block (padded to 4 with 0xFF)
{
    st_t *s = j->st;
    if (!s->blen)
        return 0;
    while (s->blen & 3)
        s->blk[s->blen++] = 0xFF;
    uint32_t end = s->baddr + s->blen;
    while (s->erased_to < end) { // erase every page the block touches, before writing it
        uint32_t pg = s->erased_to > s->baddr ? s->erased_to : s->baddr / s->pg_sz * s->pg_sz;
        if (bsl_erase(j, pg) < 0)
            return -1;
        s->erased_to = pg + s->pg_sz;
    }
    if (bsl_write(j, s->baddr, s->blk, s->blen) < 0)
        return -1;
    s->baddr = end;
    s->blen = 0;
    return 0;
}

static void reg_add(st_t *s, uint32_t a, const uint8_t *d, uint32_t n) // verify regions, CRC on the fly
{
    if (!s->nreg || s->reg[s->nreg - 1].a + s->reg[s->nreg - 1].n != a) {
        if (s->nreg == REG_MAX) {
            s->reg_over = 1;
            return;
        }
        s->reg[s->nreg].a = a, s->reg[s->nreg].n = 0, s->reg[s->nreg++].crc = 0;
    }
    s->reg[s->nreg - 1].n += n;
    s->reg[s->nreg - 1].crc = zb_crc32_update(s->reg[s->nreg - 1].crc, d, n);
}

static int put(zb_flash_t *j, uint32_t a, const uint8_t *d, uint32_t n) // one data record (ascending)
{
    st_t *s = j->st;
    if (!s->entered && enter(j) < 0)
        return -1;
    uint32_t cend = s->ccfg_pg + s->pg_sz;
    if (a + n > cend)
        return zb_flash_fail(j, "ti: data 0x%05X beyond %s flash", (unsigned)(a + n), j->cfg.chip);
    for (; n; a++, d++, n--) {
        if (a >= s->ccfg_pg) { // held back until end()
            if (!s->ccfg) {
                if (flush(j) < 0)
                    return -1;
                if (!(s->ccfg = malloc(s->pg_sz)))
                    return zb_flash_fail(j, "out of memory");
                memset(s->ccfg, 0xFF, s->pg_sz);
                s->c_lo = a - s->ccfg_pg;
            }
            s->ccfg[a - s->ccfg_pg] = *d;
            s->c_hi = a - s->ccfg_pg + 1;
            continue;
        }
        if (!s->started || a > s->snext + 16) { // gap: new stream at a & ~3 (beyond the padded old end)
            if (flush(j) < 0)
                return -1;
            s->baddr = s->snext = a & ~3u;
            s->started = 1;
        }
        while (s->snext < a) { // small gap / alignment: fill with 0xFF
            uint8_t ff = 0xFF;
            reg_add(s, s->snext++, &ff, 1);
            s->blk[s->blen++] = 0xFF;
            if (s->blen == BLK && flush(j) < 0)
                return -1;
        }
        reg_add(s, a, d, 1);
        s->snext = a + 1;
        s->blk[s->blen++] = *d;
        if (s->blen == BLK && flush(j) < 0)
            return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- HEX records
static int record(zb_flash_t *j)
{
    st_t *s = j->st;
    uint8_t *r = s->rec, t = r[3];
    if (s->rn < 5 || s->rn != r[0] + 5u || sum8(r, s->rn))
        return zb_flash_fail(j, "HEX bad record / checksum");
    if (s->eof)
        return zb_flash_fail(j, "HEX data after EOF");
    uint32_t off = (uint32_t)r[1] << 8 | r[2];
    switch (t) {
    case 0: {
        uint32_t a = s->base + off, n = r[0], e = a + n;
        if (!n)
            return 0;
        if (a < s->next)
            return zb_flash_fail(j, "HEX not sorted (0x%05X)", (unsigned)a);
        s->next = e;
        if (a >= 0x200000 && e <= 0x280000)
            s->m2538 = 1;
        else if (e <= 0x100000)
            s->m26 = 1;
        else if (a >= 0x50000000 && e <= 0x50000800)
            s->m33 = 1;
        else
            return zb_flash_fail(j, "HEX data beyond flash (0x%X)", (unsigned)a);
        if (s->m2538 && (s->m26 || s->m33))
            return zb_flash_fail(j, "HEX mixes CC2538 and CC26xx ranges");
        zb_fw_check_t *c = j->chk;
        if (!s->m33 || a < 0x50000000) {
            if (!c->hi || a < c->lo)
                c->lo = a;
            if (e > c->hi)
                c->hi = e;
        }
        for (int w = 0; w < W_N; w++) // capture BL_CONFIG candidates
            for (int k = 0; k < 4; k++)
                if (blc_addr[w] + k >= a && blc_addr[w] + k < e) {
                    s->blc[w][k] = r[4 + blc_addr[w] + k - a];
                    s->blc_m[w] |= 1 << k;
                }
        return j->cfg.dry_run ? 0 : put(j, a, r + 4, n);
    }
    case 1: s->eof = 1; return 0;
    case 2:
    case 4:
        if (r[0] != 2)
            return zb_flash_fail(j, "HEX bad address record");
        s->base = ((uint32_t)r[4] << 8 | r[5]) << (t == 2 ? 4 : 16);
        return 0;
    case 3:
    case 5: return 0;
    default: return zb_flash_fail(j, "HEX record type %u", t);
    }
}

static int hexval(int ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    ch |= 0x20;
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
}

// ---------------------------------------------------------------- checks
static int check(zb_flash_t *j) // final file checks: 0 ok, -1 refused (chk->err)
{
    st_t *s = j->st;
    zb_fw_check_t *c = j->chk;
    if (!s->m26 && !s->m2538 && !s->m33)
        return zb_flash_fail(j, "HEX has no data");
    int f = s->m2538 ? C_2538 : (s->m33 || c->hi > 0xB0000) ? C_1M : c->hi > 0x58000 ? C_704 : C_352;
    snprintf(c->family, sizeof(c->family), "%s", fam_name[f]);
    int w = f == C_2538 ? W_2538 : f == C_1M ? W_M33 : f == C_704 ? W_704 : W_352;
    if ((s->blc_m[w] | (f == C_2538 ? 7 : 0)) != 0xF) // CC2538: only the top byte matters
        return zb_flash_fail(j, f == C_2538 ? "no CCA (bootloader config) in file" : "no CCFG in file");
    const uint8_t *b = s->blc[w];
    int want_lvl = j->cfg.bl_level < 0 ? 0 : j->cfg.bl_level;
    if (f == C_2538) {
        c->bl_enabled = b[3] & 0x10;
        c->bl_level = (b[3] >> 3) & 1;
        c->bl_pin = b[3] & 7;
    } else {
        c->bl_enabled = b[0] == 0xC5 && b[3] == 0xC5;
        c->bl_pin = b[1] > 63 ? 63 : (int8_t)b[1];
        c->bl_level = b[2] & 1;
    }
    if (!c->bl_enabled)
        return zb_flash_fail(j, "file disables the ROM bootloader");
    int want_pin = j->cfg.bl_pin < 0 ? 15 : j->cfg.bl_pin;
    if (f != C_2538 && b[1] != want_pin)
        return zb_flash_fail(j, "BL pin %u, expected %d", b[1], want_pin);
    if (c->bl_level != want_lvl)
        snprintf(c->warn, sizeof(c->warn), "BL level %d (expected %d)", c->bl_level, want_lvl);
    int cc = chip_class(j->cfg.chip);
    if (!cc) {
        if (!c->warn[0])
            snprintf(c->warn, sizeof(c->warn), "chip unknown, file is %s", c->family);
    } else if (cc != f) {
        if (!j->cfg.force)
            return zb_flash_fail(j, "file is %s, chip %s", c->family, j->cfg.chip);
        snprintf(c->warn, sizeof(c->warn), "forced: file %s on %s", c->family, j->cfg.chip);
    }
    return 0;
}

// ---------------------------------------------------------------- engine
static int begin(zb_flash_t *j)
{
    st_t *s = j->st;
    if (j->cfg.dry_run)
        return 0;
    s->cls = (uint8_t)chip_class(j->cfg.chip);
    if (!s->cls)
        return zb_flash_fail(j, "ti: chip unknown, identify it first");
    if (s->cls == C_1M)
        return zb_flash_fail(j, "ti: CC26x4 writing not supported yet");
    s->cc2538 = s->cls == C_2538;
    s->pg_sz = s->cc2538 ? 0x800 : 0x2000;
    s->ccfg_pg = (s->cc2538 ? 0x280000 : s->cls == C_704 ? 0xB0000 : 0x58000) - s->pg_sz;
    s->erased_to = 0;
    return 0;
}

static int feed(zb_flash_t *j, const uint8_t *d, size_t n)
{
    st_t *s = j->st;
    for (size_t i = 0; i < n; i++) {
        int ch = d[i];
        if (ch == ':') {
            if (s->in_rec)
                return zb_flash_fail(j, "HEX syntax");
            s->in_rec = 1, s->rn = 0, s->nib = 0;
        } else if (ch == '\r' || ch == '\n') {
            if (s->in_rec) {
                s->in_rec = 0;
                if (s->nib || record(j) < 0)
                    return s->nib ? zb_flash_fail(j, "HEX syntax") : -1;
            }
        } else if (s->in_rec) {
            int v = hexval(ch);
            if (v < 0 || s->rn >= sizeof(s->rec))
                return zb_flash_fail(j, "HEX syntax");
            s->hv = (uint8_t)(s->hv << 4 | v);
            if ((s->nib ^= 1) == 0)
                s->rec[s->rn++] = s->hv;
        } else if (ch != ' ' && ch != '\t' && ch != 0x1A) {
            return zb_flash_fail(j, "HEX syntax");
        }
    }
    return 0;
}

static int verify(zb_flash_t *j)
{
    st_t *s = j->st;
    zb_flash_set_phase(j, ZB_FLASH_VERIFY);
    for (int i = 0; i < s->nreg; i++) {
        uint8_t p[12] = {0}, r[4];
        be32(p, s->reg[i].a);
        be32(p + 4, s->reg[i].n);
        if (bsl(j->cfg.io, 0x27, p, s->cc2538 ? 8 : 12, r, 10000) < 4 || !bsl_ok(j->cfg.io))
            return zb_flash_fail(j, "ti: CRC read failed");
        uint32_t got = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
        if (got != s->reg[i].crc)
            return zb_flash_fail(j, "ti: verify failed at 0x%05X", (unsigned)s->reg[i].a);
    }
    if (s->reg_over && !j->chk->warn[0])
        snprintf(j->chk->warn, sizeof(j->chk->warn), "verified the first %d regions only", REG_MAX);
    return 0;
}

static int end(zb_flash_t *j, bool abort)
{
    st_t *s = j->st;
    int r = -1;
    if (abort)
        goto out; // leave the chip in the BSL; CCFG was not touched
    if (s->in_rec && (s->nib || record(j) < 0)) { // last line without newline
        zb_flash_fail(j, "HEX syntax");
        goto out;
    }
    if (!s->eof || check(j) < 0) {
        if (!s->eof)
            zb_flash_fail(j, "HEX has no EOF record");
        goto out;
    }
    if (j->cfg.dry_run) {
        r = 0;
        goto out;
    }
    if (j->cfg.expect_crc32 && zb_flash_crc_now(j) != j->cfg.expect_crc32) {
        zb_flash_fail(j, "file changed between passes (crc)");
        goto out;
    }
    if (flush(j) < 0)
        goto out;
    if (!s->ccfg) {
        zb_flash_fail(j, "ti: CCFG not at the last page of %s", j->cfg.chip);
        goto out;
    }
    uint32_t lo = s->c_lo & ~3u, hi = (s->c_hi + 3) & ~3u;
    // the bytes that really land in the chip's BL_CONFIG (a forced size class puts app data there): must keep the ROM BSL
    const uint8_t *bc = s->ccfg + (s->cc2538 ? 0x7D4 : s->pg_sz - 0x28);
    int want_pin = j->cfg.bl_pin < 0 ? 15 : j->cfg.bl_pin;
    if (s->cc2538 ? !(bc[3] & 0x10) : (bc[0] != 0xC5 || bc[3] != 0xC5 || bc[1] != want_pin)) {
        zb_flash_fail(j, "ti: CCFG of %s would disable the bootloader", j->cfg.chip);
        goto out;
    }
    if (s->erased_to > s->ccfg_pg) { // should be impossible: CCFG page touched by a normal stream
        zb_flash_fail(j, "ti: CCFG page order");
        goto out;
    }
    if (bsl_erase(j, s->ccfg_pg) < 0 || bsl_write(j, s->ccfg_pg + lo, s->ccfg + lo, hi - lo) < 0)
        goto out;
    reg_add(s, s->ccfg_pg + lo, s->ccfg + lo, hi - lo);
    if (verify(j) < 0)
        goto out;
    if (!zb_radio_seq_run(j->cfg.io, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_RUN)) {
        static const uint8_t rst[3] = {3, 0x25, 0x25}; // BSL COMMAND_RESET
        j->cfg.io->write(j->cfg.io->ctx, rst, 3);
        wait_ack(j->cfg.io, 500);
    }
    r = 0;
out:
    free(s->ccfg);
    s->ccfg = NULL;
    return r;
}

const zb_flash_engine_t zb_flash_ti = {sizeof(st_t), begin, feed, end};

// Espressif ROM loader: image check + SLIP FLASH_BEGIN/DATA/END + SPI_FLASH_MD5 (esptool serial protocol, ROM only:
// no stub, no compression). Merged image (bootloader at 0) -> offset 0; app image (app_desc at 0x20) -> app_offset.
#include "zb_flash_int.h"
#include <stdio.h>
#include <string.h>

#define BLK 0x400
#define C_FLASH_BEGIN 0x02
#define C_FLASH_DATA 0x03
#define C_FLASH_END 0x04
#define C_SYNC 0x08
#define C_SPI_ATTACH 0x0D
#define C_CHANGE_BAUD 0x0F
#define C_FLASH_MD5 0x13
#define FAST_BAUD 460800

typedef struct {
    uint32_t a, b, c, d, len;
    uint8_t buf[64];
} md5_t;

typedef struct {
    md5_t md5;
    uint32_t off, nblk, seq;
    uint16_t bpos;
    bool started;
    uint8_t blk[BLK];
    uint8_t pkt[16 + BLK + 8]; // command payload (FLASH_DATA header + block)
    uint8_t rsp[48];
} st_t;

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// ---------------------------------------------------------------- MD5 (RFC 1321)
static uint32_t rol(uint32_t x, int c) { return x << c | x >> (32 - c); }

static void md5_block(md5_t *m, const uint8_t *p)
{
    static const uint8_t r[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    static const uint32_t k[64] = { // floor(|sin(i+1)| * 2^32)
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    uint32_t w[16], a = m->a, b = m->b, c = m->c, d = m->d;
    for (int i = 0; i < 16; i++)
        w[i] = le32(p + 4 * i);
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        f += a + k[i] + w[g];
        a = d;
        d = c;
        c = b;
        b += rol(f, r[(i >> 4) * 4 + (i & 3)]);
    }
    m->a += a;
    m->b += b;
    m->c += c;
    m->d += d;
}

static void md5_init(md5_t *m)
{
    m->a = 0x67452301;
    m->b = 0xefcdab89;
    m->c = 0x98badcfe;
    m->d = 0x10325476;
    m->len = 0;
}

static void md5_update(md5_t *m, const uint8_t *d, size_t n)
{
    while (n--) {
        m->buf[m->len++ & 63] = *d++;
        if (!(m->len & 63))
            md5_block(m, m->buf);
    }
}

static void md5_final(md5_t *m, uint8_t out[16])
{
    uint32_t bits = m->len * 8;
    static const uint8_t pad = 0x80, z = 0;
    md5_update(m, &pad, 1);
    while ((m->len & 63) != 56)
        md5_update(m, &z, 1);
    uint8_t l[8] = {0};
    put32(l, bits);
    md5_update(m, l, 8);
    put32(out, m->a);
    put32(out + 4, m->b);
    put32(out + 8, m->c);
    put32(out + 12, m->d);
}

// ---------------------------------------------------------------- SLIP commands
static int slip_out(const zb_radio_io_t *io, const uint8_t *d, size_t n, bool last)
{
    uint8_t o[64];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (k > sizeof(o) - 2) {
            if (io->write(io->ctx, o, k) < 0)
                return -1;
            k = 0;
        }
        if (d[i] == 0xC0) {
            o[k++] = 0xDB;
            o[k++] = 0xDC;
        } else if (d[i] == 0xDB) {
            o[k++] = 0xDB;
            o[k++] = 0xDD;
        } else {
            o[k++] = d[i];
        }
    }
    if (last)
        o[k++] = 0xC0;
    return k ? io->write(io->ctx, o, k) : 0;
}

// Sends cmd with payload p[0..n), waits for its response. Returns the response data length (status removed is
// up to the caller), -1 timeout / error status. *val = the 32-bit value field.
static int cmd(zb_flash_t *j, uint8_t op, const uint8_t *p, uint16_t n, uint32_t chk, int ms, uint32_t *val)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    uint8_t h[9] = {0xC0, 0x00, op, (uint8_t)n, (uint8_t)(n >> 8)};
    put32(h + 5, chk);
    if (io->write(io->ctx, h, 1) < 0 || slip_out(io, h + 1, 8, false) < 0 || slip_out(io, p, n, true) < 0)
        return -1;
    int len = -1; // -1 = waiting for the start of a frame
    bool esc = false;
    for (int64_t dl = zr_now_ms() + ms;;) {
        int c = zr_rd(io, dl);
        if (c < 0)
            return -1;
        if (c == 0xC0) {
            if (len >= 8 && s->rsp[0] == 0x01 && s->rsp[1] == op) {
                int dn = len - 8;
                if (val)
                    *val = le32(s->rsp + 4);
                // status: ROM sends 4 status bytes (2 on a stub); MD5 = 32 hex chars (or 16 raw bytes) before them
                int at = op == C_FLASH_MD5 ? (dn >= 34 ? 32 : 16) : 0;
                if (dn < at + 2 || s->rsp[8 + at])
                    return -1;
                return dn;
            }
            len = 0;
            esc = false;
            continue;
        }
        if (len < 0)
            continue;
        if (esc) {
            c = c == 0xDC ? 0xC0 : c == 0xDD ? 0xDB : c;
            esc = false;
        } else if (c == 0xDB) {
            esc = true;
            continue;
        }
        if (len < (int)sizeof(s->rsp))
            s->rsp[len++] = (uint8_t)c;
    }
}

static bool sync(zb_flash_t *j)
{
    uint8_t p[36] = {0x07, 0x07, 0x12, 0x20};
    memset(p + 4, 0x55, 32);
    for (int i = 0; i < 8; i++) {
        if (cmd(j, C_SYNC, p, sizeof(p), 0, 150, NULL) >= 0) {
            zr_delay(j->cfg.io, 50);
            zr_drain(j->cfg.io); // the ROM answers SYNC several times
            return true;
        }
    }
    return false;
}

static int enter(zb_flash_t *j)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    uint8_t p[20] = {0};
    if (!j->cfg.total)
        return zb_flash_fail(j, "file size unknown");
    zb_flash_set_phase(j, ZB_FLASH_ENTER);
    zb_radio_seq_run(io, ZB_RADIO_ZBOSS, ZB_RADIO_SEQ_BSL);
    if (io->set_baud)
        io->set_baud(io->ctx, 115200);
    zr_drain(io);
    if (!sync(j))
        return zb_flash_fail(j, "no ROM bootloader");
    if (cmd(j, C_SPI_ATTACH, p, 8, 0, 3000, NULL) < 0)
        return zb_flash_fail(j, "SPI_ATTACH failed");
    put32(p, FAST_BAUD);
    if (io->set_baud && cmd(j, C_CHANGE_BAUD, p, 8, 0, 1000, NULL) >= 0) {
        bool ok = io->set_baud(io->ctx, FAST_BAUD);
        zr_delay(io, 50);
        if (!ok || !sync(j)) { // stay at 115200
            if (ok)
                io->set_baud(io->ctx, 115200);
            if (!sync(j))
                return zb_flash_fail(j, "ROM lost after baud change");
        }
    }
    s->nblk = (j->cfg.total + BLK - 1) / BLK;
    zb_flash_set_phase(j, ZB_FLASH_ERASE);
    put32(p, j->cfg.total);
    put32(p + 4, s->nblk);
    put32(p + 8, BLK);
    put32(p + 12, s->off);
    put32(p + 16, 0); // not encrypted (ESP32-S2+ ROM wants the 5th word)
    int ms = 5000 + (int)(j->cfg.total / 40); // erase time ~ 25 s/MB worst case
    if (cmd(j, C_FLASH_BEGIN, p, 20, 0, ms, NULL) < 0)
        return zb_flash_fail(j, "FLASH_BEGIN failed");
    s->started = true;
    zb_flash_set_phase(j, ZB_FLASH_WRITE);
    return 0;
}

static int send_blk(zb_flash_t *j)
{
    st_t *s = j->st;
    if (s->bpos < BLK)
        memset(s->blk + s->bpos, 0xFF, BLK - s->bpos);
    if (s->seq >= s->nblk)
        return zb_flash_fail(j, "file longer than announced");
    uint8_t x = 0xEF;
    for (int i = 0; i < BLK; i++)
        x ^= s->blk[i];
    memset(s->pkt, 0, 16);
    put32(s->pkt, BLK);
    put32(s->pkt + 4, s->seq);
    memcpy(s->pkt + 16, s->blk, BLK);
    for (int t = 0; t < 3; t++)
        if (cmd(j, C_FLASH_DATA, s->pkt, 16 + BLK, x, 3000, NULL) >= 0) {
            s->seq++;
            s->bpos = 0;
            zb_flash_set_phase(j, ZB_FLASH_WRITE); // progress
            return 0;
        }
    return zb_flash_fail(j, "FLASH_DATA block %lu failed", (unsigned long)s->seq);
}

// Image header rules (§4); needs the first 0x24 bytes in s->blk.
static int check_hdr(zb_flash_t *j)
{
    st_t *s = j->st;
    zb_fw_check_t *c = j->chk;
    const uint8_t *h = s->blk;
    if (h[0] != 0xE9)
        return zb_flash_fail(j, "not an ESP image");
    c->esp_chip_id = (uint16_t)(h[12] | h[13] << 8);
    c->esp_merged = le32(h + 0x20) != 0xABCD5432u;
    s->off = c->esp_merged ? 0 : (j->cfg.app_offset ? j->cfg.app_offset : 0x10000);
    c->lo = s->off;
    c->hi = s->off + (j->cfg.total ? j->cfg.total : 0);
    const char *nm = zb_radio_esp_chip_name(c->esp_chip_id);
    if (nm)
        snprintf(c->family, sizeof(c->family), "%s", nm);
    else
        snprintf(c->family, sizeof(c->family), "ESP chip %u", c->esp_chip_id);
    bool known = j->cfg.chip && j->cfg.chip[0];
    // another chip's image never runs, and its bootloader at 0x0 replaces the radio's own: refused even with force
    if (known && nm && strcmp(nm, j->cfg.chip))
        return zb_flash_fail(j, "image is for %s, radio is %s", nm, j->cfg.chip);
    if (!nm && (known || !j->cfg.force))
        return zb_flash_fail(j, known ? "unknown ESP chip id %u, radio is %s" : "unknown ESP chip id %u (force to allow)",
                             c->esp_chip_id, known ? j->cfg.chip : "");
    if (!j->cfg.chip || !j->cfg.chip[0])
        snprintf(c->warn, sizeof(c->warn), "radio chip unknown");
    else if (!c->esp_merged)
        snprintf(c->warn, sizeof(c->warn), "app image, written at 0x%lx", (unsigned long)s->off);
    return 0;
}

static int begin(zb_flash_t *j)
{
    md5_init(&((st_t *)j->st)->md5);
    return 0;
}

static int feed(zb_flash_t *j, const uint8_t *d, size_t n)
{
    st_t *s = j->st;
    uint32_t pos = j->done - (uint32_t)n; // file offset of d[0]
    md5_update(&s->md5, d, n);
    for (size_t i = 0; i < n; i++, pos++) {
        if (pos == 0x8001 && j->chk->esp_merged && !(d[i] == 0x50 && s->bpos && s->blk[s->bpos - 1] == 0xAA))
            return zb_flash_fail(j, "merged image without partition table at 0x8000");
        s->blk[s->bpos++] = d[i];
        if (pos == 0x23 && check_hdr(j) < 0)
            return -1;
        if (pos == 0x23 && !j->cfg.dry_run && enter(j) < 0)
            return -1;
        if (s->bpos == BLK) {
            if (j->cfg.dry_run)
                s->bpos = 0;
            else if (send_blk(j) < 0)
                return -1;
        }
    }
    return 0;
}

static int end(zb_flash_t *j, bool abort)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    if (abort)
        return -1; // the ROM stays: flash again
    if (j->done < 0x24)
        return zb_flash_fail(j, "truncated ESP image");
    if (j->cfg.dry_run)
        return 0;
    if (j->cfg.total && j->done != j->cfg.total)
        return zb_flash_fail(j, "size %lu != announced %lu", (unsigned long)j->done, (unsigned long)j->cfg.total);
    if (s->bpos && send_blk(j) < 0)
        return -1;
    zb_flash_set_phase(j, ZB_FLASH_VERIFY);
    uint8_t p[16] = {0}, want[16];
    md5_final(&s->md5, want);
    put32(p, s->off);
    put32(p + 4, j->done);
    int n = cmd(j, C_FLASH_MD5, p, 16, 0, 8000 + (int)(j->done / 50), NULL);
    if (n < 0)
        return zb_flash_fail(j, "SPI_FLASH_MD5 failed");
    uint8_t got[16];
    if (n >= 34) { // ROM: 32 hex chars
        for (int i = 0; i < 16; i++) {
            unsigned v = 0;
            for (int k = 0; k < 2; k++) {
                uint8_t ch = s->rsp[8 + 2 * i + k];
                v = v << 4 | (ch <= '9' ? ch - '0' : (ch | 0x20) - 'a' + 10);
            }
            got[i] = (uint8_t)v;
        }
    } else {
        memcpy(got, s->rsp + 8, 16);
    }
    if (memcmp(got, want, 16))
        return zb_flash_fail(j, "MD5 mismatch after write");
    put32(p, 1); // FLASH_END, stay in the loader; the reset line runs the app
    cmd(j, C_FLASH_END, p, 4, 0, 1000, NULL);
    if (!zb_radio_seq_run(io, ZB_RADIO_ZBOSS, ZB_RADIO_SEQ_RUN)) {
        put32(p, 0); // no lines: let the ROM reboot
        cmd(j, C_FLASH_END, p, 4, 0, 500, NULL);
    }
    if (j->cfg.app_baud > 0 && io->set_baud)
        io->set_baud(io->ctx, j->cfg.app_baud);
    return 0;
}

const zb_flash_engine_t zb_flash_esp = {sizeof(st_t), begin, feed, end};

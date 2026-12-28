// Host tests for the Espressif ROM engine (zb_flash_esp.c): synthetic images + a fake ROM loader (SLIP).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_flash.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

typedef struct {
    uint8_t out[8192];
    int on, op;
    uint8_t fr[1200];
    int fn;
    bool in, esc;
    int syncs, begins, datas, md5s, ends, bad_ck, baud;
    uint32_t off, size;
    bool corrupt;
    char md5hex[33];
    uint8_t flash[0x30000];
} rom_t;

static void slip(rom_t *r, const uint8_t *d, int n)
{
    if (r->op) { // compact
        memmove(r->out, r->out + r->op, (size_t)(r->on - r->op));
        r->on -= r->op;
        r->op = 0;
    }
    if (r->on + 2 * n + 2 > (int)sizeof(r->out)) {
        printf("fake rom: output overflow\n");
        return;
    }
    r->out[r->on++] = 0xC0;
    for (int i = 0; i < n; i++) {
        if (d[i] == 0xC0 || d[i] == 0xDB) {
            r->out[r->on++] = 0xDB;
            r->out[r->on++] = d[i] == 0xC0 ? 0xDC : 0xDD;
        } else
            r->out[r->on++] = d[i];
    }
    r->out[r->on++] = 0xC0;
}
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void reply(rom_t *r, uint8_t op, const uint8_t *data, int dn)
{
    uint8_t p[64] = {0x01, op, (uint8_t)(dn + 4), 0};
    if (dn)
        memcpy(p + 8, data, (size_t)dn);
    memset(p + 8 + dn, 0, 4); // ROM: 4 status bytes, 0 = ok
    slip(r, p, 12 + dn);
}

static void frame(rom_t *r)
{
    if (r->fn < 8 || r->fr[0] != 0)
        return;
    uint8_t op = r->fr[1];
    const uint8_t *d = r->fr + 8;
    switch (op) {
    case 0x08:
        r->syncs++;
        reply(r, op, NULL, 0);
        reply(r, op, NULL, 0);
        break;
    case 0x02:
        r->begins++;
        r->size = le32(d);
        r->off = le32(d + 12);
        reply(r, op, NULL, 0);
        break;
    case 0x03: {
        uint32_t n = le32(d), seq = le32(d + 4);
        uint8_t x = 0xEF;
        for (uint32_t i = 0; i < n; i++)
            x ^= d[16 + i];
        if (x != (uint8_t)le32(r->fr + 4)) {
            r->bad_ck++;
            break; // no answer -> engine retries / fails
        }
        uint32_t a = r->off + seq * 0x400;
        if (a + n <= sizeof(r->flash))
            memcpy(r->flash + a, d + 16, n);
        r->datas++;
        reply(r, op, NULL, 0);
        break;
    }
    case 0x13: {
        r->md5s++;
        char h[33];
        memcpy(h, r->md5hex, 33);
        if (r->corrupt)
            h[0] = h[0] == '0' ? '1' : '0';
        reply(r, op, (const uint8_t *)h, 32);
        break;
    }
    case 0x04: r->ends++; reply(r, op, NULL, 0); break;
    default: reply(r, op, NULL, 0); break;
    }
}

static int r_write(void *ctx, const uint8_t *d, size_t n)
{
    rom_t *r = ctx;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (b == 0xC0) {
            if (r->in && r->fn)
                frame(r);
            r->in = true;
            r->fn = 0;
            continue;
        }
        if (r->esc) {
            b = b == 0xDC ? 0xC0 : 0xDB;
            r->esc = false;
        } else if (b == 0xDB) {
            r->esc = true;
            continue;
        }
        if (r->fn < (int)sizeof(r->fr))
            r->fr[r->fn++] = b;
    }
    return (int)n;
}
static int r_read(void *ctx, uint8_t *d, size_t max, int to)
{
    rom_t *r = ctx;
    int n = r->on - r->op;
    if (n <= 0) {
        r->on = r->op = 0;
        return 0;
    }
    if (n > (int)max)
        n = (int)max;
    memcpy(d, r->out + r->op, (size_t)n);
    r->op += n;
    return n;
}
static bool r_line(void *ctx, zb_radio_line_t l, int s) { return true; }
static bool r_baud(void *ctx, int b)
{
    ((rom_t *)ctx)->baud = b;
    return true;
}
static void r_delay(void *ctx, int ms) {}

static uint8_t img[0x20000];
static int mk(uint16_t chip, bool app, int len)
{
    for (int i = 0; i < len; i++)
        img[i] = (uint8_t)(i * 13 + (i >> 8));
    img[0] = 0xE9;
    img[1] = 3;
    img[12] = (uint8_t)chip;
    img[13] = (uint8_t)(chip >> 8);
    if (app) {
        img[0x20] = 0x32, img[0x21] = 0x54, img[0x22] = 0xCD, img[0x23] = 0xAB;
    } else if (len > 0x8001) {
        img[0x20] = 0;
        img[0x8000] = 0xAA, img[0x8001] = 0x50;
    }
    return len;
}

// MD5 reference from the system tool (independent of the engine's own MD5)
static void md5ref(int len, char out[33])
{
    FILE *f = fopen("/tmp/zbfw_esp_test.bin", "wb");
    fwrite(img, 1, (size_t)len, f);
    fclose(f);
    FILE *p = popen("(md5sum /tmp/zbfw_esp_test.bin 2>/dev/null || md5 -q /tmp/zbfw_esp_test.bin) | cut -c1-32", "r");
    out[0] = 0;
    if (p) {
        if (!fgets(out, 33, p))
            out[0] = 0;
        pclose(p);
    }
}

typedef struct {
    int r_feed, r_end;
    zb_fw_check_t chk;
} res_t;

static res_t run(rom_t *r, const char *chip, bool force, bool dry, int len, uint32_t total, int chunk)
{
    zb_radio_io_t io = {.ctx = r, .write = r_write, .read = r_read, .line = r_line, .set_baud = r_baud, .delay_ms = r_delay};
    zb_flash_cfg_t c = {.io = &io, .dry_run = dry, .force = force, .chip = chip, .total = total};
    res_t s = {0};
    zb_flash_t *j = zb_flash_begin(&c, &s.chk);
    for (int o = 0; j && o < len && !s.r_feed;) {
        int k = len - o < chunk ? len - o : chunk;
        if (o == 0 && k < 16)
            k = 16;
        s.r_feed = zb_flash_feed(j, img + o, (size_t)k);
        o += k;
    }
    s.r_end = zb_flash_end(j, s.r_feed != 0);
    return s;
}

int main(void)
{
    static rom_t r;
    res_t s;
    int len;

    // merged H2 image, chunk sizes 1 / 333 / 4096
    len = mk(0x10, false, 0x9123);
    int ch[] = {1, 333, 4096};
    for (int i = 0; i < 3; i++) {
        memset(&r, 0, sizeof(r));
        md5ref(len, r.md5hex);
        CHECK(strlen(r.md5hex) == 32);
        s = run(&r, "ESP32-H2", false, false, len, (uint32_t)len, ch[i]);
        CHECK(s.r_feed == 0 && s.r_end == 0 && !s.chk.err[0]);
        if (s.r_end)
            printf("chunk %d: feed %d end %d err '%s' begins %d datas %d md5 %d bad %d\n", ch[i], s.r_feed, s.r_end, s.chk.err, r.begins, r.datas, r.md5s, r.bad_ck);
        CHECK(s.chk.esp_merged && s.chk.esp_chip_id == 0x10 && !strcmp(s.chk.family, "ESP32-H2"));
        CHECK(r.off == 0 && r.begins == 1 && r.datas == (len + 0x3FF) / 0x400 && r.md5s == 1 && r.ends >= 1);
        CHECK(!memcmp(r.flash, img, (size_t)len) && r.flash[len] == 0xFF && r.bad_ck == 0);
        CHECK(r.baud == 460800);
    }
    if (fails)
        printf("err: %s\n", s.chk.err);

    // dry run: no UART traffic
    memset(&r, 0, sizeof(r));
    s = run(&r, "ESP32-H2", false, true, len, 0, 4096);
    CHECK(s.r_end == 0 && r.syncs == 0);

    // merged image without partition table at 0x8000
    img[0x8001] = 0;
    s = run(&r, "ESP32-H2", false, true, len, 0, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "partition"));

    // C6 image on H2: refused (no traffic), even with force (hardware: an S3 image overwrote the H2 bootloader)
    len = mk(0x0D, false, 0x9000);
    memset(&r, 0, sizeof(r));
    s = run(&r, "ESP32-H2", false, false, len, (uint32_t)len, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "ESP32-C6") && r.syncs == 0);
    memset(&r, 0, sizeof(r));
    s = run(&r, "ESP32-H2", true, false, len, (uint32_t)len, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "ESP32-C6") && r.syncs == 0);
    // radio chip unknown: a C6 image is written with a warning
    memset(&r, 0, sizeof(r));
    md5ref(len, r.md5hex);
    s = run(&r, "", true, false, len, (uint32_t)len, 4096);
    CHECK(s.r_end == 0);

    // unknown chip id: refused on a known radio even with force; force allows it on an unknown radio
    len = mk(0x77, false, 0x100);
    s = run(&r, "ESP32-H2", false, true, len, 0, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "unknown"));
    s = run(&r, "ESP32-H2", true, true, len, 0, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "unknown"));
    s = run(&r, NULL, true, true, len, 0, 4096);
    CHECK(s.r_end == 0);

    // app-only image -> 0x10000
    len = mk(0x10, true, 0x5432);
    memset(&r, 0, sizeof(r));
    md5ref(len, r.md5hex);
    s = run(&r, "ESP32-H2", false, false, len, (uint32_t)len, 1000);
    CHECK(s.r_end == 0 && !s.chk.esp_merged && r.off == 0x10000 && !memcmp(r.flash + 0x10000, img, (size_t)len));
    CHECK(strstr(s.chk.warn, "0x10000"));

    // MD5 mismatch -> fail
    len = mk(0x10, false, 0x9000);
    memset(&r, 0, sizeof(r));
    md5ref(len, r.md5hex);
    r.corrupt = true;
    s = run(&r, "ESP32-H2", false, false, len, (uint32_t)len, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "MD5"));

    // total = 0 -> fail before any traffic
    memset(&r, 0, sizeof(r));
    s = run(&r, "ESP32-H2", false, false, len, 0, 4096);
    CHECK(s.r_end < 0 && strstr(s.chk.err, "size") && r.syncs == 0);

    // truncated / not an image
    s = run(&r, NULL, false, true, 20, 0, 20);
    CHECK(s.r_end < 0);

    printf("test_flash_esp: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}

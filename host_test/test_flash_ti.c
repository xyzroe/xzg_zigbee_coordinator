// Host tests for flash_ti (owner: task-B): HEX/CCFG checks + a fake TI ROM BSL (in-memory flash).
// Also a check tool: `test_flash_ti --check <file.hex>...` dry-runs real files and prints one line each.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_flash.h"
#include "zb_radio_fw.h"
#include "zb_flash_int.h"

static int fails, passes;
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (c)                                                                                     \
            passes++;                                                                              \
        else {                                                                                     \
            fails++;                                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                    \
        }                                                                                          \
    } while (0)

// ---------------------------------------------------------------- fake BSL device
#define FL_MAX 0x280000
static struct {
    uint8_t *fl;
    uint32_t size, pg, base; // flash bytes, page size, base address (CC2538 0x200000)
    int cc2538;
    uint8_t in[300];
    int in_n, swallow;
    uint8_t out[64];
    int out_r, out_w;
    uint8_t status;
    uint32_t dl_a, dl_n;
    int ops, ccfg_first_op, last_other_op, ccfg_erases, bad_writes;
} D;

static void d_out(const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++)
        D.out[D.out_w++ % sizeof(D.out)] = b[i];
}
static void d_ack(int ok) { d_out((const uint8_t[]){0x00, ok ? 0xCC : 0x33}, 2); }
static void d_rsp(const uint8_t *b, int n)
{
    uint8_t h[2] = {(uint8_t)(n + 2), 0};
    for (int i = 0; i < n; i++)
        h[1] += b[i];
    d_out(h, 2);
    d_out(b, n);
    D.swallow = 2;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint8_t *d_mem(uint32_t a, uint32_t n)
{
    return a >= D.base && a + n <= D.base + D.size ? D.fl + (a - D.base) : NULL;
}
static void d_touch(uint32_t a)
{
    D.ops++;
    if (a >= D.base + D.size - D.pg) {
        if (!D.ccfg_first_op)
            D.ccfg_first_op = D.ops;
    } else
        D.last_other_op = D.ops;
}

static void d_cmd(const uint8_t *c, int n)
{
    D.status = 0x40;
    switch (c[0]) {
    case 0x28: d_ack(1); d_rsp((const uint8_t[]){0, 0, D.cc2538 ? 0xB9 : 0x3B, D.cc2538 ? 0x64 : 0x30}, 4); return;
    case 0x23: d_ack(1); d_rsp(&D.status, 1); return;
    case 0x26: {
        uint32_t a = rd32(c + 1), len = D.cc2538 ? rd32(c + 5) : D.pg;
        uint8_t *m = d_mem(a, len);
        if (!m || a % D.pg || len != D.pg)
            D.status = 0x42;
        else {
            memset(m, 0xFF, len);
            d_touch(a);
            if (a >= D.base + D.size - D.pg)
                D.ccfg_erases++;
        }
        d_ack(1);
        return;
    }
    case 0x21:
        D.dl_a = rd32(c + 1), D.dl_n = rd32(c + 5);
        if (D.dl_a % 4 || D.dl_n % 4 || !d_mem(D.dl_a, D.dl_n))
            D.status = 0x42;
        d_ack(1);
        return;
    case 0x24: {
        int len = n - 1;
        uint8_t *m = d_mem(D.dl_a, (uint32_t)len);
        if (!m || (uint32_t)len > D.dl_n) {
            D.status = 0x42;
        } else {
            d_touch(D.dl_a);
            for (int i = 0; i < len; i++) {
                if ((m[i] & c[1 + i]) != c[1 + i])
                    D.bad_writes++; // writing 1 over 0: page was not erased
                m[i] &= c[1 + i];
            }
            D.dl_a += len, D.dl_n -= len;
        }
        d_ack(1);
        return;
    }
    case 0x27: {
        uint32_t a = rd32(c + 1), len = rd32(c + 5);
        uint8_t *m = d_mem(a, len);
        uint32_t crc = m ? zb_crc32_update(0, m, len) : 0;
        d_ack(1);
        d_rsp((const uint8_t[]){crc >> 24, crc >> 16, crc >> 8, crc}, 4);
        return;
    }
    case 0x25: d_ack(1); return;
    default: d_ack(0);
    }
}

static int f_write(void *ctx, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (D.swallow) { // host ACK of our response
            D.swallow--;
            continue;
        }
        if (D.in_n == 0 && b == 0x55) {
            static int s55;
            if (++s55 == 2) {
                s55 = 0;
                d_ack(1);
            }
            continue;
        }
        if (D.in_n == 0 && b == 0)
            continue;
        D.in[D.in_n++] = b;
        if (D.in_n >= 2 && D.in_n == D.in[0]) {
            uint8_t s = 0;
            for (int k = 2; k < D.in_n; k++)
                s += D.in[k];
            if (s == D.in[1])
                d_cmd(D.in + 2, D.in_n - 2);
            else
                d_ack(0);
            D.in_n = 0;
        }
    }
    return (int)n;
}
static int f_read(void *ctx, uint8_t *d, size_t max, int ms)
{
    int n = 0;
    while ((size_t)n < max && D.out_r < D.out_w)
        d[n++] = D.out[D.out_r++ % sizeof(D.out)];
    return n;
}
static bool f_line(void *ctx, zb_radio_line_t l, int st) { return true; }
static void f_delay(void *ctx, int ms) {}
static const zb_radio_io_t IO = {.write = f_write, .read = f_read, .line = f_line, .delay_ms = f_delay};

static void dev_reset(int cls) // 352 / 704 / 2538
{
    free(D.fl);
    memset(&D, 0, sizeof(D));
    D.cc2538 = cls == 2538;
    D.size = cls == 2538 ? 0x80000 : cls == 704 ? 0xB0000 : 0x58000;
    D.base = cls == 2538 ? 0x200000 : 0;
    D.pg = cls == 2538 ? 0x800 : 0x2000;
    D.fl = malloc(D.size);
    memset(D.fl, 0x5A, D.size); // old firmware: not erased
}

// ---------------------------------------------------------------- HEX generator
static uint8_t *img; // image (0xFF = no data), indexed from 0 (CC2538: from 0x200000)
static uint32_t img_base, img_size;
static char *hex;
static size_t hex_n;

static void img_new(int cls, int pin, int enabled, int level)
{
    free(img);
    img_base = cls == 2538 ? 0x200000 : 0;
    img_size = cls == 2538 ? 0x80000 : cls == 704 ? 0xB0000 : 0x58000;
    img = malloc(img_size);
    memset(img, 0xFF, img_size);
    srand(7);
    for (uint32_t a = 0; a < 0x3010; a++) // code, crosses a page
        img[a] = (uint8_t)rand();
    for (uint32_t a = 0x10002; a < 0x10405; a++) // unaligned island
        img[a] = (uint8_t)rand();
    img[0x10420] = 0x11; // small gap (filled with 0xFF)
    if (cls == 2538) {
        memset(img + 0x7FFD4, 0xFF, 4);
        img[0x7FFD7] = (uint8_t)(0xE0 | (enabled ? 0x10 : 0) | (level ? 8 : 0) | (pin & 7));
        img[0x7FFD8] = 0x00, img[0x7FFD9] = 0x00, img[0x7FFDA] = 0x20, img[0x7FFDB] = 0x00;
    } else {
        uint32_t c = img_size - 0x58;
        for (uint32_t k = 0; k < 0x58; k++)
            img[c + k] = (uint8_t)(0xA0 + k);
        img[c + 0x30] = enabled ? 0xC5 : 0x00, img[c + 0x31] = (uint8_t)pin, img[c + 0x32] = (uint8_t)level,
                   img[c + 0x33] = 0xC5;
    }
}

static void hex_line(uint8_t type, uint16_t off, const uint8_t *d, int n)
{
    uint8_t s = (uint8_t)(n + (off >> 8) + off + type);
    hex_n += snprintf(hex + hex_n, 64, ":%02X%04X%02X", n, off, type);
    for (int i = 0; i < n; i++)
        hex_n += snprintf(hex + hex_n, 64, "%02X", d[i]), s += d[i];
    hex_n += snprintf(hex + hex_n, 64, "%02X\r\n", (uint8_t)-s);
}

static void hex_make(void)
{
    free(hex);
    hex = malloc(img_size * 3 + 4096);
    hex_n = 0;
    uint32_t ext = 0xFFFFFFFF;
    for (uint32_t i = 0; i < img_size; i += 16) {
        int n = 0, st = -1;
        for (int k = 0; k < 16; k++)
            if (img[i + k] != 0xFF || (st >= 0 && k < 16)) {
                if (st < 0)
                    st = k;
                n = k - st + 1;
            }
        if (st < 0)
            continue;
        while (n && img[i + st + n - 1] == 0xFF)
            n--;
        uint32_t a = img_base + i + st;
        if (a >> 16 != ext) {
            ext = a >> 16;
            hex_line(4, 0, (const uint8_t[]){ext >> 8, ext}, 2);
        }
        hex_line(0, a & 0xFFFF, img + i + st, n);
    }
    hex_line(1, 0, NULL, 0);
}

// ---------------------------------------------------------------- runner
static int run(const char *chip, bool dry, bool force, uint32_t expect, size_t chunk, size_t stop_at,
               zb_fw_check_t *c)
{
    zb_flash_cfg_t cfg = {.io = dry ? NULL : &IO, .dry_run = dry, .force = force, .chip = chip, .bl_pin = -1,
                          .bl_level = -1, .expect_crc32 = expect};
    zb_flash_t *j = zb_flash_begin(&cfg, c);
    if (!j)
        return -2;
    size_t lim = stop_at ? stop_at : hex_n;
    for (size_t o = 0; o < lim; o += chunk) {
        size_t n = lim - o < chunk ? lim - o : chunk;
        if (o == 0 && n < 16)
            n = 16;
        if (zb_flash_feed(j, (const uint8_t *)hex + o, n) < 0)
            return zb_flash_end(j, true), -1;
        if (o == 0 && n == 16 && chunk < 16)
            o = 16 - chunk;
    }
    return zb_flash_end(j, stop_at != 0);
}

static bool flash_eq_img(void)
{
    for (uint32_t a = 0; a < img_size; a++)
        if (img[a] != 0xFF && D.fl[a] != img[a])
            return printf("  diff at 0x%X: %02X != %02X\n", a + img_base, D.fl[a], img[a]), false;
    return true;
}

static void test_valid(size_t chunk)
{
    zb_fw_check_t c;
    img_new(352, 15, 1, 0);
    hex_make();
    CHECK(run("CC2652P2_other", true, false, 0, chunk, 0, &c) == 0);
    CHECK(!strcmp(c.family, "CC26X2-352K") && c.bl_pin == 15 && c.bl_level == 0 && c.bl_enabled && !c.err[0]);
    uint32_t crc = c.crc32;
    dev_reset(352);
    int r = run("CC2652P2_other", false, false, crc, chunk, 0, &c);
    CHECK(r == 0);
    if (r)
        printf("  err: %s\n", c.err);
    CHECK(flash_eq_img());
    CHECK(D.ccfg_erases == 1 && D.ccfg_first_op > D.last_other_op && !D.bad_writes);
    CHECK(D.fl[0x3010] == 0xFF && D.fl[0x4000] == 0x5A); // erased page tail; untouched page keeps old data
}

static void test_refusals(void)
{
    zb_fw_check_t c;
    img_new(352, 14, 1, 0);
    hex_make();
    CHECK(run("CC2652R", true, true, 0, 4096, 0, &c) < 0 && strstr(c.err, "BL pin 14"));
    img_new(352, 15, 0, 0);
    hex_make();
    CHECK(run("CC2652R", true, true, 0, 4096, 0, &c) < 0 && strstr(c.err, "disables"));
    img_new(352, 15, 1, 1);
    hex_make();
    CHECK(run("CC2652R", true, false, 0, 4096, 0, &c) == 0 && c.bl_level == 1 && strstr(c.warn, "level"));
    img_new(352, 15, 1, 0); // bad checksum
    hex_make();
    char *p = strstr(hex, "\r\n:10") + 12;
    *p = *p == '0' ? '1' : '0';
    CHECK(run("CC2652R", true, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "checksum"));
    hex_make(); // unsorted: swap the 2nd and 3rd data lines (same length)
    char *l1 = strstr(hex, "\r\n:10") + 2, *l2 = strstr(l1, "\r\n:10") + 2, *l3 = strstr(l2, "\r\n") + 2;
    size_t ln = (size_t)(l2 - l1);
    if ((size_t)(l3 - l2) == ln) {
        char t[64];
        memcpy(t, l1, ln), memcpy(l1, l2, ln), memcpy(l2, t, ln);
    }
    CHECK(run("CC2652R", true, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "not sorted"));
    hex_make(); // no CCFG
    char *cc = strstr(hex, ":020000040005");
    strcpy(cc, ":00000001FF\r\n");
    hex_n = strlen(hex);
    CHECK(run("CC2652R", true, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "no CCFG"));
    // P7 file on CC2652R: refused, ok with force (dry run); write with force refused before CCFG
    img_new(704, 15, 1, 0);
    hex_make();
    CHECK(run("CC2652R", true, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "704K"));
    CHECK(run("CC2652R", true, true, 0, 4096, 0, &c) == 0 && strstr(c.warn, "forced"));
    CHECK(run("CC2652P7", true, false, 0, 4096, 0, &c) == 0 && !strcmp(c.family, "CC26X2-704K"));
    CHECK(run("CC1352P7", true, false, 0, 4096, 0, &c) == 0);
    CHECK(run(NULL, true, false, 0, 4096, 0, &c) == 0 && strstr(c.warn, "unknown"));
    dev_reset(352);
    CHECK(run("CC2652R", false, true, 0, 4096, 0, &c) < 0 && D.ccfg_erases == 0);
    // P7 write on a 704K chip
    dev_reset(704);
    CHECK(run("CC2652P7", false, false, 0, 4096, 0, &c) == 0 && flash_eq_img() && D.ccfg_erases == 1);
    // write without a known chip
    CHECK(run("", false, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "chip unknown"));
}

static void test_crc_abort(void)
{
    zb_fw_check_t c;
    img_new(352, 15, 1, 0);
    hex_make();
    dev_reset(352);
    CHECK(run("CC2652RB", false, false, 0x12345678, 4096, 0, &c) < 0 && strstr(c.err, "crc"));
    CHECK(D.ccfg_erases == 0 && D.fl[0x57FD8] == 0x5A);
    dev_reset(352);
    CHECK(run("CC2652RB", false, false, 0, 7, hex_n / 2, &c) < 0);
    CHECK(D.ccfg_erases == 0 && D.fl[0x57FD8] == 0x5A && D.ops > 0);
}

static void test_cc2538(void)
{
    zb_fw_check_t c;
    img_new(2538, 7, 1, 0);
    hex_make();
    CHECK(run("CC2538", true, false, 0, 4096, 0, &c) == 0 && !strcmp(c.family, "CC2538") && c.bl_pin == 7);
    dev_reset(2538);
    int r = run("CC2538", false, false, c.crc32, 4096, 0, &c);
    CHECK(r == 0 && flash_eq_img() && D.ccfg_erases == 1 && D.ccfg_first_op > D.last_other_op);
    if (r)
        printf("  err: %s\n", c.err);
    img_new(2538, 7, 0, 0);
    hex_make();
    CHECK(run("CC2538", true, false, 0, 4096, 0, &c) < 0 && strstr(c.err, "disables"));
    img_new(2538, 7, 1, 0);
    hex_make();
    CHECK(run("CC2652P7", true, false, 0, 4096, 0, &c) < 0);
}

static int check_files(int argc, char **argv)
{
    static char buf[4096];
    for (int i = 2; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        zb_fw_check_t c;
        zb_flash_cfg_t cfg = {.dry_run = true, .kind = ZB_FW_KIND_TI_HEX, .bl_pin = -1, .bl_level = -1};
        zb_flash_t *j = zb_flash_begin(&cfg, &c);
        size_t n;
        while (f && (n = fread(buf, 1, sizeof(buf), f)) > 0 && zb_flash_feed(j, (uint8_t *)buf, n) == 0) {
        }
        zb_flash_end(j, false);
        if (f)
            fclose(f);
        const char *b = strrchr(argv[i], '/');
        printf("%s\t%s\tpin=%d\tlevel=%d\ten=%d\tlo=%X\thi=%X\terr=%s\twarn=%s\n", b ? b + 1 : argv[i],
               c.family[0] ? c.family : "-", c.bl_pin, c.bl_level, c.bl_enabled, c.lo, c.hi, c.err, c.warn);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--check"))
        return check_files(argc, argv);
    test_valid(4096);
    test_valid(7);
    test_valid(1);
    test_refusals();
    test_crc_abort();
    test_cc2538();
    free(img), free(hex), free(D.fl);
    printf("test_flash_ti: %d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}

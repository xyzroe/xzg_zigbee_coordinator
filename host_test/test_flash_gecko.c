// Host tests for the Gecko engine (zb_flash_gecko.c): synthetic GBLs + a fake Gecko bootloader (menu, XMODEM-CRC).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_flash.h"
#include "zb_flash_int.h"
#include "zb_radio_fw.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

// ---------------------------------------------------------------- fake bootloader
typedef struct {
    uint8_t out[4096];
    int on, op;
    int state; // 0 menu, 1 xmodem
    uint8_t fr[140];
    int fn;
    int nak_left, naks, blocks, cans, ran, uploads, soh_seen;
    uint8_t expect;
    uint8_t rx[64 * 1024];
    int rxn;
    int baud;
} fake_t;

static void q(fake_t *f, const void *d, int n)
{
    if (f->on + n <= (int)sizeof(f->out)) {
        memcpy(f->out + f->on, d, (size_t)n);
        f->on += n;
    }
}
static void qs(fake_t *f, const char *s) { q(f, s, (int)strlen(s)); }

static uint16_t crc16x(const uint8_t *d, int n)
{
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)(*d++ << 8);
        for (int k = 0; k < 8; k++)
            c = (c & 0x8000) ? (uint16_t)(c << 1 ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static int f_write(void *ctx, const uint8_t *d, size_t n)
{
    fake_t *f = ctx;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (f->state == 0) {
            if (b == '\r')
                qs(f, "\r\nGecko Bootloader v1.9.1\r\n1. upload gbl\r\n2. run\r\n3. ebl info\r\nBL > ");
            else if (b == '1') {
                f->uploads++;
                qs(f, "\r\nbegin upload\r\n");
                q(f, "C", 1);
                f->state = 1;
                f->fn = 0;
                f->expect = 1;
            } else if (b == '2')
                f->ran++;
            continue;
        }
        if (f->fn == 0) {
            if (b == 0x18) {
                f->cans++;
                f->state = 0;
                continue;
            }
            if (b == 0x04) {
                uint8_t a = 0x06;
                q(f, &a, 1);
                qs(f, "\r\nSerial upload complete\r\n");
                f->state = 0;
                continue;
            }
            if (b != 0x01)
                continue;
            f->soh_seen++;
        }
        f->fr[f->fn++] = b;
        if (f->fn < 133)
            continue;
        f->fn = 0;
        uint16_t c = crc16x(f->fr + 3, 128);
        uint8_t r = 0x06;
        if (f->fr[1] != (uint8_t)~f->fr[2] || ((c >> 8) != f->fr[131] || (c & 0xff) != f->fr[132]))
            r = 0x15;
        else if (f->nak_left > 0) {
            f->nak_left--;
            f->naks++;
            r = 0x15;
        } else if (f->fr[1] == f->expect) {
            memcpy(f->rx + f->rxn, f->fr + 3, 128);
            f->rxn += 128;
            f->blocks++;
            f->expect++;
        }
        q(f, &r, 1);
    }
    return (int)n;
}

static int f_read(void *ctx, uint8_t *d, size_t max, int to)
{
    fake_t *f = ctx;
    int n = f->on - f->op;
    if (n <= 0) {
        f->on = f->op = 0;
        return 0;
    }
    if (n > (int)max)
        n = (int)max;
    memcpy(d, f->out + f->op, (size_t)n);
    f->op += n;
    return n;
}
static bool f_line(void *ctx, zb_radio_line_t l, int s) { return true; }
static bool f_baud(void *ctx, int b)
{
    ((fake_t *)ctx)->baud = b;
    return true;
}
static void f_delay(void *ctx, int ms) {}

// ---------------------------------------------------------------- GBL builder
static uint8_t g[70000];
static void p32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static int tag(int at, uint32_t id, uint32_t len)
{
    p32(g + at, id);
    p32(g + at + 4, len);
    return at + 8;
}
// header(type) + APPLICATION + [BOOTLOADER] + PROG@addr (data bytes) + END
static int build(uint32_t type, uint32_t addr, int data, bool bl, bool badcrc)
{
    uint32_t prog = addr ? 0xFD0303FDu : 0xFE0101FEu; // ERASEPROG (real builds) / PROG
    int n = tag(0, 0x03A617EBu, 8);
    p32(g + n, 0x03000000);
    p32(g + n + 4, type);
    n += 8;
    n = tag(n, 0xF40A0AF4u, 28);
    memset(g + n, 0, 28);
    p32(g + n, 0x40); // app type
    n += 28;
    if (bl) {
        n = tag(n, 0xF50909F5u, 12);
        memset(g + n, 0x11, 12);
        n += 12;
    }
    n = tag(n, prog, (uint32_t)(4 + data));
    p32(g + n, addr);
    n += 4;
    for (int i = 0; i < data; i++)
        g[n++] = (uint8_t)(i * 7 + 3);
    n = tag(n, 0xFC0404FCu, 4);
    uint32_t c = zb_crc32_update(0, g, (size_t)n);
    p32(g + n, badcrc ? c ^ 1 : c);
    return n + 4;
}

typedef struct {
    int r_feed, r_end;
    zb_fw_check_t chk;
} res_t;

static res_t run(fake_t *f, const char *chip, bool force, bool dry, int len, int chunk, bool abort_mid)
{
    zb_radio_io_t io = {.ctx = f, .write = f_write, .read = f_read, .line = f_line, .set_baud = f_baud, .delay_ms = f_delay};
    zb_flash_cfg_t c = {.io = &io, .dry_run = dry, .force = force, .chip = chip, .total = (uint32_t)len};
    res_t r = {0};
    zb_flash_t *j = zb_flash_begin(&c, &r.chk);
    for (int o = 0; j && o < len && !r.r_feed; o += chunk) {
        int k = len - o < chunk ? len - o : chunk;
        if (o == 0 && k < 16)
            k = 16;
        r.r_feed = zb_flash_feed(j, g + o, (size_t)k);
        if (o == 0 && k > chunk)
            o += k - chunk;
        if (abort_mid && o > len / 2)
            break;
    }
    r.r_end = zb_flash_end(j, abort_mid || r.r_feed);
    return r;
}

// --check FILE: dry run of one file (fwcheck_sl.sh); prints family, flags, err, warn as one TAB line.
static int check_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        printf("-\t-\t-\t-\t-\tcannot open\t\n");
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    zb_fw_check_t chk;
    zb_flash_cfg_t c = {.dry_run = true, .total = (uint32_t)(sz > 0 ? sz : 0)};
    zb_flash_t *j = zb_flash_begin(&c, &chk);
    uint8_t b[4096];
    size_t n;
    int r = 0;
    while (!r && (n = fread(b, 1, sizeof(b), fp)) > 0)
        r = zb_flash_feed(j, b, n);
    fclose(fp);
    zb_flash_end(j, r != 0);
    printf("%s\t%s\tsigned=%d\tbl=%d\tapp=0x%lx\t%s\t%s\n", zb_fw_kind_name(chk.kind), chk.family[0] ? chk.family : "-",
           chk.sl_signed, chk.sl_has_bootloader, (unsigned long)chk.sl_app_type, chk.err[0] ? chk.err : "ok", chk.warn);
    return chk.err[0] ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--check"))
        return check_file(argv[2]);
    static fake_t f;
    int len;
    res_t r;

    // dry run: valid MG21 file
    len = build(0, 0, 3000, false, false);
    r = run(&f, "EFR32MG21", false, true, len, 4096, false);
    CHECK(r.r_feed == 0 && r.r_end == 0 && !r.chk.err[0]);
    CHECK(!strcmp(r.chk.family, "EFR32S2@0x0") && r.chk.sl_app_type == 0x40 && !r.chk.sl_signed);
    CHECK(r.chk.kind == ZB_FW_KIND_SL_GBL && r.chk.size == (uint32_t)len);

    // write, chunk sizes 1 / 13 / 4096: the bootloader gets exactly the file (padded with 0xFF)
    int chunks[] = {1, 13, 4096};
    for (int i = 0; i < 3; i++) {
        memset(&f, 0, sizeof(f));
        r = run(&f, "EFR32MG21", false, false, len, chunks[i], false);
        CHECK(r.r_feed == 0 && r.r_end == 0 && !r.chk.err[0]);
        CHECK(f.rxn == (len + 127) / 128 * 128 && !memcmp(f.rx, g, (size_t)len));
        CHECK(f.rx[f.rxn - 1] == 0xFF && f.ran == 1 && f.cans == 0);
    }

    // signed (header type bit) -> warn only
    len = build(0x100, 0, 500, false, false);
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", false, false, len, 64, false);
    CHECK(r.r_end == 0 && r.chk.sl_signed && r.chk.warn[0]);

    // MG24 file on MG21: refused before any XMODEM byte, also with force
    len = build(0, 0x08000000, 3000, false, false);
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", false, false, len, 100, false);
    CHECK(r.r_feed < 0 && r.r_end < 0 && strstr(r.chk.err, "flash base"));
    CHECK(f.uploads == 0 && f.soh_seen == 0);
    CHECK(!strcmp(r.chk.family, "EFR32S2@0x08000000"));
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", true, false, len, 100, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "flash base") && f.soh_seen == 0 && f.ran == 0);
    // same file on MG24: fine; unknown series: warn
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG24", false, false, len, 512, false);
    CHECK(r.r_end == 0 && !r.chk.warn[0]);
    r = run(&f, "EFR32", false, true, len, 512, false);
    CHECK(r.r_end == 0 && strstr(r.chk.warn, "unknown"));

    // encrypted -> refused even with force
    len = build(1, 0, 300, false, false);
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", true, false, len, 4096, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "encrypted") && f.uploads == 0);

    // bootloader upgrade -> refused unless force
    len = build(0, 0, 300, true, false);
    r = run(&f, "EFR32MG21", false, true, len, 4096, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "bootloader"));
    r = run(&f, "EFR32MG21", true, true, len, 4096, false);
    CHECK(r.r_end == 0 && r.chk.sl_has_bootloader);

    // bad end CRC -> fail (dry and write; write cancels)
    len = build(0, 0, 3000, false, true);
    r = run(&f, "EFR32MG21", false, true, len, 4096, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "CRC"));
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", false, false, len, 256, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "CRC") && f.cans == 1 && f.ran == 0);

    // truncated (no end tag)
    len = build(0, 0, 3000, false, false);
    r = run(&f, "EFR32MG21", false, true, len - 10, 4096, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "truncated"));

    // NAK twice then ACK
    memset(&f, 0, sizeof(f));
    f.nak_left = 2;
    r = run(&f, "EFR32MG21", false, false, len, 4096, false);
    CHECK(r.r_end == 0 && f.naks == 2 && !memcmp(f.rx, g, (size_t)len));

    // abort mid-upload -> CAN, no run
    len = build(0, 0, 20000, false, false);
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", false, false, len, 1024, true);
    CHECK(r.r_end < 0 && f.cans == 1 && f.ran == 0 && f.blocks > 0);

    // unknown program tag (address never seen) -> refused unless force, before any XMODEM byte
    len = build(0, 0, 3000, false, false);
    p32(g + 16 + 36, 0xFD0909FDu); // PROG tag id -> unknown id
    p32(g + len - 4, zb_crc32_update(0, g, (size_t)len - 4));
    memset(&f, 0, sizeof(f));
    r = run(&f, "EFR32MG21", false, false, len, 4096, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "address unknown") && f.uploads == 0);
    r = run(&f, "EFR32MG21", false, true, len, 4096, false);
    CHECK(r.r_end < 0 && r.chk.err[0]);

    // not a GBL
    memset(g, 0x5A, 64);
    g[0] = 0xEB, g[1] = 0x17, g[2] = 0xA6, g[3] = 0x03, p32(g + 4, 0x7FFFFFFF);
    r = run(&f, NULL, false, true, 64, 64, false);
    CHECK(r.r_end < 0 && strstr(r.chk.err, "length"));

    printf("test_flash_gecko: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}

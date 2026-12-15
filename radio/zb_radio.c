// Radio helpers: I/O glue, control-line sequences, Z-Stack ZNP, ZBOSS NCP, TI ROM bootloader, one-call probe.
// Ported from XZG_esp-idf main/zb_ctl.c (sequence table), zbprobe.c, zb_bsl_ti.c. See include/zb_radio.h.
#include "zb_radio_int.h"
#include "mt.h"
#include "zboss_frame.h"
#include "zb_ash_codec.h"
#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <time.h>
#include <unistd.h>
#endif

// ---------------------------------------------------------------- I/O glue
int64_t zr_now_ms(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time() / 1000;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
#endif
}

void zr_delay(const zb_radio_io_t *io, int ms)
{
    if (ms <= 0)
        return;
    if (io->delay_ms)
        io->delay_ms(io->ctx, ms);
    else
#ifdef ESP_PLATFORM
        vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
#else
        usleep((useconds_t)ms * 1000);
#endif
}

int zr_rd(const zb_radio_io_t *io, int64_t deadline)
{
    for (int64_t left; (left = deadline - zr_now_ms()) > 0;) {
        uint8_t b;
        if (io->read(io->ctx, &b, 1, left < 20 ? (int)left : 20) == 1)
            return b;
    }
    return -1;
}

int zr_collect(const zb_radio_io_t *io, uint8_t *b, int max, int ms)
{
    int n = 0;
    for (int64_t dl = zr_now_ms() + ms; n < max && zr_now_ms() < dl;) {
        int r = io->read(io->ctx, b + n, (size_t)(max - n), 30);
        if (r > 0)
            n += r;
    }
    return n;
}

void zr_drain(const zb_radio_io_t *io)
{
    uint8_t junk[32];
    for (int i = 0; i < 64 && io->read(io->ctx, junk, sizeof(junk), 5) > 0; i++) {
    }
}

void zr_log(const zb_radio_io_t *io, const char *fmt, ...)
{
    if (!io->log)
        return;
    char m[128];
    va_list a;
    va_start(a, fmt);
    vsnprintf(m, sizeof(m), fmt, a);
    va_end(a);
    io->log(io->ctx, m);
}

bool zr_line(const zb_radio_io_t *io, zb_radio_line_t l, int state) { return io->line && io->line(io->ctx, l, state); }

bool zr_gecko_banner(const uint8_t *b, int n, char *ver, size_t vs)
{
    static const char key[] = "Bootloader v";
    for (int i = 0; i + (int)sizeof(key) < n; i++) {
        if (memcmp(b + i, key, sizeof(key) - 1))
            continue;
        int j = i + (int)sizeof(key) - 1, k = 0;
        while (j < n && k < (int)vs - 1 && ((b[j] >= '0' && b[j] <= '9') || b[j] == '.'))
            ver[k++] = (char)b[j++];
        if (vs)
            ver[k] = 0;
        return true;
    }
    return false;
}

void zb_radio_ieee_str(const uint8_t ieee[8], char *out, size_t size)
{
    static const uint8_t zero[8];
    if (!out || !size)
        return;
    out[0] = 0;
    if (size < 24 || !memcmp(ieee, zero, 8))
        return;
    char *o = out;
    for (int i = 7; i >= 0; i--)
        o += snprintf(o, size - (size_t)(o - out), i < 7 ? ":%02X" : "%02X", ieee[i]);
}

// ---------------------------------------------------------------- sequences
#define R ZB_RADIO_LINE_RST
#define B ZB_RADIO_LINE_BSL
#define SEQ(...) {(const zb_radio_step_t[]){__VA_ARGS__}, sizeof((zb_radio_step_t[]){__VA_ARGS__}) / sizeof(zb_radio_step_t)}
typedef struct {
    const zb_radio_step_t *steps;
    uint8_t n;
} seq_t;

// [type][action]: the one place that defines what each button / probe / flasher does on the lines.
static const seq_t s_seq[ZB_RADIO_PROTO_MAX][ZB_RADIO_SEQ_MAX] = {
    [ZB_RADIO_ZSTACK] = {
        [ZB_RADIO_SEQ_RESET] = SEQ({R, 1, 50}, {R, 0, 500}),
        [ZB_RADIO_SEQ_BSL] = SEQ({R, 1, 0}, {B, 1, 50}, {R, 0, 500}, {B, 0, 500}),
        [ZB_RADIO_SEQ_RUN] = SEQ({B, 0, 0}, {R, 1, 50}, {R, 0, 500}),
        [ZB_RADIO_SEQ_REJOIN] = SEQ({B, 1, 250}, {B, 0, 500}),
    },
    [ZB_RADIO_EZSP] = {
        [ZB_RADIO_SEQ_RESET] = SEQ({B, 0, 0}, {R, 1, 300}, {R, 0, 500}),
        [ZB_RADIO_SEQ_BSL] = SEQ({B, 0, 0}, {R, 1, 300}, {B, 1, 300}, {R, 0, 600}, {B, 0, 300}),
        [ZB_RADIO_SEQ_RUN] = SEQ({B, 0, 0}, {R, 1, 300}, {R, 0, 500}),
    },
    // ZBOSS NCP (ESP32-H2/C6 or nRF52840): BSL = boot strap (ESP GPIO9 / nRF DFU pin) held while reset is released
    [ZB_RADIO_ZBOSS] = {
        [ZB_RADIO_SEQ_RESET] = SEQ({B, 0, 0}, {R, 1, 100}, {R, 0, 1000}),
        [ZB_RADIO_SEQ_BSL] = SEQ({B, 1, 0}, {R, 1, 100}, {R, 0, 300}, {B, 0, 100}),
        [ZB_RADIO_SEQ_RUN] = SEQ({B, 0, 0}, {R, 1, 100}, {R, 0, 1000}),
    },
};
#undef R
#undef B

const zb_radio_step_t *zb_radio_seq(zb_radio_proto_t p, zb_radio_seq_t s, int *n)
{
    const seq_t *q = (unsigned)p < ZB_RADIO_PROTO_MAX && (unsigned)s < ZB_RADIO_SEQ_MAX ? &s_seq[p][s] : NULL;
    if (n)
        *n = q ? q->n : 0;
    return q && q->n ? q->steps : NULL;
}

unsigned zb_radio_seq_lines(zb_radio_proto_t p, zb_radio_seq_t s)
{
    int n;
    const zb_radio_step_t *st = zb_radio_seq(p, s, &n);
    unsigned m = 0;
    for (int i = 0; st && i < n; i++)
        m |= 1u << st[i].line;
    return m;
}

const char *zb_radio_seq_name(zb_radio_seq_t s)
{
    static const char *const n[ZB_RADIO_SEQ_MAX] = {"reset", "bsl", "run", "rejoin"};
    return (unsigned)s < ZB_RADIO_SEQ_MAX ? n[s] : "?";
}

const char *zb_radio_proto_name(zb_radio_proto_t p)
{
    static const char *const n[ZB_RADIO_PROTO_MAX] = {"any", "zstack", "ezsp", "zboss"};
    return (unsigned)p < ZB_RADIO_PROTO_MAX ? n[p] : "?";
}

bool zb_radio_seq_run(const zb_radio_io_t *io, zb_radio_proto_t p, zb_radio_seq_t s)
{
    int n;
    const zb_radio_step_t *st = zb_radio_seq(p, s, &n);
    if (!st || !io->line)
        return false;
    for (int i = 0; i < n; i++) {
        if (!zr_line(io, (zb_radio_line_t)st[i].line, st[i].asserted)) {
            zr_log(io, "%s/%s: line %s not wired", zb_radio_proto_name(p), zb_radio_seq_name(s), st[i].line ? "bsl" : "rst");
            return false;
        }
        zr_delay(io, st[i].ms);
    }
    zr_log(io, "%s/%s done", zb_radio_proto_name(p), zb_radio_seq_name(s));
    return true;
}

// ---------------------------------------------------------------- Z-Stack ZNP
int zb_radio_znp_request(const zb_radio_io_t *io, uint8_t cmd0, uint8_t cmd1, const uint8_t *pl, uint8_t pn,
                         uint8_t *rsp, size_t max, int timeout_ms)
{
    uint8_t f[MT_MAX_DATA + 5];
    size_t fl = mt_encode((uint16_t)(cmd0 << 8 | cmd1), pl, pn, f, sizeof(f));
    if (!fl || io->write(io->ctx, f, fl) < 0)
        return -1;
    const uint8_t want0 = (uint8_t)((cmd0 & 0x1f) | 0x60); // SRSP of the same subsystem
    int len = 0;
    for (int64_t dl = zr_now_ms() + timeout_ms;;) {
        int b = zr_rd(io, dl);
        if (b < 0)
            return -1;
        if (len == 0 && b != MT_SOF)
            continue; // resync to SOF
        f[len++] = (uint8_t)b;
        if (len >= 5 && len == f[1] + 5) {
            if (mt_fcs(f + 1, len - 2) == f[len - 1] && f[2] == want0 && f[3] == cmd1) {
                int n = len - 5 > (int)max ? (int)max : len - 5;
                if (n)
                    memcpy(rsp, f + 4, n);
                return n;
            }
            len = 0; // other frame (AREQ, bad FCS): keep waiting for ours
        } else if (len >= (int)sizeof(f)) {
            len = 0;
        }
    }
}

bool zb_radio_znp_ping(const zb_radio_io_t *io, uint16_t *cap)
{
    uint8_t pl[4];
    int n = zb_radio_znp_request(io, 0x21, 0x01, NULL, 0, pl, sizeof(pl), 700);
    if (n < 0)
        return false;
    if (cap)
        *cap = n >= 2 ? (uint16_t)(pl[0] | pl[1] << 8) : (n ? pl[0] : 0);
    return true;
}

bool zb_radio_znp_version(const zb_radio_io_t *io, znp_version_t *v)
{
    uint8_t pl[16];
    int n = zb_radio_znp_request(io, 0x21, 0x02, NULL, 0, pl, sizeof(pl), 700);
    return n >= 0 && znp_parse_version(pl, n, v);
}

bool zb_radio_znp_ieee(const zb_radio_io_t *io, uint8_t ieee[8], uint8_t *dev_state)
{
    uint8_t pl[32];
    int n = zb_radio_znp_request(io, 0x27, 0x00, NULL, 0, pl, sizeof(pl), 700);
    if (n < 9 || pl[0])
        return false;
    memcpy(ieee, pl + 1, 8);
    if (dev_state)
        *dev_state = n >= 13 ? pl[12] : 0xFF;
    return true;
}

// ---------------------------------------------------------------- ZBOSS NCP
typedef struct {
    const zb_radio_io_t *io;
    uint16_t cmd;
    uint8_t tsn;
    uint8_t *rsp;
    int max, got; // got: -1 waiting, else payload length (status checked)
} zbs_wait_t;

static void zbs_frame(const zbs_ll_t *f, void *arg)
{
    zbs_wait_t *w = arg;
    if (f->flags & ZBS_FLAG_ACK)
        return;
    uint8_t ack[ZBS_LL_HDR];
    w->io->write(w->io->ctx, ack, zbs_build_ack((uint8_t)((f->flags >> 2) & 3), ack));
    zbs_hl_t h;
    if (w->got >= 0 || !zbs_hl_parse(f->body, f->len, &h) || h.type != ZBS_TYPE_RESPONSE || h.cmd != w->cmd || h.tsn != w->tsn)
        return;
    if (h.status) {
        w->got = -2;
        return;
    }
    w->got = h.len > w->max ? w->max : h.len;
    memcpy(w->rsp, h.data, w->got);
}

static int zbs_request(const zb_radio_io_t *io, zbs_parser_t *p, uint8_t seq, uint16_t cmd, const uint8_t *d, size_t n,
                       uint8_t *rsp, int max, int timeout_ms)
{
    uint8_t wire[64];
    zbs_wait_t w = {io, cmd, (uint8_t)(seq + 0x40), rsp, max, -1};
    size_t wl = zbs_build_request(seq, false, cmd, w.tsn, d, n, wire, sizeof(wire));
    if (!wl || io->write(io->ctx, wire, wl) < 0)
        return -1;
    for (int64_t dl = zr_now_ms() + timeout_ms; w.got == -1 && zr_now_ms() < dl;) {
        int r = io->read(io->ctx, wire, sizeof(wire), 20);
        if (r > 0)
            zbs_parser_feed(p, wire, (size_t)r, zbs_frame, &w);
    }
    return w.got < 0 ? -1 : w.got;
}

bool zb_radio_zboss_probe(const zb_radio_io_t *io, zb_radio_zboss_info_t *out, int timeout_ms)
{
    static zbs_parser_t p; // 1 KB frame buffer: static (single-threaded probe use)
    uint8_t r[16];
    memset(out, 0, sizeof(*out));
    zbs_parser_reset(&p);
    if (zbs_request(io, &p, 0, ZBS_GET_MODULE_VERSION, NULL, 0, r, sizeof(r), timeout_ms) < 12)
        return false;
    memcpy(out->fw, r, 4);
    memcpy(out->stack, r + 4, 4);
    out->protocol = mt_le32(r + 8);
    static const uint8_t ifc = 0;
    if (zbs_request(io, &p, 1, ZBS_GET_LOCAL_IEEE_ADDR, &ifc, 1, r, sizeof(r), timeout_ms) >= 9)
        memcpy(out->ieee, r + 1, 8);
    return true;
}

// ---------------------------------------------------------------- TI ROM bootloader
#define BSL_ACK 0xCC
#define BSL_NACK 0x33
#define BSL_CMD_GET_CHIP_ID 0x28
#define BSL_CMD_GET_STATUS 0x23
#define BSL_CMD_MEMORY_READ 0x2A
#define BSL_STATUS_SUCCESS 0x40

static int bsl_wait_ack(const zb_radio_io_t *io, int timeout_ms) // 1 ACK, 0 NACK, -1 timeout; other bytes skipped
{
    int64_t dl = zr_now_ms() + timeout_ms;
    for (int b; (b = zr_rd(io, dl)) >= 0;)
        if (b == BSL_ACK || b == BSL_NACK)
            return b == BSL_ACK;
    return -1;
}

static int bsl_recv(const zb_radio_io_t *io, uint8_t *out, size_t max, int timeout_ms) // [size][chk][data]
{
    int64_t dl = zr_now_ms() + timeout_ms;
    int size;
    while ((size = zr_rd(io, dl)) == 0) {
    }
    int chk = zr_rd(io, dl), n = size - 2;
    uint8_t tmp[64];
    if (size < 2 || chk < 0 || n > (int)sizeof(tmp))
        return -1;
    for (int i = 0; i < n; i++) {
        int b = zr_rd(io, dl);
        if (b < 0)
            return -1;
        tmp[i] = (uint8_t)b;
    }
    if (bsl_checksum(tmp, n) != (uint8_t)chk)
        return -1;
    static const uint8_t ack[2] = {0x00, BSL_ACK};
    io->write(io->ctx, ack, 2);
    int c = n > (int)max ? (int)max : n;
    memcpy(out, tmp, c);
    return c;
}

static int bsl_cmd(const zb_radio_io_t *io, const uint8_t *c, size_t n, uint8_t *pkt, size_t max)
{
    uint8_t f[16];
    if (n + 2 > sizeof(f))
        return -1;
    f[0] = (uint8_t)(n + 2);
    f[1] = bsl_checksum(c, n);
    memcpy(f + 2, c, n);
    if (io->write(io->ctx, f, n + 2) < 0 || bsl_wait_ack(io, 2000) != 1)
        return -1;
    return pkt ? bsl_recv(io, pkt, max, 1500) : 0;
}

static bool bsl_status_ok(const zb_radio_io_t *io)
{
    uint8_t c = BSL_CMD_GET_STATUS, st[4];
    return bsl_cmd(io, &c, 1, st, sizeof(st)) >= 1 && st[0] == BSL_STATUS_SUCCESS;
}

// CC26xx: addr(BE) + width code 1 (32 bit) + count 1; CC2538: addr(BE) + width 4 bytes.
static bool bsl_read32(const zb_radio_io_t *io, uint32_t a, bool cc2538, uint8_t out[4])
{
    uint8_t c[7] = {BSL_CMD_MEMORY_READ, a >> 24, a >> 16, a >> 8, a, cc2538 ? 4 : 1, 1}, p[8];
    return bsl_cmd(io, c, cc2538 ? 6 : 7, p, sizeof(p)) >= 4 && bsl_status_ok(io) && memcpy(out, p, 4);
}

static void bsl_ieee(const zb_radio_io_t *io, uint32_t lo, uint32_t hi, uint8_t ieee[8]) // CC26xx: LE words, lo first
{
    uint8_t a[8];
    if (bsl_read32(io, lo, false, a) && bsl_read32(io, hi, false, a + 4))
        memcpy(ieee, a, 8);
}

static bool ti_identify(const zb_radio_io_t *io, char *model, size_t msize, uint8_t ieee[8])
{
    static const uint8_t sync[2] = {0x55, 0x55};
    io->write(io->ctx, sync, 2);
    if (bsl_wait_ack(io, 2500) != 1) {
        zr_log(io, "ti bsl: no sync ACK");
        return false;
    }
    uint8_t c = BSL_CMD_GET_CHIP_ID, id[8], dev[4], w[4], lo[4], hi[4];
    if (bsl_cmd(io, &c, 1, id, sizeof(id)) < 4 || !bsl_status_ok(io)) {
        zr_log(io, "ti bsl: GET_CHIP_ID failed");
        return false;
    }
    switch (ti_family(id)) {
    case TI_FAM_CC2538:
        snprintf(model, msize, "CC2538");
        if (bsl_read32(io, 0x00280028, true, lo) && bsl_read32(io, 0x0028002C, true, hi)) {
            bool oui_first = lo[0] == 0x00 && lo[1] == 0x12 && lo[2] == 0x4b; // bytes MSB first in flash
            for (int i = 0; i < 4; i++) {
                ieee[7 - i] = (oui_first ? lo : hi)[i];
                ieee[3 - i] = (oui_first ? hi : lo)[i];
            }
        }
        return true;
    case TI_FAM_CC26X4:
        if (!bsl_read32(io, 0x50000800 + 0x318, false, dev) || !bsl_read32(io, 0x50000800 + 0x0a0, false, w))
            return false;
        ti_m33_model(dev, w, model, msize);
        bsl_ieee(io, 0x50000800 + 0x2f0, 0x50000800 + 0x2f4, ieee);
        return true;
    default:
        if (!bsl_read32(io, 0x50001318, false, dev) || !bsl_read32(io, 0x00057fb4, false, w))
            return false;
        ti_chip_model(id, ti_wafer_id(dev), ti_pg_rev(dev), w[1], model, msize);
        bsl_ieee(io, 0x500012f0, 0x500012f4, ieee);
        return true;
    }
}

bool zb_radio_ti_identify(const zb_radio_io_t *io, char *model, size_t msize, uint8_t ieee[8])
{
    if (!io->line) {
        zr_log(io, "ti bsl: no rst/bsl lines, chip model unknown");
        return false;
    }
    char m[40] = "";
    uint8_t ie[8] = {0};
    bool ok = zb_radio_seq_run(io, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_BSL);
    if (ok) {
        zr_drain(io); // whatever the application sent while resetting
        ok = ti_identify(io, m, sizeof(m), ie);
    }
    zb_radio_seq_run(io, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_RUN); // never leave the chip in the bootloader, also on error
    if (ok) {
        snprintf(model, msize, "%s", m);
        if (ieee)
            memcpy(ieee, ie, 8);
        zr_log(io, "ti bsl: model %s", m);
    }
    return ok;
}

// ---------------------------------------------------------------- Espressif ROM loader (ZBOSS NCP on ESP32-H2/C6)
static void esp_slip_send(const zb_radio_io_t *io, uint8_t op, const uint8_t *d, uint16_t n)
{
    uint8_t f[96];
    size_t k = 0;
    uint8_t h[8] = {0x00, op, (uint8_t)n, (uint8_t)(n >> 8), 0, 0, 0, 0}; // checksum only matters for data commands
    f[k++] = 0xC0;
    for (int i = 0; i < 8 + n && k + 3 < sizeof(f); i++) {
        uint8_t b = i < 8 ? h[i] : d[i - 8];
        if (b == 0xC0 || b == 0xDB) {
            f[k++] = 0xDB;
            f[k++] = b == 0xC0 ? 0xDC : 0xDD;
        } else
            f[k++] = b;
    }
    f[k++] = 0xC0;
    io->write(io->ctx, f, k);
}

// One response to op: payload (data after the 8-byte header, status included) -> out; length or -1 at the timeout.
static int esp_slip_resp(const zb_radio_io_t *io, uint8_t op, uint8_t *out, int max, int ms)
{
    uint8_t f[64];
    int n = -1; // -1: outside a frame
    bool esc = false;
    for (int64_t dl = zr_now_ms() + ms;;) {
        int c = zr_rd(io, dl);
        if (c < 0)
            return -1;
        if (c == 0xC0) {
            if (n >= 8 && f[0] == 0x01 && f[1] == op) {
                int len = n - 8 < max ? n - 8 : max;
                memcpy(out, f + 8, (size_t)len);
                return len;
            }
            n = 0;
            esc = false;
        } else if (n >= 0) {
            if (esc)
                c = c == 0xDC ? 0xC0 : c == 0xDD ? 0xDB : c;
            esc = !esc && c == 0xDB;
            if (!esc && n < (int)sizeof(f))
                f[n++] = (uint8_t)c;
        }
    }
}

const char *zb_radio_esp_chip_name(uint32_t id)
{
    static const struct { uint8_t id; const char *n; } t[] = {
        {0, "ESP32"}, {2, "ESP32-S2"}, {5, "ESP32-C3"}, {9, "ESP32-S3"}, {12, "ESP32-C2"}, {13, "ESP32-C6"},
        {16, "ESP32-H2"}, {18, "ESP32-P4"}, {20, "ESP32-C61"}, {23, "ESP32-C5"},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (t[i].id == id)
            return t[i].n;
    return NULL;
}

static bool esp_identify(const zb_radio_io_t *io, char *model, size_t msize)
{
    static const uint8_t sync[36] = {0x07, 0x07, 0x12, 0x20, [4 ... 35] = 0x55};
    uint8_t r[32];
    bool synced = false;
    for (int i = 0; i < 10 && !synced; i++) {
        esp_slip_send(io, 0x08, sync, sizeof(sync));
        synced = esp_slip_resp(io, 0x08, r, sizeof(r), 300) >= 0;
    }
    if (!synced)
        return false;
    zr_delay(io, 50);
    zr_drain(io); // the ROM answers every SYNC several times
    int n = -1;
    for (int i = 0; i < 3 && n < 0; i++) {
        esp_slip_send(io, 0x14, NULL, 0); // GET_SECURITY_INFO: flags(4) key_purposes(1+7) chip_id(4) eco(4) + status
        n = esp_slip_resp(io, 0x14, r, sizeof(r), 500);
    }
    if (n < 16)
        return false;
    uint32_t id = r[12] | r[13] << 8 | r[14] << 16 | (uint32_t)r[15] << 24;
    const char *nm = zb_radio_esp_chip_name(id);
    if (nm)
        snprintf(model, msize, "%s", nm);
    else
        snprintf(model, msize, "ESP chip %lu", (unsigned long)id);
    return true;
}

bool zb_radio_esp_identify(const zb_radio_io_t *io, char *model, size_t msize, int run_baud)
{
    if (!io->line) {
        zr_log(io, "esp rom: no rst/bsl lines, chip model unknown");
        return false;
    }
    char m[40] = "";
    bool ok = zb_radio_seq_run(io, ZB_RADIO_ZBOSS, ZB_RADIO_SEQ_BSL);
    if (ok) {
        if (io->set_baud)
            io->set_baud(io->ctx, 115200); // the ROM loader talks 115200
        zr_drain(io);
        ok = esp_identify(io, m, sizeof(m));
        if (io->set_baud && run_baud > 0)
            io->set_baud(io->ctx, run_baud); // back BEFORE "run": the NCP greets at its own baud
    }
    zb_radio_seq_run(io, ZB_RADIO_ZBOSS, ZB_RADIO_SEQ_RUN); // never leave the chip in the ROM loader, also on error
    if (ok) {
        snprintf(model, msize, "%s", m);
        zr_log(io, "esp rom: model %s", m);
    }
    return ok;
}

// ---------------------------------------------------------------- one-call probe
bool zb_radio_probe(const zb_radio_io_t *io, zb_radio_proto_t p, bool ti_bsl, zb_radio_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->proto = p;
    switch (p) {
    case ZB_RADIO_ZSTACK: {
        zr_drain(io);
        if (!zb_radio_znp_ping(io, NULL) && !zb_radio_znp_ping(io, NULL))
            return false;
        if (zb_radio_znp_version(io, &o->znp)) {
            const char *pn = o->znp.product == 1 ? "3.x.0" : o->znp.product == 2 ? "3.0.x" : "1.2";
            int k = snprintf(o->fw, sizeof(o->fw), "Z-Stack %s %u.%u.%u", pn, o->znp.major, o->znp.minor, o->znp.maint);
            if (o->znp.has_rev && k > 0 && k < (int)sizeof(o->fw))
                snprintf(o->fw + k, sizeof(o->fw) - k, " %lu", (unsigned long)o->znp.rev);
        }
        zb_radio_znp_ieee(io, o->ieee, NULL);
        if (ti_bsl) {
            uint8_t ie[8] = {0};
            if (zb_radio_ti_identify(io, o->chip, sizeof(o->chip), ie) && !o->ieee[0] && !o->ieee[7])
                memcpy(o->ieee, ie, 8);
        }
        return true;
    }
    case ZB_RADIO_EZSP: {
        zb_radio_ezsp_info_t *e = &o->ezsp;
        if (!zb_radio_ezsp_probe(io, e))
            return false;
        char sv[16];
        ezsp_stack_str(e->stack_ver, sv, sizeof(sv));
        snprintf(o->fw, sizeof(o->fw), "EmberZNet %s build %d (EZSP v%u)", sv, e->build < 0 ? 0 : e->build, e->proto);
        snprintf(o->chip, sizeof(o->chip), "%s", e->chip);
        memcpy(o->ieee, e->eui64, 8);
        if (e->have_bl && e->bl_ver != 0xFFFF && e->bl_ver)
            snprintf(o->bl, sizeof(o->bl), "%u.%02u.%02u", (e->bl_ver >> 12) & 0xF, (e->bl_ver >> 8) & 0xF, e->bl_ver & 0xFF);
        return true;
    }
    case ZB_RADIO_ZBOSS: {
        zb_radio_zboss_info_t *z = &o->zboss;
        if (ti_bsl && zb_radio_esp_identify(io, o->chip, sizeof(o->chip), ZB_RADIO_ZBOSS_BAUD))
            zr_delay(io, 500); // NCP boot after "run"
        zr_drain(io);
        if (!zb_radio_zboss_probe(io, z, 1500))
            return false;
        snprintf(o->fw, sizeof(o->fw), "ZBOSS %u.%u.%u.%u/%u.%u.%u.%u", z->fw[3], z->fw[2], z->fw[1], z->fw[0], z->stack[3],
                 z->stack[2], z->stack[1], z->stack[0]);
        memcpy(o->ieee, z->ieee, 8);
        return true;
    }
    default:
        return false;
    }
}

// Radio helpers (radio/zb_radio*.c) against a simulated radio behind zb_radio_io_t: sequences, ZNP, ZBOSS, TI ROM
// bootloader, EZSP RSTACK + Gecko menu, autodetect.
#include "zb_radio.h"
#include "mt.h"
#include "zboss_frame.h"
#include "zb_ash_codec.h"
#include "zb_radio_fw.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef enum { SIM_NONE, SIM_ZNP, SIM_ZBOSS, SIM_EZSP, SIM_GECKO, SIM_NCP } sim_kind_t;
static struct {
    sim_kind_t kind;
    int baud, want_baud; // answers only at want_baud
    bool in_bsl;         // TI ROM bootloader active (entered by the ZSTACK "bsl" sequence)
    bool in_rom;         // Espressif ROM loader active (ZBOSS sim, BSL held while reset is released)
    int rom_baud_seen;   // host baud while the ROM got its first SYNC
    int rst, bsl;        // line states (asserted)
    uint8_t q[512];
    int qh, qt;
    char trace[256];
    uint8_t in[256];
    int in_n;
    const char *board, *mfg; // SIM_NCP: MFG tokens
    uint8_t ncp_frm, bl_status;
    int launched;            // launchStandaloneBootloader mode seen (+1)
} S;

static void push(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) S.q[S.qt++ % sizeof(S.q)] = d[i];
}

static void bsl_pkt(const uint8_t *d, int n) // ACK + [size][chk][data]
{
    uint8_t h[4] = {0x00, 0xCC, (uint8_t)(n + 2), 0};
    for (int i = 0; i < n; i++) h[3] += d[i];
    push(h, 4);
    push(d, n);
}

static void zbs_resp(uint8_t seq, uint16_t cmd, uint8_t tsn, const uint8_t *d, size_t n)
{
    uint8_t ack[7], f[64], *b = f + 9;
    push(ack, zbs_build_ack(seq, ack));
    size_t body = 7 + n;
    b[0] = 0; b[1] = ZBS_TYPE_RESPONSE; b[2] = cmd; b[3] = cmd >> 8; b[4] = tsn; b[5] = 0; b[6] = 0;
    memcpy(b + 7, d, n);
    f[0] = ZBS_SIG0; f[1] = ZBS_SIG1; f[2] = (uint8_t)(body + 7); f[3] = 0; f[4] = ZBS_API_HL;
    f[5] = ZBS_FLAG_FIRST | ZBS_FLAG_LAST; f[6] = zbs_crc8(f + 2, 4);
    uint16_t c = zbs_crc16(b, body);
    f[7] = c; f[8] = c >> 8;
    push(f, 9 + body);
}

// SIM_NCP: EmberZNet NCP (EZSP v7, legacy frames) behind ASH
static void ncp_reply(uint8_t host_ctl, uint8_t seq, uint8_t id, const uint8_t *b, size_t n)
{
    uint8_t body[64], out[140];
    body[0] = (uint8_t)((S.ncp_frm << 4) | ((((host_ctl >> 4) & 7) + 1) & 7));
    S.ncp_frm = (S.ncp_frm + 1) & 7;
    body[1] = seq; body[2] = 0x80; body[3] = id;
    memcpy(body + 4, b, n);
    ash_randomize(body + 1, 3 + n);
    int l = ash_build(body, 4 + n, out, sizeof(out));
    push(out, (size_t)l);
}

static void ncp_frame(uint8_t *f, int n)
{
    if ((n = ash_unstuff_check(f, (size_t)n)) < 1) return;
    if (f[0] == 0xC0) { static const uint8_t ra[] = {0xC1, 0x02, 0x0B}; uint8_t o[16]; S.ncp_frm = 0; push(o, (size_t)ash_build(ra, 3, o, sizeof(o))); return; }
    if (f[0] & 0x80 || n < 4) return; // ACK / NAK
    ash_randomize(f + 1, (size_t)(n - 1));
    uint8_t seq = f[1], id = f[3], r[40];
    size_t rn = 0;
    if (id == 0x00) { r[0] = 7; r[1] = 2; r[2] = 0x00; r[3] = 0x74; rn = 4; }
    else if (id == 0xAA) { r[0] = 1; rn = 1; }
    else if (id == 0x26) { for (int i = 0; i < 8; i++) r[i] = (uint8_t)(i + 1); rn = 8; }
    else if (id == 0x0B) { const char *t = n > 4 && f[4] == 0x02 ? S.board : S.mfg; size_t l = strlen(t); r[0] = (uint8_t)l; memcpy(r + 1, t, l); rn = 1 + l; }
    else if (id == 0x91) { r[0] = 0x01; r[1] = 0x19; r[2] = 4; r[3] = 24; r[4] = 1; rn = 5; } // micro 24 on every EFR32
    else if (id == 0x8F) { S.launched = n > 4 ? f[4] + 1 : 0; r[0] = S.bl_status; rn = 1; }
    else return;
    ncp_reply(f[0], seq, id, r, rn);
}

static int sim_write(void *ctx, const uint8_t *d, size_t n)
{
    if (S.in_rom) { // SLIP frames: C0 00 op lenL lenH chk(4) data C0 (no escapes in our requests)
        if (S.baud != 115200) return (int)n;
        if (n >= 10 && d[0] == 0xC0 && d[1] == 0x00) {
            if (!S.rom_baud_seen) S.rom_baud_seen = S.baud;
            uint8_t op = d[2];
            if (op == 0x08) { static const uint8_t r[] = {0xC0, 1, 8, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xC0}; push(r, sizeof(r)); push(r, sizeof(r)); }
            if (op == 0x14) { // flags 4, purposes 1+7, chip_id 16 (an escaped 0xC0 in eco to test SLIP decode), status 2
                static const uint8_t r[] = {0xC0, 1, 0x14, 22, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0,
                                            0xDB, 0xDC, 0, 0, 0, 0, 0, 0xC0};
                push(r, sizeof(r));
            }
        }
        return (int)n;
    }
    if (S.baud != S.want_baud) return (int)n; // wrong baud: garbage for the radio
    if (S.in_bsl) {
        for (size_t i = 0; i < n; i++) S.in[S.in_n++] = d[i];
        if (S.in_n == 2 && S.in[0] == 0x55 && S.in[1] == 0x55) { uint8_t a[2] = {0, 0xCC}; push(a, 2); S.in_n = 0; }
        else if (S.in_n == 2 && S.in[0] == 0x00 && S.in[1] == 0xCC) S.in_n = 0; // our ACK of a packet
        else if (S.in_n >= 2 && S.in_n == S.in[0]) {
            uint8_t cmd = S.in[2];
            if (cmd == 0x28) { static const uint8_t id[4] = {0x32, 0x02, 0x00, 0x00}; bsl_pkt(id, 4); }
            else if (cmd == 0x23) { uint8_t st = 0x40; bsl_pkt(&st, 1); }
            else if (cmd == 0x2A) {
                uint32_t a = (uint32_t)S.in[3] << 24 | S.in[4] << 16 | S.in[5] << 8 | S.in[6];
                uint8_t w[4] = {0};
                if (a == 0x50001318) { w[1] = 0x10; w[2] = 0xb4; w[3] = 0x3b; } // wafer bb41, pg 3
                if (a == 0x00057fb4) w[1] = 0xc1;
                if (a == 0x500012f0) { w[0] = 0x11; w[1] = 0x22; w[2] = 0x33; w[3] = 0x44; }
                if (a == 0x500012f4) { w[0] = 0x4b; w[1] = 0x12; w[2] = 0x00; w[3] = 0x00; }
                bsl_pkt(w, 4);
            }
            S.in_n = 0;
        }
        return (int)n;
    }
    if (S.kind == SIM_ZNP && n >= 5 && d[0] == 0xFE) {
        uint16_t cmd = (uint16_t)(d[2] << 8 | d[3]);
        uint8_t f[40];
        size_t fl = 0;
        if (cmd == MT_SYS_PING) { uint8_t p[2] = {0x59, 0x06}; fl = mt_encode(0x6101, p, 2, f, sizeof(f)); }
        if (cmd == MT_SYS_VERSION) { uint8_t p[9] = {2, 1, 2, 7, 1, 0x0e, 0x2d, 0x35, 0x01}; fl = mt_encode(0x6102, p, 9, f, sizeof(f)); }
        if (cmd == MT_UTIL_GET_DEVICE_INFO) {
            uint8_t p[14] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 1, 9, 0};
            uint8_t ar[6] = {0x45, 0xC0, 0x09}; // unrelated AREQ first: must be skipped
            size_t al = mt_encode(0x45C0, ar, 1, f, sizeof(f));
            push(f, al);
            fl = mt_encode(0x6700, p, 14, f, sizeof(f));
        }
        push(f, fl);
    } else if (S.kind == SIM_ZBOSS && n > 9 && d[0] == ZBS_SIG0 && !(d[5] & ZBS_FLAG_ACK)) {
        uint16_t cmd = (uint16_t)(d[9 + 2] | d[9 + 3] << 8);
        uint8_t seq = (d[5] >> 2) & 3, tsn = d[9 + 4];
        if (cmd == ZBS_GET_MODULE_VERSION) { uint8_t v[12] = {0, 2, 3, 1, 0, 6, 5, 4, 1, 0, 0, 0}; zbs_resp(seq, cmd, tsn, v, 12); }
        if (cmd == ZBS_GET_LOCAL_IEEE_ADDR) { uint8_t v[9] = {0, 0xa1, 2, 3, 4, 5, 6, 7, 0xa8}; zbs_resp(seq, cmd, tsn, v, 9); }
    } else if (S.kind == SIM_EZSP) {
        for (size_t i = 0; i + 1 < n; i++)
            if (d[i] == 0xC0 && d[i + 1] == 0x38) { static const uint8_t ra[] = {0x1A, 0xC1, 0x02, 0x0B, 0x0A, 0x52, 0x7E}; push(ra, sizeof(ra)); }
    } else if (S.kind == SIM_NCP) {
        for (size_t i = 0; i < n; i++) {
            if (d[i] == 0x1A) S.in_n = 0; // CANCEL
            else if (d[i] == 0x7E) { if (S.in_n) ncp_frame(S.in, S.in_n); S.in_n = 0; }
            else if (S.in_n < (int)sizeof(S.in)) S.in[S.in_n++] = d[i];
        }
    } else if (S.kind == SIM_GECKO && n == 1 && d[0] == '\r') {
        static const char m[] = "\r\nGecko Bootloader v2.04.02\r\n1. upload gbl\r\nBL > ";
        push((const uint8_t *)m, sizeof(m) - 1);
    }
    return (int)n;
}

static int sim_read(void *ctx, uint8_t *d, size_t max, int timeout_ms)
{
    size_t n = 0;
    while (n < max && S.qh != S.qt) d[n++] = S.q[S.qh++ % sizeof(S.q)];
    return (int)n;
}

static bool sim_line(void *ctx, zb_radio_line_t l, int st)
{
    int *v = l == ZB_RADIO_LINE_RST ? &S.rst : &S.bsl;
    int was_rst = S.rst;
    *v = st == ZB_RADIO_ASSERT;
    size_t k = strlen(S.trace);
    snprintf(S.trace + k, sizeof(S.trace) - k, "%c%d ", l == ZB_RADIO_LINE_RST ? 'R' : 'B', st);
    if (was_rst && !S.rst) S.in_bsl = S.kind == SIM_ZNP && S.bsl; // TI: BSL sampled when reset is released
    if (was_rst && !S.rst) S.in_rom = S.kind == SIM_ZBOSS && S.bsl; // ESP: strap pin sampled at reset release
    return true;
}

static bool sim_baud(void *ctx, int baud) { S.baud = baud; S.qh = S.qt = 0; return true; }
static void sim_delay(void *ctx, int ms) {}

static const zb_radio_io_t io = {sim_write, sim_read, sim_line, sim_baud, sim_delay, NULL, NULL};

static void sim(sim_kind_t k, int baud)
{
    memset(&S, 0, sizeof(S));
    S.kind = k;
    S.baud = S.want_baud = baud;
}

int main(void)
{
    // sequence table
    int n;
    CHECK(zb_radio_seq(ZB_RADIO_ANY, ZB_RADIO_SEQ_RESET, &n) == NULL && n == 0);
    CHECK(zb_radio_seq(ZB_RADIO_EZSP, ZB_RADIO_SEQ_REJOIN, &n) == NULL);
    CHECK(zb_radio_seq_lines(ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_RESET) == 1);
    CHECK(zb_radio_seq_lines(ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_REJOIN) == 2);
    CHECK(zb_radio_seq_lines(ZB_RADIO_EZSP, ZB_RADIO_SEQ_BSL) == 3);
    CHECK(zb_radio_seq_lines(ZB_RADIO_ZBOSS, ZB_RADIO_SEQ_BSL) == 3);
    sim(SIM_NONE, 115200);
    CHECK(zb_radio_seq_run(&io, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_BSL));
    CHECK(!strcmp(S.trace, "R1 B1 R0 B0 "));
    zb_radio_io_t nl = io;
    nl.line = NULL;
    CHECK(!zb_radio_seq_run(&nl, ZB_RADIO_ZSTACK, ZB_RADIO_SEQ_RESET));

    // Z-Stack
    sim(SIM_ZNP, 115200);
    zb_radio_info_t inf;
    char s[32];
    CHECK(zb_radio_probe(&io, ZB_RADIO_ZSTACK, false, &inf));
    CHECK(!strcmp(inf.fw, "Z-Stack 3.x.0 2.7.1 20262158"));
    zb_radio_ieee_str(inf.ieee, s, sizeof(s));
    CHECK(!strcmp(s, "08:07:06:05:04:03:02:01"));
    // + TI ROM bootloader (CC2652P2 launchpad: chip 3202, wafer bb41, pg 3, mode_cfg c1)
    CHECK(zb_radio_probe(&io, ZB_RADIO_ZSTACK, true, &inf));
    CHECK(!strcmp(inf.chip, "CC2652P2_launchpad"));
    CHECK(!S.in_bsl && !S.rst && !S.bsl); // left the bootloader
    uint8_t ie[8];
    char model[40] = "";
    CHECK(zb_radio_ti_identify(&io, model, sizeof(model), ie));
    zb_radio_ieee_str(ie, s, sizeof(s));
    CHECK(!strcmp(s, "00:00:12:4B:44:33:22:11"));
    CHECK(!zb_radio_probe(&io, ZB_RADIO_EZSP, false, &inf) || 1); // ZNP does not answer ASH (just must not hang)

    // ZBOSS
    sim(SIM_ZBOSS, 115200);
    CHECK(zb_radio_probe(&io, ZB_RADIO_ZBOSS, false, &inf));
    CHECK(!strcmp(inf.fw, "ZBOSS 1.3.2.0/4.5.6.0"));
    zb_radio_ieee_str(inf.ieee, s, sizeof(s));
    CHECK(!strcmp(s, "A8:07:06:05:04:03:02:A1"));

    // ZBOSS + Espressif ROM loader (ESP32-H2): BSL at 115200, NCP baud restored before "run"
    sim(SIM_ZBOSS, 460800);
    CHECK(zb_radio_probe(&io, ZB_RADIO_ZBOSS, true, &inf));
    CHECK(!strcmp(inf.chip, "ESP32-H2") && S.rom_baud_seen == 115200);
    CHECK(S.baud == 460800 && !S.in_rom && !S.rst && !S.bsl);
    CHECK(!strcmp(inf.fw, "ZBOSS 1.3.2.0/4.5.6.0"));
    sim(SIM_ZBOSS, 460800);
    CHECK(zb_radio_esp_identify(&io, model, sizeof(model), 460800) && !strcmp(model, "ESP32-H2"));
    sim(SIM_NONE, 460800); // ROM silent: false, still "run" and baud restored
    S.trace[0] = 0;
    CHECK(!zb_radio_esp_identify(&io, model, sizeof(model), 460800));
    CHECK(S.baud == 460800 && !strcmp(S.trace, "B1 R1 R0 B0 B0 R1 R0 "));
    CHECK(!zb_radio_esp_identify(&nl, model, sizeof(model), 460800));
    CHECK(!strcmp(zb_radio_esp_chip_name(13), "ESP32-C6") && !zb_radio_esp_chip_name(99));

    // EZSP RSTACK, Gecko menu
    sim(SIM_EZSP, 115200);
    CHECK(zb_radio_ezsp_ping(&io, 200));
    // EZSP probe: series from the MFG tokens, never from the micro byte
    sim(SIM_NCP, 115200);
    S.board = "Dongle-M"; S.mfg = "SONOFF";
    CHECK(zb_radio_probe(&io, ZB_RADIO_EZSP, false, &inf));
    CHECK(!strcmp(inf.chip, "EFR32MG24") && !strcmp(inf.ezsp.chip, "EFR32MG24") && inf.ezsp.micro == 24 && inf.ezsp.plat == 4);
    CHECK(!strcmp(inf.fw, "EmberZNet 7.4.0.0 build 0 (EZSP v7)") && !strcmp(inf.bl, "1.09.01"));
    sim(SIM_NCP, 115200);
    S.board = ""; S.mfg = "";
    CHECK(zb_radio_probe(&io, ZB_RADIO_EZSP, false, &inf) && !strcmp(inf.chip, "EFR32"));
    sim(SIM_NCP, 115200);
    S.board = "ZB-GW03"; S.mfg = "";
    CHECK(zb_radio_probe(&io, ZB_RADIO_EZSP, false, &inf) && !strcmp(inf.chip, "EFR32MG21"));
    // launchStandaloneBootloader: mode 1, status 0 = ok, non-zero = refused, silent NCP = false
    sim(SIM_NCP, 115200);
    CHECK(zb_radio_ezsp_launch_bootloader(&io) && S.launched == 2);
    sim(SIM_NCP, 115200);
    S.bl_status = 0x35;
    CHECK(!zb_radio_ezsp_launch_bootloader(&io) && S.launched == 2);
    sim(SIM_NONE, 115200);
    CHECK(!zb_radio_ezsp_launch_bootloader(&io));

    sim(SIM_GECKO, 115200);
    char bl[16] = "";
    CHECK(zb_radio_gecko_menu(&io, bl, sizeof(bl)) && !strcmp(bl, "2.04.02"));

    // autodetect: ZBOSS NCP at 460800, EZSP at the board's 230400
    sim(SIM_ZBOSS, 0);
    S.want_baud = 460800;
    zb_radio_detect_cfg_t dc = {ZB_RADIO_ZBOSS, 0, true};
    zb_radio_detect_t d;
    zb_radio_detect(&io, &dc, &d);
    CHECK(d.proto == ZB_RADIO_ZBOSS && d.baud == 460800);
    sim(SIM_EZSP, 0);
    S.want_baud = 230400;
    dc = (zb_radio_detect_cfg_t){ZB_RADIO_EZSP, 230400, false};
    zb_radio_detect(&io, &dc, &d);
    CHECK(d.proto == ZB_RADIO_EZSP && d.baud == 230400 && !d.boot_only);

    // parse helpers
    uint8_t id[4] = {0x31, 0x02, 0, 0};
    ti_chip_model(id, 0xbb41, 3, 0, model, sizeof(model));
    CHECK(!strcmp(model, "CC2652RB"));
    znp_version_t v;
    uint8_t vp[5] = {2, 2, 2, 6, 3};
    CHECK(znp_parse_version(vp, 5, &v) && v.product == 2 && !v.has_rev);

    printf(fails ? "test_radio: %d FAILED\n" : "test_radio: OK\n", fails);
    return fails != 0;
}

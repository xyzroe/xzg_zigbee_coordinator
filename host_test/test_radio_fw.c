// Host tests for radio_fw: EFR32 series map, flash base, Spinel + CPC probes against a fake radio, baud order.
#include <stdio.h>
#include <string.h>
#include "zb_flash.h"
#include "zb_radio_fw.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef enum { R_NONE, R_SPINEL, R_CPC, R_CLI } rk_t;
static struct {
    rk_t kind;
    int baud, want_baud;
    bool bad_fcs, unsolicited;
    uint8_t q[512];
    int qh, qt;
    uint8_t tx[64];
    int tx_n;
    char bauds[64];
} R;

static void push(const uint8_t *d, size_t n) { for (size_t i = 0; i < n; i++) R.q[R.qt++ % sizeof(R.q)] = d[i]; }

static uint16_t x25(const uint8_t *d, size_t n)
{
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0x8408 : c >> 1; }
    return (uint16_t)~c;
}
static uint16_t xm(const uint8_t *d, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) { c ^= (uint16_t)(d[i] << 8); for (int k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1); }
    return c;
}

// HDLC-lite frame; escapes the mandatory bytes plus every 'S' (any escaped byte must decode)
static void hdlc_push(const uint8_t *p, size_t n, bool bad)
{
    uint8_t raw[128], out[300];
    size_t o = 0;
    memcpy(raw, p, n);
    uint16_t c = x25(raw, n) ^ (bad ? 1 : 0);
    raw[n++] = (uint8_t)c; raw[n++] = (uint8_t)(c >> 8);
    out[o++] = 0x7E;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = raw[i];
        if (b == 0x7E || b == 0x7D || b == 0x11 || b == 0x13 || b == 0xF8 || b == 'S') { out[o++] = 0x7D; out[o++] = b ^ 0x20; }
        else out[o++] = b;
    }
    out[o++] = 0x7E;
    push(out, o);
}

static const char NCPV[] = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Mar 12 2024";

static int r_write(void *ctx, const uint8_t *d, size_t n)
{
    if (R.tx_n == 0) { size_t k = n < sizeof(R.tx) ? n : sizeof(R.tx); memcpy(R.tx, d, k); R.tx_n = (int)k; }
    if (R.baud != R.want_baud) return (int)n;
    if (R.kind == R_SPINEL && n >= 5 && d[0] == 0x7E) {
        if (R.unsolicited) { uint8_t rs[] = {0x80, 0x06, 0x00, 0x72}; hdlc_push(rs, sizeof(rs), false); }
        uint8_t f[100] = {0x81, 0x06, 0x02};
        memcpy(f + 3, NCPV, sizeof(NCPV)); // with the NUL
        hdlc_push(f, 3 + sizeof(NCPV), R.bad_fcs);
    } else if (R.kind == R_CPC && n >= 7 && d[0] == 0x14) {
        if (R.unsolicited) { uint8_t g[] = {0x00, 0x14, 0x7E}; push(g, sizeof(g)); }
        uint8_t f[40] = {0x14, 0x00, 22, 0, 0xC4, 0, 0, 0x06, 0x01, 16, 0, 3, 0, 0, 0, 4, 0, 0, 0, 3, 0, 0, 0, 1, 0, 0, 0};
        uint16_t c = xm(f, 5); f[5] = c; f[6] = c >> 8;
        c = xm(f + 7, 20) ^ (R.bad_fcs ? 1 : 0); f[27] = c; f[28] = c >> 8;
        push(f, 29);
    } else if (R.kind == R_CLI && n >= 9 && memmem(d, n, "version\r\n", 9)) {
        static const char a[] = "\r\nZ3Light>version\r\nstack ver. [7.5.0 GA build 0]\r\n\r\nZ3Light>";
        push((const uint8_t *)a, sizeof(a) - 1);
    }
    return (int)n;
}
static int r_read(void *ctx, uint8_t *d, size_t max, int t)
{
    size_t n = 0;
    while (n < max && R.qh != R.qt) d[n++] = R.q[R.qh++ % sizeof(R.q)];
    return (int)n;
}
static bool r_baud(void *ctx, int b)
{
    size_t k = strlen(R.bauds);
    snprintf(R.bauds + k, sizeof(R.bauds) - k, "%d ", b);
    R.baud = b; R.qh = R.qt = 0; R.tx_n = 0;
    return true;
}
static void r_delay(void *ctx, int ms) {}
static const zb_radio_io_t io = {r_write, r_read, NULL, r_baud, r_delay, NULL, NULL};

static void radio(rk_t k, int baud) { memset(&R, 0, sizeof(R)); R.kind = k; R.baud = R.want_baud = baud; }

int main(void)
{
    // series map
    static const char *const m21[] = {"EFR32MG21", "efr32mg21a020f768", "EFR32BG21", "Sonoff ZBDongle-E", "Dongle-E",
                                      "Dongle-LMG21", "ZB-GW04", "SM-011 V1.0", "ZB-GW03 TUYA", "xzg zb-gw03"};
    static const char *const m24[] = {"EFR32MG24", "EFR32MG24B220F1536", "ZBDongle-M", "Dongle-M SONOFF", "Dongle-PMG24",
                                      "ZBDongle-PMG24", "SLZB-07MG24"};
    for (size_t i = 0; i < sizeof(m21) / sizeof(*m21); i++) CHECK(zb_radio_efr32_series(m21[i]) && !strcmp(zb_radio_efr32_series(m21[i]), "EFR32MG21"));
    for (size_t i = 0; i < sizeof(m24) / sizeof(*m24); i++) CHECK(zb_radio_efr32_series(m24[i]) && !strcmp(zb_radio_efr32_series(m24[i]), "EFR32MG24"));
    CHECK(!zb_radio_efr32_series("") && !zb_radio_efr32_series(NULL) && !zb_radio_efr32_series("EFR32"));
    CHECK(!zb_radio_efr32_series("Dongle-P CC2652") && !zb_radio_efr32_series("MyDongle-E") && !zb_radio_efr32_series("Dongle-Ex"));
    CHECK(!zb_radio_efr32_series("EFR32MG210") && !zb_radio_efr32_series("EFR32MG12"));
    // flash base
    CHECK(zb_radio_efr32_flash_base("EFR32MG21") == 0 && zb_radio_efr32_flash_base("EFR32MG24") == 0x08000000u);
    CHECK(zb_radio_efr32_flash_base("EFR32") == UINT32_MAX && zb_radio_efr32_flash_base(NULL) == UINT32_MAX);

    // Spinel: request frame, canned NCP_VERSION (escaped bytes + unsolicited reset first), bad FCS
    zb_radio_fw_t f;
    radio(R_SPINEL, 460800);
    R.unsolicited = true;
    CHECK(zb_radio_spinel_probe(&io, &f, 300));
    CHECK(f.type == ZB_FW_TYPE_THREAD && !strcmp(f.ver, "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Mar 12 2024"));
    { uint8_t r[3] = {0x81, 0x02, 0x02}; uint16_t c = x25(r, 3);
      CHECK(R.tx_n >= 7 && R.tx[0] == 0x7E && R.tx[1] == 0x81 && R.tx[2] == 0x02 && R.tx[3] == 0x02 && R.tx[R.tx_n - 1] == 0x7E);
      CHECK(R.tx_n == 7 ? (R.tx[4] == (uint8_t)c && R.tx[5] == (uint8_t)(c >> 8)) : 1); }
    radio(R_SPINEL, 460800);
    R.bad_fcs = true;
    CHECK(!zb_radio_spinel_probe(&io, &f, 300) && f.ver[0] == 0);
    radio(R_CPC, 460800);
    CHECK(!zb_radio_spinel_probe(&io, &f, 300));

    // CPC: request frame layout, canned PROP_VALUE_IS SECONDARY_CPC_VERSION 4.3.1, bad FCS
    radio(R_CPC, 115200);
    R.unsolicited = true;
    CHECK(zb_radio_cpc_probe(&io, &f, 300));
    CHECK(f.type == ZB_FW_TYPE_MULTIPAN && !strcmp(f.ver, "CPC 4.3.1"));
    CHECK(R.tx_n == 17 && R.tx[0] == 0x14 && R.tx[1] == 0 && R.tx[2] == 10 && R.tx[4] == 0xC4 && R.tx[7] == 0x02 && R.tx[11] == 0x03);
    CHECK(xm(R.tx, 5) == (uint16_t)(R.tx[5] | R.tx[6] << 8) && xm(R.tx + 7, 8) == (uint16_t)(R.tx[15] | R.tx[16] << 8));
    radio(R_CPC, 115200);
    R.bad_fcs = true;
    CHECK(!zb_radio_cpc_probe(&io, &f, 300));
    radio(R_SPINEL, 115200);
    CHECK(!zb_radio_cpc_probe(&io, &f, 300));

    // router CLI: "version" -> stack ver.; Spinel / CPC frames get no answer from it
    radio(R_CLI, 115200);
    CHECK(zb_radio_cli_probe(&io, &f, 300) && f.type == ZB_FW_TYPE_ROUTER && !strcmp(f.ver, "7.5.0"));
    radio(R_SPINEL, 115200);
    CHECK(!zb_radio_cli_probe(&io, &f, 300) && f.type == 0);
    radio(R_CLI, 0);
    R.want_baud = 115200;
    CHECK(zb_radio_fw_probe(&io, NULL, &f) && f.baud == 115200 && f.type == ZB_FW_TYPE_ROUTER);

    // fw_probe: default order 460800 then 115200; stops at the first answer
    radio(R_CPC, 0);
    R.want_baud = 115200;
    CHECK(zb_radio_fw_probe(&io, NULL, &f) && f.baud == 115200 && f.type == ZB_FW_TYPE_MULTIPAN);
    CHECK(!strcmp(R.bauds, "460800 115200 "));
    radio(R_SPINEL, 0);
    R.want_baud = 460800;
    CHECK(zb_radio_fw_probe(&io, NULL, &f) && f.baud == 460800 && !strcmp(R.bauds, "460800 "));
    radio(R_NONE, 0);
    static const int bl[] = {230400, 115200, 0};
    CHECK(!zb_radio_fw_probe(&io, bl, &f) && f.baud == 0 && !strcmp(R.bauds, "230400 115200 "));
    zb_radio_io_t nb = io;
    nb.set_baud = NULL;
    radio(R_SPINEL, 115200);
    CHECK(zb_radio_fw_probe(&nb, NULL, &f) && f.baud == 0 && f.type == ZB_FW_TYPE_THREAD);

    printf(fails ? "test_radio_fw: %d FAILED\n" : "test_radio_fw: OK\n", fails);
    return fails != 0;
}

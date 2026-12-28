// Spinel / CPC firmware probes + EFR32 series from strings (read-only, no flash / NVM writes).
// Frames as in XZG-MT flasher.js and SiliconLabs cpc-daemon (system endpoint, unnumbered PROP_VALUE_GET).
#include "zb_radio_fw.h"
#include "zb_radio_int.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

// ---- EFR32 series from text ----

// Case-insensitive search of `pat` in `t`; 'x' in pat matches any letter (EFR32xG21). The match must not
// continue an alphanumeric word before it, and must not be followed by a digit (efr) / alnum (names).
static bool has_token(const char *t, const char *pat, bool efr)
{
    size_t pl = strlen(pat);
    for (const char *p = t; *p; p++) {
        if (p > t && isalnum((unsigned char)p[-1]))
            continue;
        size_t i = 0;
        for (; i < pl && p[i]; i++) {
            char c = (char)toupper((unsigned char)p[i]);
            if (pat[i] == 'x' ? !isalpha((unsigned char)c) : c != pat[i])
                break;
        }
        if (i < pl)
            continue;
        unsigned char nx = (unsigned char)p[pl];
        if (efr ? !isdigit(nx) : !isalnum(nx))
            return true;
    }
    return false;
}

const char *zb_radio_efr32_series(const char *text)
{
    static const char *const mg21[] = {"ZBDONGLE-E", "DONGLE-E", "DONGLE-LMG21", "ZB-GW04", "SM-011", "ZB-GW03"};
    static const char *const mg24[] = {"ZBDONGLE-M", "DONGLE-M", "DONGLE-PMG24", "ZBDONGLE-PMG24", "SLZB-07MG24"};
    if (!text || !*text)
        return NULL;
    if (has_token(text, "EFR32xG21", true))
        return "EFR32MG21";
    if (has_token(text, "EFR32xG24", true))
        return "EFR32MG24";
    for (size_t i = 0; i < sizeof(mg21) / sizeof(mg21[0]); i++)
        if (has_token(text, mg21[i], false))
            return "EFR32MG21";
    for (size_t i = 0; i < sizeof(mg24) / sizeof(mg24[0]); i++)
        if (has_token(text, mg24[i], false))
            return "EFR32MG24";
    return NULL;
}

uint32_t zb_radio_efr32_flash_base(const char *series)
{
    if (series && !strcmp(series, "EFR32MG21"))
        return 0;
    if (series && !strcmp(series, "EFR32MG24"))
        return 0x08000000u;
    return UINT32_MAX;
}

// ---- Spinel over HDLC-lite ----
#define HD_FLAG 0x7E
#define HD_ESC 0x7D
#define SP_HDR 0x81 // flag bit + TID 1
#define SP_GET 0x02
#define SP_IS 0x06
#define SP_NCP_VERSION 0x02
#define SP_MAX 128

static uint16_t fcs16(const uint8_t *d, size_t n) // CRC-16/X.25
{
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
    }
    return (uint16_t)~c;
}

static bool hd_esc(uint8_t b) { return b == 0x7E || b == 0x7D || b == 0x11 || b == 0x13 || b == 0xF8; }

static void spinel_send(const zb_radio_io_t *io, const uint8_t *p, size_t n)
{
    uint8_t raw[8], out[2 + 2 * sizeof(raw)];
    size_t o = 0;
    memcpy(raw, p, n); // n <= 6
    uint16_t c = fcs16(raw, n);
    raw[n++] = (uint8_t)c;
    raw[n++] = (uint8_t)(c >> 8);
    out[o++] = HD_FLAG;
    for (size_t i = 0; i < n; i++) {
        if (hd_esc(raw[i])) {
            out[o++] = HD_ESC;
            out[o++] = raw[i] ^ 0x20;
        } else {
            out[o++] = raw[i];
        }
    }
    out[o++] = HD_FLAG;
    io->write(io->ctx, out, o);
}

// One unstuffed frame with a good FCS (FCS stripped) or -1 at the deadline.
static int spinel_read(const zb_radio_io_t *io, uint8_t *f, size_t max, int64_t dl)
{
    size_t n = 0;
    bool esc = false, drop = false;
    for (int b; (b = zr_rd(io, dl)) >= 0;) {
        if (b == HD_FLAG) {
            if (!drop && !esc && n >= 4 && fcs16(f, n - 2) == (uint16_t)(f[n - 2] | f[n - 1] << 8))
                return (int)n - 2;
            n = 0, esc = drop = false;
        } else if (b == HD_ESC) {
            esc = true;
        } else {
            if (n < max)
                f[n++] = (uint8_t)(esc ? b ^ 0x20 : b);
            else
                drop = true;
            esc = false;
        }
    }
    return -1;
}

static void copy_print(char *dst, size_t dsz, const uint8_t *s, int n)
{
    size_t k = 0;
    for (int i = 0; i < n && s[i] && k + 1 < dsz; i++)
        dst[k++] = (s[i] >= 0x20 && s[i] < 0x7F) ? (char)s[i] : '?';
    dst[k] = 0;
}

bool zb_radio_spinel_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms)
{
    memset(out, 0, sizeof(*out));
    static const uint8_t req[3] = {SP_HDR, SP_GET, SP_NCP_VERSION};
    uint8_t f[SP_MAX];
    zr_drain(io);
    spinel_send(io, req, sizeof(req));
    int64_t dl = zr_now_ms() + timeout_ms;
    for (int n; (n = spinel_read(io, f, sizeof(f), dl)) >= 0;) {
        // unsolicited frames (TID 0, e.g. the RESET LAST_STATUS) and other props are dropped
        if (n < 3 || f[0] != SP_HDR || f[1] != SP_IS || f[2] != SP_NCP_VERSION)
            continue;
        copy_print(out->ver, sizeof(out->ver), f + 3, n - 3);
        out->type = ZB_FW_TYPE_THREAD;
        zr_log(io, "spinel: %s", out->ver);
        return true;
    }
    return false;
}

// ---- Silabs CPC (system endpoint 0, unnumbered frame) ----
#define CPC_FLAG 0x14
#define CPC_CTRL_U 0xC4 // unnumbered, POLL/FINAL
#define CPC_CMD_GET 0x02
#define CPC_CMD_IS 0x06
#define CPC_PROP_VERSION 0x03 // PROP_SECONDARY_CPC_VERSION: major, minor, patch as u32 LE

static uint16_t crc_ccitt0(const uint8_t *d, size_t n) // CRC-16/XMODEM, as the CPC daemon (HCS, FCS)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(d[i] << 8);
        for (int k = 0; k < 8; k++)
            c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool zb_radio_cpc_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms)
{
    memset(out, 0, sizeof(*out));
    // payload: cmd, seq, len LE16 = 4, prop id LE32
    uint8_t fr[7 + 8 + 2] = {CPC_FLAG, 0, 10, 0, CPC_CTRL_U, 0, 0, CPC_CMD_GET, 0x01, 4, 0, CPC_PROP_VERSION, 0, 0, 0};
    uint16_t c = crc_ccitt0(fr, 5);
    fr[5] = (uint8_t)c, fr[6] = (uint8_t)(c >> 8);
    c = crc_ccitt0(fr + 7, 8);
    fr[15] = (uint8_t)c, fr[16] = (uint8_t)(c >> 8);
    zr_drain(io);
    io->write(io->ctx, fr, sizeof(fr));

    uint8_t b[64];
    size_t n = 0;
    int64_t dl = zr_now_ms() + timeout_ms;
    for (int x; (x = zr_rd(io, dl)) >= 0;) {
        if (n == 0 && x != CPC_FLAG)
            continue;
        b[n++] = (uint8_t)x;
        if (n == 7) { // header complete: check HCS, else resync after the flag
            uint16_t len = (uint16_t)(b[2] | b[3] << 8);
            if (crc_ccitt0(b, 5) != (uint16_t)(b[5] | b[6] << 8) || len > sizeof(b) - 7) {
                memmove(b, b + 1, --n);
                while (n && b[0] != CPC_FLAG)
                    memmove(b, b + 1, --n);
                continue;
            }
        }
        if (n < 7)
            continue;
        size_t len = (size_t)(b[2] | b[3] << 8);
        if (n < 7 + len)
            continue;
        // whole frame: endpoint 0, payload + FCS
        const uint8_t *p = b + 7;
        bool ok = (b[1] & 0x0F) == 0 && len >= 2 && crc_ccitt0(p, len - 2) == (uint16_t)(p[len - 2] | p[len - 1] << 8);
        size_t pl = len >= 2 ? len - 2 : 0;
        n = 0;
        if (!ok || pl < 8 || p[0] != CPC_CMD_IS || le32(p + 4) != CPC_PROP_VERSION)
            continue;
        out->type = ZB_FW_TYPE_MULTIPAN;
        if (pl >= 20)
            snprintf(out->ver, sizeof(out->ver), "CPC %lu.%lu.%lu", (unsigned long)le32(p + 8), (unsigned long)le32(p + 12),
                     (unsigned long)le32(p + 16));
        else
            snprintf(out->ver, sizeof(out->ver), "CPC");
        zr_log(io, "cpc: %s", out->ver);
        return true;
    }
    return false;
}


// ---- Silabs Zigbee router (Z3 CLI on the UART, e.g. Sonoff zigbeerouter) ----
// "version\r\n" -> "stack ver. [7.5.0 GA build 0]". Read-only CLI command.
bool zb_radio_cli_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms)
{
    static const char cmd[] = "\r\nversion\r\n", key[] = "stack ver. [";
    memset(out, 0, sizeof(*out));
    zr_drain(io);
    io->write(io->ctx, (const uint8_t *)cmd, sizeof(cmd) - 1);
    size_t k = 0, n = 0;
    for (int64_t dl = zr_now_ms() + timeout_ms;;) {
        int c = zr_rd(io, dl);
        if (c < 0)
            return false;
        if (k < sizeof(key) - 1) {
            k = c == key[k] ? k + 1 : c == key[0];
            continue;
        }
        if (c == ']' || c == ' ' || c < 0x20 || c > 0x7E || n >= sizeof(out->ver) - 1)
            break;
        out->ver[n++] = (char)c;
    }
    out->ver[n] = 0;
    if (!n)
        return false;
    out->type = ZB_FW_TYPE_ROUTER;
    zr_log(io, "cli: router stack %s", out->ver);
    return true;
}

bool zb_radio_fw_probe(const zb_radio_io_t *io, const int *bauds, zb_radio_fw_t *out)
{
    static const int def[] = {460800, 115200, 0};
    static const int cur[] = {-1, 0};
    memset(out, 0, sizeof(*out));
    if (!bauds)
        bauds = def;
    if (!io->set_baud)
        bauds = cur; // probe at the current baud only
    for (; *bauds; bauds++) {
        if (*bauds > 0)
            io->set_baud(io->ctx, *bauds);
        if (zb_radio_spinel_probe(io, out, 600) || zb_radio_cpc_probe(io, out, 600) || zb_radio_cli_probe(io, out, 800)) {
            out->baud = *bauds > 0 ? *bauds : 0;
            return true;
        }
    }
    memset(out, 0, sizeof(*out));
    return false;
}

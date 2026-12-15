// Radio autodetect on a raw UART (protocol, baud, BSL polarity, bootloader-only chips).
// Ported from XZG_esp-idf main/zb_autodetect.c; UART / pins through zb_radio_io_t (set_baud, line).
#include "zb_radio_int.h"
#include <stdio.h>
#include <string.h>

typedef enum { PR_NONE, PR_ZNP, PR_EZSP, PR_ZBOSS, PR_BL } pr_t;

static bool znp_alive(const zb_radio_io_t *io)
{
    uint8_t pl[4];
    for (int i = 0; i < 2; i++) {
        zr_drain(io);
        if (zb_radio_znp_request(io, 0x21, 0x01, NULL, 0, pl, sizeof(pl), 400) >= 0)
            return true;
    }
    return false;
}

// ASH RST: RSTACK (C1 02) / ERROR (C2 02) = NCP; the Gecko menu = a Silabs chip without a running application. The NCP
// answers only after its own restart (~1.2 s on EFR32MG24 + EmberZNet 9.1): long window, ends at the first answer.
static pr_t ash_probe(const zb_radio_io_t *io, char *blver, size_t vs)
{
    static const uint8_t rst[] = {0x1A, 0xC0, 0x38, 0xBC, 0x7E}; // CANCEL, RST, CRC, FLAG
    uint8_t b[160];
    int n = 0;
    zr_drain(io);
    io->write(io->ctx, rst, sizeof(rst));
    for (int64_t dl = zr_now_ms() + 1900; n < (int)sizeof(b) && zr_now_ms() < dl;) {
        int r = io->read(io->ctx, b + n, sizeof(b) - n, 30);
        if (r > 0)
            n += r;
        for (int i = 0; i + 1 < n; i++)
            if ((b[i] == 0xC1 || b[i] == 0xC2) && b[i + 1] == 0x02)
                return PR_EZSP;
        if (memchr(b, '>', n) && zr_gecko_banner(b, n, blver, vs))
            return PR_BL; // banner + "BL >" prompt
    }
    return zr_gecko_banner(b, n, blver, vs) ? PR_BL : PR_NONE;
}

static void add_baud(int *l, int *n, int b)
{
    for (int i = 0; i < *n; i++)
        if (l[i] == b)
            return;
    l[(*n)++] = b;
}

// One pass over every (protocol, baud) pair; out->baud / bl_ver filled.
static pr_t scan(const zb_radio_io_t *io, const zb_radio_detect_cfg_t *c, zb_radio_detect_t *out)
{
    static const int usual[] = {115200, 460800, 921600, 230400, 57600};
    int bauds[8], nb = 0;
    if (c->pref_baud > 0)
        add_baud(bauds, &nb, c->pref_baud);
    for (unsigned i = 0; i < sizeof(usual) / sizeof(usual[0]); i++)
        add_baud(bauds, &nb, usual[i]);
    bool any = c->want == ZB_RADIO_ANY;
    for (int i = 0; i < nb; i++) {
        int baud = bauds[i];
        bool znp = (any || c->want == ZB_RADIO_ZSTACK) && baud == 115200;
        bool ezsp = any || c->want == ZB_RADIO_EZSP, zbs = any || c->want == ZB_RADIO_ZBOSS;
        if (!znp && !ezsp && !zbs)
            continue;
        if (!io->set_baud(io->ctx, baud))
            return PR_NONE;
        zb_radio_zboss_info_t zi;
        pr_t r = znp && znp_alive(io) ? PR_ZNP : ezsp ? ash_probe(io, out->bl_ver, sizeof(out->bl_ver)) : PR_NONE;
        if (r == PR_NONE && zbs && (zr_drain(io), zb_radio_zboss_probe(io, &zi, 400)))
            r = PR_ZBOSS;
        if (r != PR_NONE) {
            out->baud = baud;
            zr_log(io, "detect: %s at %d", r == PR_ZNP ? "ZNP" : r == PR_EZSP ? "EZSP" : r == PR_ZBOSS ? "ZBOSS" : "Gecko bootloader", baud);
            return r;
        }
    }
    return PR_NONE;
}

static void reset_pulse(const zb_radio_io_t *io, bool bsl_asserted)
{
    bool bsl = zr_line(io, ZB_RADIO_LINE_BSL, bsl_asserted);
    if (zr_line(io, ZB_RADIO_LINE_RST, ZB_RADIO_ASSERT)) {
        zr_delay(io, 100);
        zr_line(io, ZB_RADIO_LINE_RST, ZB_RADIO_IDLE);
    }
    zr_delay(io, bsl && bsl_asserted ? 1300 : 1500); // BSL stays held while the radio boots (~1.2 s)
}

void zb_radio_detect(const zb_radio_io_t *io, const zb_radio_detect_cfg_t *c, zb_radio_detect_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!io->set_baud)
        return;
    // BSL idle BEFORE reset is released: a TI chip leaving reset with BSL asserted stays in its ROM loader
    bool has_bsl = zr_line(io, ZB_RADIO_LINE_BSL, ZB_RADIO_IDLE);
    bool has_rst = zr_line(io, ZB_RADIO_LINE_RST, ZB_RADIO_IDLE);
    bool lines = has_bsl && has_rst && c->may_reset;
    zr_delay(io, 1200); // radio application boot
    pr_t r = scan(io, c, out);
    if (r == PR_NONE && has_rst && c->may_reset) {
        zr_log(io, "detect: no answer, reset pulse");
        reset_pulse(io, false);
        r = scan(io, c, out);
    }
    if (r == PR_BL) {
        out->boot_seen = true;
        // Menu with BSL "idle": no application image, or this board's BSL is inverted. Reset with BSL asserted:
        // an answering application proves the polarity.
        zb_radio_detect_t t = *out;
        if (lines) {
            reset_pulse(io, true);
            pr_t r2 = scan(io, c, &t);
            if (r2 == PR_EZSP || r2 == PR_ZNP || r2 == PR_ZBOSS) {
                r = r2;
                out->baud = t.baud;
                out->bsl_inverted = true;
                zr_log(io, "detect: bsl polarity inverted on this board");
            } else if (r2 == PR_BL) {
                snprintf(out->bl_ver, sizeof(out->bl_ver), "%s", t.bl_ver);
            }
        }
    }
    if (r == PR_BL) {
        out->proto = ZB_RADIO_EZSP;
        out->boot_only = true;
        out->baud = 115200;
    } else if (r != PR_NONE) {
        out->proto = r == PR_ZNP ? ZB_RADIO_ZSTACK : r == PR_EZSP ? ZB_RADIO_EZSP : ZB_RADIO_ZBOSS;
    } else if (c->want != ZB_RADIO_ZSTACK && c->want != ZB_RADIO_ZBOSS && lines) {
        // application silent at every baud: ask the Gecko bootloader (BSL asserted during reset)
        reset_pulse(io, true);
        if (io->set_baud(io->ctx, 115200)) {
            uint8_t b[160];
            int n = zr_collect(io, b, sizeof(b), 600);
            if (!zr_gecko_banner(b, n, out->bl_ver, sizeof(out->bl_ver)) &&
                zb_radio_gecko_menu(io, out->bl_ver, sizeof(out->bl_ver)))
                n = -1;
            if (n < 0 || zr_gecko_banner(b, n, out->bl_ver, sizeof(out->bl_ver))) {
                out->boot_seen = out->boot_only = true;
                out->proto = ZB_RADIO_EZSP;
                out->baud = 115200;
            }
        }
        if (!out->boot_only)
            reset_pulse(io, false); // back to the application
    }
    zr_line(io, ZB_RADIO_LINE_RST, ZB_RADIO_RELEASE);
    zr_line(io, ZB_RADIO_LINE_BSL, ZB_RADIO_RELEASE);
    zr_log(io, "detect: %s baud %d%s%s%s", zb_radio_proto_name(out->proto), out->baud, out->boot_only ? " bootloader-only v" : "",
           out->boot_only ? out->bl_ver : "", out->bsl_inverted ? " (bsl inverted)" : "");
}

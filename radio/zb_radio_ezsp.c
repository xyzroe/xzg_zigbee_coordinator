// Silabs EmberZNet NCP probe over ASH (synchronous, own minimal ASH state) + Gecko bootloader menu.
// Ported from XZG_esp-idf main/zbprobe_ezsp.c; framing from zb_ash_codec.h (shared with the full EZSP adapter).
#include "zb_radio_int.h"
#include "zb_radio_fw.h"
#include "zb_ash_codec.h"
#include <stdio.h>
#include <string.h>

#define ASH_MAX 140
#define ID_VERSION 0x0000
#define ID_GET_MFG_TOKEN 0x000B
#define ID_GET_EUI64 0x0026
#define ID_GET_BL_VERSION 0x0091
#define ID_GET_VALUE 0x00AA
#define ID_LAUNCH_BL 0x008F
#define BL_MODE_NORMAL 0x01
#define VALUE_VERSION_INFO 0x11
#define MFG_STRING 0x01
#define MFG_BOARD_NAME 0x02

typedef struct {
    const zb_radio_io_t *io;
    uint8_t tx_seq, rx_seq, ezsp_seq; // our frmNum, expected NCP frmNum (= our ackNum), EZSP sequence
} ctx_t;

static void ash_send(ctx_t *c, const uint8_t *body, size_t n)
{
    uint8_t out[ASH_MAX * 2 + 4];
    int len = ash_build(body, n, out, sizeof(out));
    if (len > 0)
        c->io->write(c->io->ctx, out, (size_t)len);
}

static void ash_acknak(ctx_t *c, uint8_t base)
{
    uint8_t f = (uint8_t)(base | (c->rx_seq & 7)); // ACK 0x80 / NAK 0xA0 + ackNum
    ash_send(c, &f, 1);
}

// One ASH frame (unstuffed, CRC checked and stripped) or -1 at the deadline.
static int ash_read(ctx_t *c, uint8_t *buf, size_t max, int64_t dl)
{
    size_t n = 0;
    bool discard = false;
    for (int b; (b = zr_rd(c->io, dl)) >= 0;) {
        if (b == ASH_XON || b == ASH_XOFF)
            continue;
        if (b == ASH_CANCEL || b == ASH_FLAG) {
            if (b == ASH_FLAG && !discard && n > 0) {
                int r = ash_unstuff_check(buf, n);
                if (r > 0)
                    return r;
                ash_acknak(c, 0xA0);
            }
            n = 0;
            discard = false;
        } else if (b == ASH_SUBSTITUTE) {
            discard = true;
        } else if (!discard) {
            if (n < max)
                buf[n++] = (uint8_t)b;
            else
                n = 0, discard = true;
        }
    }
    return -1;
}

static bool ash_reset(ctx_t *c, int wait_ms)
{
    uint8_t pre[33], f[ASH_MAX], rst = 0xC0;
    memset(pre, ASH_CANCEL, sizeof(pre));
    pre[32] = ASH_FLAG;
    c->io->write(c->io->ctx, pre, sizeof(pre));
    ash_send(c, &rst, 1);
    int64_t dl = zr_now_ms() + wait_ms;
    for (int n; (n = ash_read(c, f, sizeof(f), dl)) >= 0;) {
        if (f[0] == 0xC1 && n >= 3) { // RSTACK [C1, version, reset code]
            c->tx_seq = c->rx_seq = 0;
            zr_log(c->io, "ezsp: RSTACK, ASH v%u, reset code 0x%02x", f[1], f[2]);
            return true;
        }
        if (f[0] == 0xC2)
            return false; // ERROR frame
    }
    return false;
}

// One EZSP command; returns the response body length (after the frame id) or -1.
static int ezsp_cmd(ctx_t *c, uint16_t id, const uint8_t *pl, size_t pn, bool legacy, uint8_t *resp, size_t max, int tmo)
{
    uint8_t body[ASH_MAX], f[ASH_MAX];
    size_t hdr = legacy ? 3 : 5;
    if (1 + hdr + pn > sizeof(body))
        return -1;
    uint8_t seq = c->ezsp_seq++;
    body[0] = (uint8_t)((c->tx_seq << 4) | (c->rx_seq & 7)); // DATA: frmNum, reTx 0, ackNum
    c->tx_seq = (c->tx_seq + 1) & 7;
    body[1] = seq;
    body[2] = 0x00; // frame control low: request
    if (legacy) {
        body[3] = (uint8_t)id;
    } else {
        body[3] = 0x01; // frame control high: extended format
        body[4] = (uint8_t)id;
        body[5] = (uint8_t)(id >> 8);
    }
    if (pn)
        memcpy(body + 1 + hdr, pl, pn);
    ash_randomize(body + 1, hdr + pn);
    ash_send(c, body, 1 + hdr + pn);
    int64_t dl = zr_now_ms() + tmo;
    for (int n; (n = ash_read(c, f, sizeof(f), dl)) >= 0;) {
        uint8_t ctl = f[0];
        if (ctl & 0x80) {
            if (ctl == 0xC2 || ctl == 0xC1) {
                zr_log(c->io, "ezsp: NCP %s", ctl == 0xC2 ? "ERROR" : "reset");
                return -1;
            }
            continue; // ACK / NAK
        }
        uint8_t frm = (ctl >> 4) & 7;
        if (frm != c->rx_seq && !((ctl >> 3) & 1)) {
            ash_acknak(c, 0xA0);
            continue;
        }
        if (frm == c->rx_seq)
            c->rx_seq = (c->rx_seq + 1) & 7;
        ash_acknak(c, 0x80);
        ash_randomize(f + 1, (size_t)(n - 1));
        uint8_t rseq, fc;
        uint16_t rid;
        int off;
        if (!ezsp_split(f + 1, n - 1, &rseq, &fc, &rid, &off) || (fc & 0x10) || !(fc & 0x80) || rseq != seq || rid != id)
            continue; // callback or another response
        int bl = n - 1 - off;
        if (bl > (int)max)
            bl = (int)max;
        memcpy(resp, f + 1 + off, bl);
        return bl;
    }
    return -1;
}

static void mfg_token(ctx_t *c, uint8_t id, bool legacy, char *dst, size_t dsz) // printable part only
{
    uint8_t r[48];
    int n = ezsp_cmd(c, ID_GET_MFG_TOKEN, &id, 1, legacy, r, sizeof(r), 1500), k = 0;
    int len = n > 1 ? (r[0] < n - 1 ? r[0] : n - 1) : 0;
    for (; k < len && k < (int)dsz - 1 && r[1 + k] >= 0x20 && r[1 + k] <= 0x7e; k++)
        dst[k] = (char)r[1 + k];
    dst[k] = 0;
}

// version: legacy frame first (understood by every NCP), extended as a fallback.
static bool ezsp_version(ctx_t *c, uint8_t want, zb_radio_ezsp_info_t *o)
{
    uint8_t r[8];
    int n = ezsp_cmd(c, ID_VERSION, &want, 1, true, r, sizeof(r), 2000);
    if (n < 4)
        n = ezsp_cmd(c, ID_VERSION, &want, 1, false, r, sizeof(r), 2000);
    if (n < 4)
        return false;
    o->proto = r[0];
    o->stack_type = r[1];
    o->stack_ver = (uint16_t)(r[2] | r[3] << 8);
    return true;
}

bool zb_radio_ezsp_ping(const zb_radio_io_t *io, int wait_ms)
{
    ctx_t c = {.io = io};
    return ash_reset(&c, wait_ms);
}

bool zb_radio_ezsp_probe(const zb_radio_io_t *io, zb_radio_ezsp_info_t *o)
{
    memset(o, 0, sizeof(*o));
    o->build = -1;
    o->bl_ver = 0xFFFF;
    ctx_t c = {.io = io};
    if (!ash_reset(&c, 4000)) {
        zr_log(io, "ezsp: no RSTACK (not an EZSP NCP?)");
        return false;
    }
    if (!ezsp_version(&c, 4, o))
        return false;
    if (o->proto != 4) {
        uint8_t want = o->proto;
        if (!ezsp_version(&c, want, o) || o->proto != want)
            return false;
    }
    bool legacy = o->proto < 8;
    uint8_t r[48], vid = VALUE_VERSION_INFO;
    int n = ezsp_cmd(&c, ID_GET_VALUE, &vid, 1, legacy, r, sizeof(r), 1500);
    if (n > 0)
        o->build = ezsp_version_info_build(r, n, o->proto);
    if (ezsp_cmd(&c, ID_GET_EUI64, NULL, 0, legacy, r, sizeof(r), 1500) >= 8)
        memcpy(o->eui64, r, 8);
    mfg_token(&c, MFG_BOARD_NAME, legacy, o->board, sizeof(o->board));
    mfg_token(&c, MFG_STRING, legacy, o->mfg, sizeof(o->mfg));
    // bootloader version + platform / micro / phy: the chip family without touching the bootloader
    if (ezsp_cmd(&c, ID_GET_BL_VERSION, NULL, 0, legacy, r, sizeof(r), 1500) >= 5) {
        o->have_bl = true;
        o->bl_ver = (uint16_t)(r[0] | r[1] << 8);
        o->plat = r[2];
        o->micro = r[3];
        o->phy = r[4];
        zr_log(io, "ezsp: bl 0x%04x plat %u micro %u phy %u", o->bl_ver, o->plat, o->micro, o->phy);
    }
    // EFR32 series only from the tokens: the micro byte is EmberZNet's EmberMicro enum, not MG21/MG24
    char tok[sizeof(o->board) + sizeof(o->mfg) + 1];
    snprintf(tok, sizeof(tok), "%s %s", o->board, o->mfg);
    const char *ser = zb_radio_efr32_series(tok);
    if (ser)
        snprintf(o->chip, sizeof(o->chip), "%s", ser);
    else if (o->have_bl && o->plat == 4)
        snprintf(o->chip, sizeof(o->chip), "EFR32");
    zr_log(io, "ezsp: v%u, stack type %u, stack 0x%04x build %d", o->proto, o->stack_type, o->stack_ver, o->build);
    return true;
}

bool zb_radio_gecko_menu(const zb_radio_io_t *io, char *ver, size_t vsize)
{
    static const uint8_t cr = '\r';
    uint8_t b[160];
    io->write(io->ctx, &cr, 1);
    int n = zr_collect(io, b, sizeof(b), 700);
    return zr_gecko_banner(b, n, ver, vsize);
}

// launchStandaloneBootloader(mode NORMAL): ASH reset + version handshake first; status 0 = the NCP reboots
// into the Gecko bootloader (the caller switches to 115200).
bool zb_radio_ezsp_launch_bootloader(const zb_radio_io_t *io)
{
    zb_radio_ezsp_info_t o;
    memset(&o, 0, sizeof(o));
    ctx_t c = {.io = io};
    if (!ash_reset(&c, 4000) || !ezsp_version(&c, 4, &o))
        return false;
    if (o.proto != 4) {
        uint8_t want = o.proto;
        if (!ezsp_version(&c, want, &o) || o.proto != want)
            return false;
    }
    uint8_t mode = BL_MODE_NORMAL, r[4];
    int n = ezsp_cmd(&c, ID_LAUNCH_BL, &mode, 1, o.proto < 8, r, sizeof(r), 2000);
    zr_log(io, "ezsp: launch bootloader -> %s 0x%02x", n >= 1 ? "status" : "no answer", n >= 1 ? r[0] : 0);
    return n >= 1 && r[0] == 0;
}

// Silabs Gecko bootloader: streaming GBL check + XMODEM-CRC upload (UG266 GBL format, Gecko BL serial menu).
// Single pass: the first <= 2 KB are buffered until the first program tag is seen (series check before any
// XMODEM byte), then the file streams through 128 B blocks. The bootloader validates the GBL itself as well.
#include "zb_flash_int.h"
#include "zb_radio_fw.h"
#include <string.h>

#define GBL_HEADER 0x03A617EBu
#define GBL_APP 0xF40A0AF4u
#define GBL_BOOTLOADER 0xF50909F5u
#define GBL_PROG 0xFE0101FEu
#define GBL_ERASEPROG 0xFD0303FDu
#define GBL_PROG_LZ4 0xFD0505FDu
#define GBL_PROG_LZMA 0xFD0707FDu
#define GBL_SIGNATURE 0xF70A0AF7u
#define GBL_CERT 0xF30B0BF3u
#define GBL_END 0xFC0404FCu
#define GBL_MAX_TAG 0x200000u
#define PRE_MAX 2048

#define SOH 0x01
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

typedef struct {
    // parser
    uint8_t th[8], pb[8];
    uint8_t hpos, pcol;
    uint32_t id, len, rem, crc, ntags;
    bool in_tag, ended, prog_seen;
    // upload
    bool started, decided;
    uint8_t seq, bpos;
    uint16_t pre_n;
    uint8_t blk[128];
    uint8_t pre[PRE_MAX];
} st_t;

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static uint16_t crc16x(const uint8_t *d, size_t n)
{
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)(*d++ << 8);
        for (int k = 0; k < 8; k++)
            c = (c & 0x8000) ? (uint16_t)(c << 1 ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static void warn(zb_flash_t *j, const char *w)
{
    if (!j->chk->warn[0])
        strncpy(j->chk->warn, w, sizeof(j->chk->warn) - 1);
}

// File rules (§4). Called as soon as anything relevant is known and again at the end.
static int check(zb_flash_t *j)
{
    st_t *s = j->st;
    zb_fw_check_t *c = j->chk;
    if (c->sl_encrypted)
        return zb_flash_fail(j, "encrypted GBL is not supported");
    if (c->sl_has_bootloader && !j->cfg.force)
        return zb_flash_fail(j, "GBL contains a bootloader upgrade (force to allow)");
    if (s->prog_seen) {
        uint32_t fb = c->lo >= 0x08000000u ? 0x08000000u : 0, cb = zb_radio_efr32_flash_base(j->cfg.chip);
        if (cb == UINT32_MAX)
            warn(j, "EFR32 series unknown: check the file matches the chip");
        else if (cb != fb) // never forced: the bootloader accepts it and writes nothing usable (seen on MG24)
            return zb_flash_fail(j, "file is for flash base 0x%08lx, chip uses 0x%08lx", (unsigned long)fb, (unsigned long)cb);
    }
    if (c->sl_signed)
        warn(j, "signed GBL: needs a bootloader with signature support");
    return 0;
}

static int tag_done(zb_flash_t *j)
{
    st_t *s = j->st;
    zb_fw_check_t *c = j->chk;
    switch (s->id) {
    case GBL_HEADER:
        if (s->len >= 8) {
            uint32_t t = le32(s->pb + 4);
            c->sl_encrypted |= (t & 0x1) != 0;
            c->sl_signed |= (t & 0x100) != 0;
        }
        break;
    case GBL_APP:
        if (s->len >= 4)
            c->sl_app_type = le32(s->pb);
        break;
    case GBL_BOOTLOADER: c->sl_has_bootloader = true; break;
    case GBL_SIGNATURE:
    case GBL_CERT: c->sl_signed = true; break;
    case 0xF90606F9u:
    case 0xFA0606FAu:
    case 0xFB0606FBu: c->sl_encrypted = true; break;
    case GBL_END:
        s->ended = true;
        if (le32(s->pb) != s->crc)
            return zb_flash_fail(j, "GBL CRC mismatch");
        return 0;
    }
    return check(j);
}

// One byte through the tag parser. < 0 = bad file.
static int parse(zb_flash_t *j, uint8_t b)
{
    st_t *s = j->st;
    if (s->ended)
        return 0; // trailing padding: not parsed, still uploaded
    if (!s->in_tag) {
        s->crc = zb_crc32_update(s->crc, &b, 1);
        s->th[s->hpos++] = b;
        if (s->hpos < 8)
            return 0;
        s->hpos = 0;
        s->id = le32(s->th);
        s->len = s->rem = le32(s->th + 4);
        s->pcol = 0;
        if (s->ntags++ == 0 && s->id != GBL_HEADER)
            return zb_flash_fail(j, "not a GBL file");
        if (s->len > GBL_MAX_TAG || (j->cfg.total && s->len > j->cfg.total) || (s->id == GBL_END && s->len != 4))
            return zb_flash_fail(j, "bad GBL tag length");
        s->in_tag = true;
        if (!s->len) {
            s->in_tag = false;
            return tag_done(j);
        }
        return 0;
    }
    if (s->id != GBL_END)
        s->crc = zb_crc32_update(s->crc, &b, 1);
    if (s->pcol < sizeof(s->pb))
        s->pb[s->pcol++] = b;
    bool prog = s->id == GBL_PROG || s->id == GBL_ERASEPROG || s->id == GBL_PROG_LZ4 || s->id == GBL_PROG_LZMA;
    if (prog && s->pcol == 4 && s->len - s->rem == 3 && !s->prog_seen) {
        s->prog_seen = true;
        j->chk->lo = le32(s->pb);
        strcpy(j->chk->family, j->chk->lo >= 0x08000000u ? "EFR32S2@0x08000000" : "EFR32S2@0x0");
        if (check(j) < 0)
            return -1;
    }
    if (--s->rem == 0) {
        s->in_tag = false;
        return tag_done(j);
    }
    return 0;
}

// ---------------------------------------------------------------- bootloader + XMODEM
// Waits for "upload complete" (0) / "upload aborted" (1) in the bootloader output; -1 = nothing.
static int upload_result(const zb_radio_io_t *io)
{
    static const char key[] = "upload ";
    int n = 0;
    for (int64_t dl = zr_now_ms() + 10000;;) {
        int c = zr_rd(io, dl);
        if (c < 0)
            return -1;
        if (n < (int)sizeof(key) - 1)
            n = c == key[n] ? n + 1 : (c == key[0]);
        else
            return c == 'c' ? 0 : c == 'a' ? 1 : -1;
    }
}

static bool menu(const zb_radio_io_t *io)
{
    char ver[16];
    for (int i = 0; i < 3; i++) {
        zr_drain(io);
        if (zb_radio_gecko_menu(io, ver, sizeof(ver))) {
            zr_log(io, "gecko: bootloader v%s", ver);
            return true;
        }
    }
    return false;
}

static int enter(zb_flash_t *j)
{
    const zb_radio_io_t *io = j->cfg.io;
    zb_flash_set_phase(j, ZB_FLASH_ENTER);
    bool ok = false;
    if (j->cfg.app_baud > 0)
        ok = zb_radio_ezsp_launch_bootloader(io);
    if (!ok)
        zb_radio_seq_run(io, ZB_RADIO_EZSP, ZB_RADIO_SEQ_BSL);
    if (io->set_baud)
        io->set_baud(io->ctx, 115200);
    if (!menu(io))
        return zb_flash_fail(j, "no bootloader");
    zr_drain(io);
    static const uint8_t one = '1';
    io->write(io->ctx, &one, 1);
    for (int64_t dl = zr_now_ms() + 5000;;) { // "begin upload" then 'C'
        int c = zr_rd(io, dl);
        if (c < 0)
            return zb_flash_fail(j, "bootloader did not start XMODEM");
        if (c == 'C')
            break;
    }
    ((st_t *)j->st)->seq = 1;
    ((st_t *)j->st)->started = true;
    zb_flash_set_phase(j, ZB_FLASH_WRITE);
    return 0;
}

static int xm_send(zb_flash_t *j, const uint8_t *data)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    uint8_t f[133];
    f[0] = SOH;
    f[1] = s->seq;
    f[2] = (uint8_t)~s->seq;
    memcpy(f + 3, data, 128);
    uint16_t c = crc16x(data, 128);
    f[131] = (uint8_t)(c >> 8);
    f[132] = (uint8_t)c;
    for (int t = 0; t < 10; t++) {
        if (io->write(io->ctx, f, sizeof(f)) < 0)
            return zb_flash_fail(j, "uart write failed");
        for (int64_t dl = zr_now_ms() + 3000;;) {
            int r = zr_rd(io, dl);
            if (r == ACK) {
                s->seq++;
                return 0;
            }
            if (r == CAN)
                return zb_flash_fail(j, "bootloader cancelled the upload");
            if (r == NAK || r < 0)
                break; // retry
        }
    }
    return zb_flash_fail(j, "XMODEM: no ACK for block %u", s->seq);
}

static int up_bytes(zb_flash_t *j, const uint8_t *d, size_t n)
{
    st_t *s = j->st;
    while (n) {
        size_t k = 128 - s->bpos;
        if (k > n)
            k = n;
        memcpy(s->blk + s->bpos, d, k);
        s->bpos = (uint8_t)(s->bpos + k);
        d += k;
        n -= k;
        if (s->bpos == 128) {
            s->bpos = 0;
            if (xm_send(j, s->blk) < 0)
                return -1;
        }
    }
    return 0;
}

static int start_upload(zb_flash_t *j)
{
    st_t *s = j->st;
    s->decided = true;
    if (!s->prog_seen && !j->cfg.force)
        return zb_flash_fail(j, "no program tag: flash address unknown (force to allow)");
    if (check(j) < 0 || enter(j) < 0)
        return -1;
    return up_bytes(j, s->pre, s->pre_n);
}

static int begin(zb_flash_t *j) { return 0; }

static int feed(zb_flash_t *j, const uint8_t *d, size_t n)
{
    st_t *s = j->st;
    for (size_t i = 0; i < n; i++)
        if (parse(j, d[i]) < 0)
            return -1;
    if (j->cfg.dry_run)
        return 0;
    if (s->started)
        return up_bytes(j, d, n);
    size_t k = PRE_MAX - s->pre_n;
    if (k > n)
        k = n;
    memcpy(s->pre + s->pre_n, d, k);
    s->pre_n = (uint16_t)(s->pre_n + k);
    if (!s->prog_seen && !s->ended && s->pre_n < PRE_MAX)
        return 0; // keep buffering until the series is known
    if (start_upload(j) < 0)
        return -1;
    return up_bytes(j, d + k, n - k);
}

static int end(zb_flash_t *j, bool abort)
{
    st_t *s = j->st;
    const zb_radio_io_t *io = j->cfg.io;
    if (!abort && !s->ended)
        abort = zb_flash_fail(j, "truncated GBL (no end tag)") < 0;
    if (!abort)
        abort = check(j) < 0;
    if (!abort && !s->prog_seen) {
        if (!j->cfg.force)
            abort = zb_flash_fail(j, "no program tag: flash address unknown (force to allow)") < 0;
        warn(j, "GBL has no program data");
    }
    if (j->cfg.dry_run)
        return abort ? -1 : 0;
    if (!abort && !s->started && start_upload(j) < 0) // small file that never filled the buffer
        abort = true;
    if (abort) {
        if (s->started) { // stay in the bootloader: recoverable by flashing again
            static const uint8_t cc[3] = {CAN, CAN, CAN};
            io->write(io->ctx, cc, sizeof(cc));
        }
        return -1;
    }
    if (s->bpos) {
        memset(s->blk + s->bpos, 0xFF, 128 - s->bpos);
        s->bpos = 0;
        if (xm_send(j, s->blk) < 0)
            return -1;
    }
    zb_flash_set_phase(j, ZB_FLASH_VERIFY);
    static const uint8_t eot = EOT;
    int r = -1;
    for (int t = 0; t < 5 && r != ACK; t++) {
        io->write(io->ctx, &eot, 1);
        for (int64_t dl = zr_now_ms() + 2000; (r = zr_rd(io, dl)) >= 0 && r != ACK && r != NAK;) {
        }
    }
    if (r != ACK)
        return zb_flash_fail(j, "XMODEM: EOT not acknowledged");
    int k = upload_result(io);
    if (k)
        return zb_flash_fail(j, k > 0 ? "bootloader rejected the file" : "no upload result");
    static const uint8_t two = '2';
    zr_drain(io);
    io->write(io->ctx, &two, 1);
    zr_delay(io, 200);
    if (j->cfg.app_baud > 0 && io->set_baud)
        io->set_baud(io->ctx, j->cfg.app_baud);
    return 0;
}

const zb_flash_engine_t zb_flash_gecko = {sizeof(st_t), begin, feed, end};

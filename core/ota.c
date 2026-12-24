// Zigbee OTA Upgrade server (ZCL cluster 0x0019, ZCL spec 11.13) on the coordinator, stack independent:
// the adapters only carry APS frames. One session at a time; the image file is read by offset per block.
// Behaviour follows HOMEd (zigbee.cpp otaControl / parseClusterSpecific CLUSTER_OTA_UPGRADE): see docs/ZIGBEE_OTA.md.
// Threading: public calls take zb_core_lock and only set flags; frames and zb_hook_ota run on the core task
// (zb_ota_on_zcl from on_aps, zb_ota_tick from the 100 ms tick), both already under zb_core_lock.
#include <stdio.h>
#include <string.h>
#include "zb_core_int.h"
#include "zb_ota.h"
#include "zb_zclf.h"

#ifndef ESP_ERR_INVALID_VERSION
#define ESP_ERR_INVALID_VERSION 0x10A // esp_err.h of IDF; host test stubs lack it
#endif

static const char *TAG = "zb_ota";

#define OTA_CL 0x0019
#define OTA_BLOCK_MAX ZB_OTA_BLOCK_MAX        // 64 B data + 17 B header fits ZBOSS NCP / Z-Stack MT / EZSP without APS fragmentation
#define OTA_NOTIFY_MS 15000     // Image Notify retry while waiting for Query Next Image
#define OTA_NOTIFY_TRIES 8
#define OTA_TIMEOUT_MS 60000    // HOMEd OTA_UPGRADE_TIMEOUT: no request from the device -> session failed
#define OTA_QUERY_MS 10000      // read attributes / notify of zb_ota_query: give up after
#define OTA_REQUERY_MS 60000    // after DONE: read the new version
#define ST_SUCCESS 0x00
#define ST_ABORT 0x95
#define ST_TIMEOUT 0x94         // used as zcl_status for our own timeouts
#define ST_NO_IMAGE 0x98
#define ST_UNSUP_CL_CMD 0x81

static struct {
    zb_ota_status_t s;
    FILE *f;
    uint16_t img_manuf, img_type; uint32_t img_ver; // from the file header
    uint8_t dev_ep;                                  // device endpoint with 0x0019 out (0 = unknown, use src_ep)
    bool force, abort_req, start_req, query_req, notify_req;
    uint8_t tries;
    uint32_t t_last;                                 // last request from the device / last notify
    uint32_t requery_at;                             // after DONE (0 = none)
    uint8_t last_pct; zb_ota_state_t last_state;
    zb_ota_tuning_t tune;
    uint16_t dev_period;                             // device Minimum Block Period from its last request
    uint32_t t_tx, t_first, off_first; bool have_first; // pacing / speed
    bool use_page;
    struct { bool on; uint8_t tsn, ep, max; uint16_t nwk; uint32_t off; uint16_t manuf, type; } pend; // deferred request
    struct { bool on; uint8_t tsn, ep, max; uint16_t manuf, type, sp; uint32_t off, end, due; } page; // Image Page burst
} o = {.tune = {64, 0}};

// ---- frame builders (byte-exact ZCL 11.13; out >= 17 + data) ----
static uint8_t *le16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; return p + 2; }
static uint8_t *le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; return p + 4; }
static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint8_t *hdr(uint8_t *p, uint8_t tsn, uint8_t cmd)
{
    *p++ = ZCL_FC_CLUSTER | ZCL_FC_DIR_SRV2CLI | ZCL_FC_DISABLE_DEFRSP; // 0x19
    *p++ = tsn;
    *p++ = cmd;
    return p;
}
size_t zb_ota_build_notify(uint8_t *out, uint8_t tsn) // 0x00 Image Notify, payload type 0 (jitter only), jitter 100
{
    uint8_t *p = hdr(out, tsn, 0x00);
    *p++ = 0x00;
    *p++ = 100;
    return p - out;
}
size_t zb_ota_build_qni_rsp(uint8_t *out, uint8_t tsn, uint8_t status, uint16_t manuf, uint16_t type, uint32_t ver, uint32_t size)
{
    uint8_t *p = hdr(out, tsn, 0x02);
    *p++ = status;
    if (status == ST_SUCCESS) {
        p = le16(p, manuf); p = le16(p, type); p = le32(p, ver); p = le32(p, size);
    }
    return p - out;
}
size_t zb_ota_build_block_rsp(uint8_t *out, uint8_t tsn, uint8_t status, uint16_t manuf, uint16_t type, uint32_t ver, uint32_t off,
                              const uint8_t *data, uint8_t n)
{
    uint8_t *p = hdr(out, tsn, 0x05);
    *p++ = status;
    if (status == ST_SUCCESS) {
        p = le16(p, manuf); p = le16(p, type); p = le32(p, ver); p = le32(p, off);
        *p++ = n;
        memcpy(p, data, n);
        p += n;
    }
    return p - out;
}
size_t zb_ota_build_end_rsp(uint8_t *out, uint8_t tsn, uint16_t manuf, uint16_t type, uint32_t ver) // current/upgrade time 0 = now
{
    uint8_t *p = hdr(out, tsn, 0x07);
    p = le16(p, manuf); p = le16(p, type); p = le32(p, ver); p = le32(p, 0); p = le32(p, 0);
    return p - out;
}
size_t zb_ota_build_read_attrs(uint8_t *out, uint8_t tsn) // read client attrs 0x0002, 0x0001, 0x0008, 0x0006
{
    uint8_t *p = out;
    *p++ = ZCL_FC_DIR_SRV2CLI; // profile wide, to the client side of the cluster
    *p++ = tsn;
    *p++ = 0x00;
    static const uint16_t a[] = {0x0002, 0x0001, 0x0008, 0x0006};
    for (int i = 0; i < 4; i++)
        p = le16(p, a[i]);
    return p - out;
}

// ---- session helpers ----
static zb_device_t *dev(void) { return o.s.ieee ? zb_dev_find(o.s.ieee) : NULL; }
static uint8_t find_ep(const zb_device_t *d)
{
    for (int i = 0; d && i < d->n_ep; i++)
        for (int k = 0; k < d->ep[i].n_out; k++)
            if (d->ep[i].out[k] == OTA_CL)
                return d->ep[i].ep;
    return 1;
}
static bool active(void) { return o.s.state == ZB_OTA_WAIT_QUERY || o.s.state == ZB_OTA_TRANSFER || o.s.state == ZB_OTA_VERIFY; }
static void emit(void)
{
    if (o.s.state == o.last_state && o.s.pct == o.last_pct)
        return;
    o.last_state = o.s.state;
    o.last_pct = o.s.pct;
    if (zb_hook_ota)
        zb_hook_ota(&o.s);
}
static void finish(zb_ota_state_t st, uint8_t zcl)
{
    if (o.f) { fclose(o.f); o.f = NULL; }
    o.s.state = st;
    o.s.zcl_status = zcl;
    o.abort_req = false;
    char s[17];
    zb_ieee_str(o.s.ieee, s);
    ZB_LOGI(TAG, "%s: state %d zcl 0x%02x at %lu/%lu", s, st, zcl, (unsigned long)o.s.offset, (unsigned long)o.s.total);
}
static void send(const zb_device_t *d, uint8_t ep, const uint8_t *b, size_t n) { zb_core_send_zcl(d, ep, OTA_CL, b, (uint16_t)n); }
static void send_notify(const zb_device_t *d)
{
    uint8_t b[8];
    send(d, o.dev_ep ? o.dev_ep : find_ep(d), b, zb_ota_build_notify(b, zb_core_tsn()));
}
static void dev_info(uint16_t manuf, uint16_t type, uint32_t ver)
{
    o.s.dev_known = true;
    o.s.dev_manuf = manuf;
    o.s.dev_img_type = type;
    o.s.dev_file_ver = ver;
}
static void def_rsp(const zb_device_t *d, const zb_evt_t *e, const zcl_hdr_t *h, uint8_t st)
{
    if (h->fc & ZCL_FC_DISABLE_DEFRSP)
        return;
    uint8_t r[8];
    send(d, e->src_ep, r, zcl_build_default_rsp(r, sizeof(r), h->fc, h->manuf, h->tsn, h->cmd, st));
}

// ---- requests from devices (core task) ----
static void on_qni(const zb_device_t *d, const zb_evt_t *e, const zcl_hdr_t *h, const uint8_t *p, size_t n)
{
    uint8_t b[24];
    if (n < 9)
        return;
    uint16_t manuf = rd16(p + 1), type = rd16(p + 3);
    uint32_t ver = rd32(p + 5);
    bool mine = d->ieee == o.s.ieee;
    if (mine) {
        dev_info(manuf, type, ver);
        if (o.s.state == ZB_OTA_QUERYING)
            o.s.state = ZB_OTA_IDLE; // answered: version known
    }
    if (!mine || !active() || o.abort_req) {
        send(d, e->src_ep, b, zb_ota_build_qni_rsp(b, h->tsn, ST_NO_IMAGE, 0, 0, 0, 0));
        if (mine && o.abort_req && active())
            finish(ZB_OTA_CANCELLED, ST_ABORT);
        return;
    }
    // HOMEd: equal version or other manuf/type -> no image (downgrade allowed); force: echo the device ids, allow equal
    if (!o.force && (manuf != o.img_manuf || type != o.img_type || ver == o.img_ver)) {
        send(d, e->src_ep, b, zb_ota_build_qni_rsp(b, h->tsn, ST_NO_IMAGE, 0, 0, 0, 0));
        if (o.s.state == ZB_OTA_WAIT_QUERY)
            finish(ZB_OTA_FAILED, ST_NO_IMAGE);
        return;
    }
    o.dev_ep = e->src_ep;
    o.t_last = zb_ms();
    if (o.s.state == ZB_OTA_WAIT_QUERY)
        o.s.state = ZB_OTA_TRANSFER;
    send(d, e->src_ep, b, zb_ota_build_qni_rsp(b, h->tsn, ST_SUCCESS, o.force ? manuf : o.img_manuf, o.force ? type : o.img_type, o.img_ver, o.s.total));
}
// returns data bytes sent, -1 when an ABORT was sent
static int do_block(const zb_device_t *d, uint8_t ep, uint8_t tsn, uint16_t manuf, uint16_t type, uint32_t off, uint8_t max)
{
    uint8_t b[17 + OTA_BLOCK_MAX];
    bool mine = d->ieee == o.s.ieee && (o.s.state == ZB_OTA_TRANSFER || o.s.state == ZB_OTA_VERIFY);
    if (!mine || o.abort_req || !o.f || off > o.s.total) {
        send(d, ep, b, zb_ota_build_block_rsp(b, tsn, ST_ABORT, 0, 0, 0, 0, NULL, 0));
        if (mine)
            finish(o.abort_req ? ZB_OTA_CANCELLED : ZB_OTA_FAILED, ST_ABORT);
        return -1;
    }
    uint32_t left = o.s.total - off;
    uint8_t cap = o.tune.block_size;
    uint8_t len = max < cap ? max : cap;
    if (len > left)
        len = (uint8_t)left;
    uint8_t data[OTA_BLOCK_MAX];
    if (len && (fseek(o.f, (long)off, SEEK_SET) || fread(data, 1, len, o.f) != len)) {
        send(d, ep, b, zb_ota_build_block_rsp(b, tsn, ST_ABORT, 0, 0, 0, 0, NULL, 0));
        finish(ZB_OTA_FAILED, ST_ABORT);
        return -1;
    }
    uint32_t now = zb_ms();
    o.t_last = o.t_tx = now;
    o.s.state = ZB_OTA_TRANSFER;
    if (!o.have_first) { o.have_first = true; o.t_first = now; o.off_first = off; }
    if (off + len > o.s.offset)
        o.s.offset = off + len;
    o.s.pct = o.s.total ? (uint8_t)((uint64_t)o.s.offset * 100 / o.s.total) : 0;
    o.s.block_size = len;
    o.s.block_period_ms = o.tune.min_block_period_ms > o.dev_period ? o.tune.min_block_period_ms : o.dev_period;
    uint32_t dt = now - o.t_first, done = o.s.offset - o.off_first;
    o.s.bytes_per_s = dt ? (uint32_t)((uint64_t)done * 1000 / dt) : 0;
    o.s.eta_s = o.s.bytes_per_s ? (o.s.total - o.s.offset + o.s.bytes_per_s - 1) / o.s.bytes_per_s : 0; // rounded up
    if (o.s.offset >= o.s.total)
        o.s.state = ZB_OTA_VERIFY;
    send(d, ep, b, zb_ota_build_block_rsp(b, tsn, ST_SUCCESS, o.force ? manuf : o.img_manuf, o.force ? type : o.img_type, o.img_ver, off, data, len));
    return len;
}
static void on_block(const zb_device_t *d, const zb_evt_t *e, const zcl_hdr_t *h, const uint8_t *p, size_t n)
{
    if (n < 14)
        return;
    uint16_t manuf = rd16(p + 1), type = rd16(p + 3);
    uint32_t off = rd32(p + 9);
    uint8_t max = p[13];
    o.page.on = false; // a Block Request mid-page wins
    size_t q = 14 + ((p[0] & 1) ? 8 : 0);
    o.dev_period = ((p[0] & 2) && n >= q + 2) ? rd16(p + q) : 0;
    uint32_t per = o.tune.min_block_period_ms > o.dev_period ? o.tune.min_block_period_ms : o.dev_period;
    if (per && o.s.state == ZB_OTA_TRANSFER && d->ieee == o.s.ieee && !o.abort_req && zb_ms() - o.t_tx < per) {
        o.pend.on = true; o.pend.tsn = h->tsn; o.pend.ep = e->src_ep; o.pend.max = max; // a retry replaces the older one
        o.pend.nwk = d->nwk; o.pend.off = off; o.pend.manuf = manuf; o.pend.type = type;
        return;
    }
    o.pend.on = false;
    do_block(d, e->src_ep, h->tsn, manuf, type, off, max);
}
// Image Page burst: one block now if due; next due = due + spacing (several per tick when spacing < tick, max 8)
static void page_step(const zb_device_t *d, uint32_t now)
{
    for (int k = 0; k < 8 && o.page.on && (int32_t)(now - o.page.due) >= 0; k++) {
        uint32_t left = o.page.end - o.page.off;
        uint8_t mx = o.page.max;
        if (mx > left)
            mx = (uint8_t)left;
        int len = do_block(d, o.page.ep, o.page.tsn, o.page.manuf, o.page.type, o.page.off, mx);
        if (len <= 0 || o.s.state != ZB_OTA_TRANSFER) { o.page.on = false; break; }
        o.page.off += (uint32_t)len;
        o.page.due += o.page.sp;
        if (o.page.off >= o.page.end)
            o.page.on = false; // device sends the next Page Request (or Block Requests for gaps)
    }
}
// ZCL 11.13.6.4: fc, manuf, type, ver, offset, max data size, page size, response spacing [, IEEE]
static void on_page(const zb_device_t *d, const zb_evt_t *e, const zcl_hdr_t *h, const uint8_t *p, size_t n)
{
    if (!o.use_page) {
        def_rsp(d, e, h, ST_UNSUP_CL_CMD); // device falls back to Image Block Requests
        return;
    }
    if (n < 18)
        return;
    o.pend.on = false;
    uint16_t manuf = rd16(p + 1), type = rd16(p + 3), psz = rd16(p + 14), sp = rd16(p + 16);
    uint32_t off = rd32(p + 9);
    uint8_t max = p[13];
    bool mine = d->ieee == o.s.ieee && o.s.state == ZB_OTA_TRANSFER && !o.abort_req && o.f && off < o.s.total && max && psz;
    if (!mine) {
        o.page.on = false;
        do_block(d, e->src_ep, h->tsn, manuf, type, off, max); // sends ABORT (or a single block at EOF edge)
        return;
    }
    uint32_t end = off + psz;
    if (end > o.s.total)
        end = o.s.total; // last short page
    o.dev_period = 0;
    o.s.page_mode = true;
    o.page.on = true; // a resent page request restarts from its offset
    o.page.tsn = h->tsn; o.page.ep = e->src_ep; o.page.max = max; o.page.manuf = manuf; o.page.type = type;
    o.page.off = off; o.page.end = end;
    o.page.sp = sp > o.tune.min_block_period_ms ? sp : o.tune.min_block_period_ms;
    o.page.due = zb_ms();
    o.t_last = o.page.due;
    page_step(d, o.page.due);
    o.s.block_period_ms = o.page.sp;
}
static void on_end(const zb_device_t *d, const zb_evt_t *e, const zcl_hdr_t *h, const uint8_t *p, size_t n)
{
    if (n < 1)
        return;
    bool mine = d->ieee == o.s.ieee && (o.s.state == ZB_OTA_TRANSFER || o.s.state == ZB_OTA_VERIFY);
    if (!mine) {
        def_rsp(d, e, h, ST_ABORT);
        return;
    }
    if (p[0] != ST_SUCCESS) { // device rejected the image (e.g. bad signature, downgrade refused); no response needed
        def_rsp(d, e, h, ST_SUCCESS);
        finish(ZB_OTA_FAILED, p[0]);
        return;
    }
    if (o.abort_req) {
        def_rsp(d, e, h, ST_ABORT);
        finish(ZB_OTA_CANCELLED, ST_ABORT);
        return;
    }
    uint16_t manuf = n >= 9 ? rd16(p + 1) : o.img_manuf, type = n >= 9 ? rd16(p + 3) : o.img_type;
    uint8_t b[20];
    send(d, e->src_ep, b, zb_ota_build_end_rsp(b, h->tsn, o.force ? manuf : o.img_manuf, o.force ? type : o.img_type, o.img_ver));
    o.s.pct = 100;
    o.s.offset = o.s.total;
    finish(ZB_OTA_DONE, ST_SUCCESS);
    o.s.dev_file_ver = o.img_ver;
    o.requery_at = zb_ms() + OTA_REQUERY_MS;
    if (!o.requery_at)
        o.requery_at = 1;
}
static void on_read_rsp(const zb_device_t *d, const uint8_t *p, size_t n)
{
    // records: attr(2) status(1) [type(1) value]
    bool any = false;
    while (n >= 3) {
        uint16_t a = rd16(p);
        uint8_t st = p[2];
        p += 3; n -= 3;
        if (st)
            continue;
        if (n < 1)
            break;
        uint8_t t = *p++; n--;
        size_t len = t == 0x20 || t == 0x30 ? 1 : t == 0x21 ? 2 : t == 0x23 ? 4 : 0;
        if (!len || n < len)
            break;
        uint32_t v = len == 1 ? p[0] : len == 2 ? rd16(p) : rd32(p);
        if (a == 0x0002) { o.s.dev_file_ver = v; any = true; }
        else if (a == 0x0001) o.s.dev_manuf = (uint16_t)v;
        else if (a == 0x0008) o.s.dev_img_type = (uint16_t)v;
        else if (a == 0x0006) o.s.dev_upg_status = (uint8_t)v;
        p += len; n -= len;
    }
    if (any) {
        o.s.dev_known = true;
        if (o.s.state == ZB_OTA_QUERYING)
            o.s.state = ZB_OTA_IDLE;
    }
}

bool zb_ota_on_zcl(zb_device_t *d, const zb_evt_t *e)
{
    zcl_hdr_t h;
    if (e->cluster != OTA_CL || e->profile != 0x0104 || !zcl_parse_hdr(e->data, e->len, &h))
        return false;
    const uint8_t *p = e->data + h.hdr_len;
    size_t n = e->len - h.hdr_len;
    if (!(h.fc & ZCL_FC_CLUSTER)) {
        if (h.cmd == 0x01 && d->ieee == o.s.ieee) { // Read Attributes Response of our query
            on_read_rsp(d, p, n);
            emit();
            return true;
        }
        return false; // default responses etc.: normal path
    }
    if (h.fc & ZCL_FC_DIR_SRV2CLI)
        return false;
    switch (h.cmd) {
    case 0x01: on_qni(d, e, &h, p, n); break;
    case 0x03: on_block(d, e, &h, p, n); break;
    case 0x06: on_end(d, e, &h, p, n); break;
    case 0x04: on_page(d, e, &h, p, n); break; // optional (tuning.use_page), else UNSUP: device falls back to blocks
    default: def_rsp(d, e, &h, ST_UNSUP_CL_CMD); break;
    }
    emit();
    return true;
}

void zb_ota_tick(void)
{
    uint32_t now = zb_ms();
    zb_device_t *d = dev();
    if (o.pend.on) {
        uint32_t per = o.tune.min_block_period_ms > o.dev_period ? o.tune.min_block_period_ms : o.dev_period;
        if (!d || o.s.state != ZB_OTA_TRANSFER)
            o.pend.on = false;
        else if (now - o.t_tx >= per) {
            o.pend.on = false;
            do_block(d, o.pend.ep, o.pend.tsn, o.pend.manuf, o.pend.type, o.pend.off, o.pend.max);
        }
    }
    if (o.page.on) {
        if (!d || o.s.state != ZB_OTA_TRANSFER)
            o.page.on = false;
        else
            page_step(d, now);
    }
    if (o.query_req) {
        o.query_req = false;
        if (d) {
            uint8_t b[16];
            send(d, find_ep(d), b, zb_ota_build_read_attrs(b, zb_core_tsn()));
            send_notify(d); // provokes a Query Next Image (fallback when the attributes are unsupported)
        }
        o.t_last = now;
    }
    if (o.start_req) {
        o.start_req = false;
        o.tries = 0;
        o.t_last = now - OTA_NOTIFY_MS; // notify now
    }
    if (o.abort_req && o.s.state == ZB_OTA_WAIT_QUERY)
        finish(ZB_OTA_CANCELLED, ST_ABORT);
    switch (o.s.state) {
    case ZB_OTA_QUERYING:
        if (now - o.t_last > OTA_QUERY_MS)
            o.s.state = ZB_OTA_IDLE; // no answer; dev_known stays as it was
        break;
    case ZB_OTA_WAIT_QUERY:
        if (now - o.t_last >= OTA_NOTIFY_MS) {
            if (o.tries >= OTA_NOTIFY_TRIES || !d) {
                finish(ZB_OTA_FAILED, ST_TIMEOUT);
                break;
            }
            o.tries++;
            o.t_last = now;
            send_notify(d);
        }
        break;
    case ZB_OTA_TRANSFER:
    case ZB_OTA_VERIFY:
        if (now - o.t_last > OTA_TIMEOUT_MS)
            finish(o.abort_req ? ZB_OTA_CANCELLED : ZB_OTA_FAILED, o.abort_req ? ST_ABORT : ST_TIMEOUT);
        break;
    default:
        if (o.requery_at && (int32_t)(now - o.requery_at) >= 0 && o.s.state == ZB_OTA_DONE && d) {
            o.requery_at = 0;
            uint8_t b[16];
            send(d, find_ep(d), b, zb_ota_build_read_attrs(b, zb_core_tsn())); // new version; state stays DONE
        }
        break;
    }
    emit();
}

// ---- public API (any task) ----
esp_err_t zb_ota_query(uint64_t ieee)
{
    esp_err_t r = ESP_OK;
    zb_core_lock();
    if (!zb_dev_find(ieee))
        r = ESP_ERR_NOT_FOUND;
    else if (active())
        r = ieee == o.s.ieee ? ESP_OK : ESP_ERR_INVALID_STATE;
    else {
        if (ieee != o.s.ieee) {
            memset(&o.s, 0, sizeof(o.s));
            o.s.ieee = ieee;
        }
        o.s.state = ZB_OTA_QUERYING;
        o.requery_at = 0;
        o.query_req = true;
    }
    zb_core_unlock();
    return r;
}

esp_err_t zb_ota_start(uint64_t ieee, const char *path, bool force)
{
    uint8_t buf[69];
    zb_ota_hdr_t hd;
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f)
        return ESP_ERR_NOT_FOUND;
    size_t n = fread(buf, 1, sizeof(buf), f);
    long fsz = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (zb_ota_hdr_parse(buf, n, &hd) != ESP_OK || fsz < 0 || hd.total_size > (uint32_t)fsz || hd.total_size < hd.hdr_len) {
        fclose(f);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t r = ESP_OK;
    zb_core_lock();
    const zb_device_t *d = zb_dev_find(ieee);
    if (!d)
        r = ESP_ERR_NOT_FOUND;
    else if (active())
        r = ESP_ERR_INVALID_STATE;
    else if (!force && o.s.ieee == ieee && o.s.dev_known && (o.s.dev_manuf != hd.manuf || o.s.dev_img_type != hd.img_type))
        r = ESP_ERR_INVALID_VERSION; // mismatch with the known device ids: caller needs force
    if (r != ESP_OK) {
        zb_core_unlock();
        fclose(f);
        return r;
    }
    if (o.f)
        fclose(o.f);
    if (o.s.ieee != ieee) {
        memset(&o.s, 0, sizeof(o.s));
        o.s.ieee = ieee;
        o.dev_ep = 0;
    }
    o.f = f;
    o.img_manuf = hd.manuf;
    o.img_type = hd.img_type;
    o.img_ver = hd.file_ver;
    o.force = force;
    o.abort_req = o.query_req = false;
    o.requery_at = 0;
    o.pend.on = o.have_first = o.page.on = false;
    o.s.page_mode = false;
    o.s.use_page = o.use_page;
    o.dev_period = 0;
    o.s.block_size = 0; o.s.block_period_ms = 0; o.s.bytes_per_s = 0; o.s.eta_s = 0;
    o.s.total = hd.total_size;
    o.s.offset = 0;
    o.s.pct = 0;
    o.s.zcl_status = 0;
    o.s.state = ZB_OTA_WAIT_QUERY;
    o.start_req = true;
    zb_core_unlock();
    ZB_LOGI(TAG, "start: image %04x/%04x v%08lx %lu B%s", hd.manuf, hd.img_type, (unsigned long)hd.file_ver,
            (unsigned long)hd.total_size, force ? " (force)" : "");
    return ESP_OK;
}

esp_err_t zb_ota_cancel(void)
{
    zb_core_lock();
    bool a = active();
    if (a)
        o.abort_req = true; // WAIT_QUERY: next tick; TRANSFER/VERIFY: next request answered ABORT (or timeout)
    zb_core_unlock();
    return a ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void zb_ota_get(zb_ota_status_t *out)
{
    zb_core_lock();
    *out = o.s;
    zb_core_unlock();
}

esp_err_t zb_ota_set_tuning(const zb_ota_tuning_t *t)
{
    if (!t || t->block_size < ZB_OTA_BLOCK_MIN || t->block_size > OTA_BLOCK_MAX)
        return ESP_ERR_INVALID_ARG;
    zb_core_lock();
    o.tune = *t;
    zb_core_unlock();
    return ESP_OK;
}

void zb_ota_get_tuning(zb_ota_tuning_t *t)
{
    zb_core_lock();
    *t = o.tune;
    zb_core_unlock();
}

void zb_ota_set_page(bool on)
{
    zb_core_lock();
    o.use_page = o.s.use_page = on;
    if (!on)
        o.page.on = false;
    zb_core_unlock();
}

bool zb_ota_get_page(void)
{
    zb_core_lock();
    bool r = o.use_page;
    zb_core_unlock();
    return r;
}

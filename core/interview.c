// Device interview: node descriptor -> active endpoints -> simple descriptors -> Basic (manufacturer/model/power/fw)
// -> library request -> DONE. Runs in the zb_core task. Bind/report (BIND_REPORT) follows in the handlers/library layer.
#include <stdio.h>
#include <string.h>
#include "zb_power.h"
#include "zb_core_int.h"
#include "zb_lib.h"
#include "zb_zclf.h"

static const char *TAG = "zb_iv";
esp_err_t zb_lib_request(uint32_t hash, const char *manuf, const char *model) __attribute__((weak)); // optional
#define IV_MAX 8
#define IV_TIMEOUT_MS 4000
#define IV_RETRIES 4

typedef struct {
    zb_device_t *d;
    uint8_t eps[32], n_eps, ep_idx, basic_ep;
    uint8_t retries, basic_tsn;
    uint32_t deadline;
} iv_ctx_t;
static iv_ctx_t s_iv[IV_MAX];

const char *zb_iv_name(uint8_t iv)
{
    static const char *n[] = {"new", "nodeDesc", "activeEp", "simpleDesc", "basic", "library", "bindReport", "done", "failed"};
    return iv <= ZB_IV_FAILED ? n[iv] : "?";
}

static iv_ctx_t *ctx_of(const zb_device_t *d)
{
    for (int i = 0; i < IV_MAX; i++)
        if (s_iv[i].d == d)
            return &s_iv[i];
    return NULL;
}

void zb_iv_forget(zb_device_t *d)
{
    iv_ctx_t *c = ctx_of(d);
    if (c)
        memset(c, 0, sizeof(*c));
}

static void send_step(iv_ctx_t *c)
{
    zb_device_t *d = c->d;
    const zb_adapter_ops_t *a = zb_core_adapter();
    uint8_t b[16];
    esp_err_t e = ESP_FAIL;
    c->deadline = zb_ms() + IV_TIMEOUT_MS * (c->retries + 1);
    switch (d->interview) {
    case ZB_IV_NODE_DESC:
        e = a->send_zdo(d->nwk, 0x0002, b, zdo_build_nwk(b, d->nwk));
        break;
    case ZB_IV_ACTIVE_EP:
        e = a->send_zdo(d->nwk, 0x0005, b, zdo_build_nwk(b, d->nwk));
        break;
    case ZB_IV_SIMPLE_DESC:
        e = a->send_zdo(d->nwk, 0x0004, b, zdo_build_simple(b, d->nwk, c->eps[c->ep_idx]));
        break;
    case ZB_IV_BASIC: {
        static const uint16_t ids[] = {ZCL_BASIC_MANUF, ZCL_BASIC_MODEL, ZCL_BASIC_POWER, ZCL_BASIC_SW_BUILD, ZCL_BASIC_APP_VER};
        uint8_t z[24];
        c->basic_tsn = zb_core_tsn();
        // some devices (Xiaomi) reject long reads: after 2 failures ask only for the model
        size_t n = zclf_build_read(z, sizeof(z), c->basic_tsn, 0, ids, c->retries >= 2 ? 2 : 5);
        e = zb_core_send_zcl(d, c->basic_ep, ZCL_CLUSTER_BASIC, z, n);
        break;
    }
    default:
        return;
    }
    ZB_LOGI(TAG, "%04x %s (try %u): %s", d->nwk, zb_iv_name(d->interview), c->retries + 1, e == ESP_OK ? "sent" : "send failed");
}

static void set_state(iv_ctx_t *c, uint8_t st)
{
    c->d->interview = st;
    c->retries = 0;
    send_step(c);
}

static void finish(iv_ctx_t *c, bool ok)
{
    // homed interviewTimeoutHandler: LUMI devices that only report modelName are battery powered
    if (!c->d->power_source && !strncmp(c->d->model, "lumi", 4))
        c->d->power_source = ZB_PS_BATTERY;
    zb_device_t *d = c->d;
    char s[17];
    zb_ieee_str(d->ieee, s);
    if (ok) {
        d->lib_hash = zb_lib_hash(d->manuf, d->model);
        d->lib_state = ZB_LIB_GENERIC;
        if (zb_lib_request && zb_lib_request(d->lib_hash, d->manuf, d->model) == ESP_OK)
            d->lib_state = ZB_LIB_PENDING;
        d->interview = ZB_IV_DONE;
        if (!d->name[0] || (d->model[0] && !strcmp(d->name, s))) // also a resumed interview: IEEE name -> model
            snprintf(d->name, sizeof(d->name), "%s", d->model[0] ? d->model : s);
        ZB_LOGI(TAG, "%s interview done: \"%s\" / \"%s\" fw \"%s\" eps %u lib %08lx", s, d->manuf, d->model, d->fw, d->n_ep,
                (unsigned long)d->lib_hash);
    } else {
        d->interview = ZB_IV_FAILED;
        ZB_LOGW(TAG, "%s interview failed", s);
    }
    zb_core_save(d);
    memset(c, 0, sizeof(*c));
    zb_core_notify(d, ok ? "interviewFinished" : "interviewFailed");
}

// homed interviewTimeoutHandler: "some LUMI devices send modelName attribute on join" -> finished without answers
static bool lumi_finish(zb_device_t *d)
{
    if (strncmp(d->model, "lumi", 4))
        return false;
    iv_ctx_t *c = ctx_of(d), tmp = {.d = d};
    if (!d->manuf[0])
        snprintf(d->manuf, sizeof(d->manuf), "LUMI");
    d->manuf_code = 0x1037;
    d->power_source = ZB_PS_BATTERY;
    finish(c ? c : &tmp, true);
    return true;
}

void zb_iv_start(zb_device_t *d)
{
    iv_ctx_t *c = ctx_of(d);
    if (!c)
        for (int i = 0; i < IV_MAX && !c; i++)
            if (!s_iv[i].d)
                c = &s_iv[i];
    if (!c) {
        ZB_LOGW(TAG, "too many interviews, %04x deferred", d->nwk);
        d->interview = ZB_IV_NEW; // retried by the core tick
        return;
    }
    memset(c, 0, sizeof(*c));
    c->d = d;
    set_state(c, ZB_IV_NODE_DESC);
}

static bool has_in(const zb_endpoint_t *e, uint16_t cl)
{
    for (int i = 0; i < e->n_in; i++)
        if (e->in[i] == cl)
            return true;
    return false;
}

static void after_eps_ep(iv_ctx_t *c)
{
    zb_device_t *d = c->d;
    c->basic_ep = d->n_ep ? d->ep[0].ep : 1;
    for (int i = 0; i < d->n_ep; i++)
        if (d->ep[i].profile != 0xA1E0 && has_in(&d->ep[i], ZCL_CLUSTER_BASIC)) {
            c->basic_ep = d->ep[i].ep;
            break;
        }
}

static void after_eps(iv_ctx_t *c)
{
    after_eps_ep(c);
    set_state(c, ZB_IV_BASIC);
}

void zb_iv_on_zdo(zb_device_t *d, const zb_evt_t *e)
{
    iv_ctx_t *c = ctx_of(d);
    if (!c)
        return;
    switch (e->cluster) {
    case 0x8002: {
        zdo_node_desc_t nd;
        if (d->interview != ZB_IV_NODE_DESC || !zdo_parse_node_desc(e->data, e->len, &nd) || nd.status)
            return;
        d->logical_type = nd.logical_type;
        d->manuf_code = nd.manuf;
        d->rx_on_idle = nd.mac_cap & 0x08;
        set_state(c, ZB_IV_ACTIVE_EP);
        break;
    }
    case 0x8005: {
        zdo_active_ep_t ae;
        if (d->interview != ZB_IV_ACTIVE_EP || !zdo_parse_active_ep(e->data, e->len, &ae) || ae.status)
            return;
        memcpy(c->eps, ae.ep, ae.n);
        c->n_eps = ae.n;
        c->ep_idx = 0;
        zb_dev_free_eps(d);
        if (!ae.n) {
            after_eps(c);
            return;
        }
        set_state(c, ZB_IV_SIMPLE_DESC);
        break;
    }
    case 0x8004: {
        zdo_simple_t sd;
        if (d->interview != ZB_IV_SIMPLE_DESC || !zdo_parse_simple(e->data, e->len, &sd))
            return;
        if (!sd.status && sd.ep == c->eps[c->ep_idx])
            zb_dev_set_ep(d, sd.ep, sd.profile, sd.dev_id, sd.in, sd.n_in, sd.out, sd.n_out);
        else if (sd.status || sd.ep != c->eps[c->ep_idx])
            return; // wait for retry
        if (++c->ep_idx >= c->n_eps)
            after_eps(c);
        else {
            c->retries = 0;
            send_step(c);
        }
        break;
    }
    default:
        break;
    }
}

static void on_basic_attr(const zcl_attr_t *a, void *arg)
{
    zb_device_t *d = arg;
    int64_t v;
    if (a->status)
        return;
    switch (a->id) {
    case ZCL_BASIC_MANUF: zcl_attr_str(a, d->manuf, sizeof(d->manuf)); break;
    case ZCL_BASIC_MODEL: zcl_attr_str(a, d->model, sizeof(d->model)); break;
    case ZCL_BASIC_SW_BUILD: zcl_attr_str(a, d->fw, sizeof(d->fw)); break;
    case ZCL_BASIC_APP_VER: // homed zigbee.cpp parseAttribute: 8-bit unsigned only (LUMI data point layout, e.g. FP1)
        if (a->type == 0x20 && zcl_attr_int(a, &v))
            d->version = (uint8_t)v;
        break;
    case ZCL_BASIC_POWER:
        // homed zigbee.cpp: 8-bit unsigned/enum value stored raw (bit7 = battery backup)
        if ((a->type == 0x20 || a->type == 0x30) && zcl_attr_int(a, &v))
            d->power_source = (uint8_t)v;
        break;
    default: break;
    }
}

static void on_version_attr(const zcl_attr_t *a, void *arg)
{
    if (a->id == ZCL_BASIC_APP_VER)
        on_basic_attr(a, arg);
}

bool zb_iv_on_zcl(zb_device_t *d, const zb_evt_t *e)
{
    // homed parseAttribute: Basic attributes of a not finished device are taken from any read response or report
    // (old LUMI sleepy devices announce modelName on join and do not answer requests afterwards)
    if (e->cluster != ZCL_CLUSTER_BASIC)
        return false;
    zcl_hdr_t h;
    if (!zcl_parse_hdr(e->data, e->len, &h))
        return false;
    if (h.cmd != ZCL_CMD_READ_ATTR_RSP && h.cmd != ZCL_CMD_REPORT_ATTR)
        return false;
    if (d->interview == ZB_IV_DONE && !d->model[0]) { // Basic step was lost (timed out): resumed by any Basic answer
        zcl_parse_attrs(h.cmd, e->data + h.hdr_len, e->len - h.hdr_len, on_basic_attr, d);
        if (!d->model[0])
            return false;
        iv_ctx_t tmp = {.d = d};
        ZB_LOGI(TAG, "%04x: Basic attributes arrived after the interview, finishing it again", d->nwk);
        finish(&tmp, true); // library lookup with the model, "interviewFinished" = bindings/reporting/discovery again
        return h.cmd == ZCL_CMD_READ_ATTR_RSP;
    }
    if (d->interview == ZB_IV_DONE) { // homed takes the application version from any basic report/read response
        uint8_t ver = d->version;
        zcl_parse_attrs(h.cmd, e->data + h.hdr_len, e->len - h.hdr_len, on_version_attr, d);
        if (d->version != ver)
            zb_core_save(d);
        return false;
    }
    zcl_parse_attrs(h.cmd, e->data + h.hdr_len, e->len - h.hdr_len, on_basic_attr, d);
    iv_ctx_t *c = ctx_of(d);
    bool step = c && d->interview == ZB_IV_BASIC;
    if (step && d->model[0])
        finish(c, true);
    else if (!c) // no interview running (failed earlier): homed would finish a LUMI device on its timeout
        lumi_finish(d);
    return step && h.cmd == ZCL_CMD_READ_ATTR_RSP;
}

// The Basic step of a device whose interview finished without a model (Basic timed out, e.g. a command of the user took
// its place in the queue of a sleepy device): asked again right after a message of the device (a sleepy device listens
// only then), at most every IV_RESUME_MS and IV_RESUME_TRIES times per device and boot.
#define IV_RESUME_MS 60000u
#define IV_RESUME_TRIES 5
void zb_iv_on_rx(zb_device_t *d)
{
    static struct { uint64_t ieee; uint32_t ms; uint8_t n; } s_res[IV_MAX];
    if (d->interview != ZB_IV_DONE || d->model[0] || !d->n_ep)
        return;
    int k = 0;
    for (int i = 0; i < IV_MAX; i++) {
        if (s_res[i].ieee == d->ieee) { k = i; goto found; }
        if ((int32_t)(s_res[i].ms - s_res[k].ms) < 0)
            k = i;
    }
    s_res[k].ieee = d->ieee;
    s_res[k].n = 0;
    s_res[k].ms = zb_ms() - IV_RESUME_MS;
found:
    if (s_res[k].n >= IV_RESUME_TRIES || zb_ms() - s_res[k].ms < IV_RESUME_MS)
        return;
    s_res[k].ms = zb_ms();
    s_res[k].n++;
    iv_ctx_t c = {.d = d, .retries = 2}; // short form (model first): the long read was what failed before
    after_eps_ep(&c);
    static const uint16_t ids[] = {ZCL_BASIC_MANUF, ZCL_BASIC_MODEL, ZCL_BASIC_POWER, ZCL_BASIC_SW_BUILD, ZCL_BASIC_APP_VER};
    uint8_t z[24];
    size_t n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, ids, s_res[k].n & 1 ? 5 : 2);
    esp_err_t e = zb_core_send_zcl(d, c.basic_ep, ZCL_CLUSTER_BASIC, z, n);
    ZB_LOGI(TAG, "%04x: no model after the interview, Basic read again (%u): %s", d->nwk, s_res[k].n, e == ESP_OK ? "sent" : "failed");
}

void zb_iv_tick(void)
{
    uint32_t now = zb_ms();
    for (int i = 0; i < IV_MAX; i++) {
        iv_ctx_t *c = &s_iv[i];
        if (!c->d || (int32_t)(now - c->deadline) < 0)
            continue;
        if (lumi_finish(c->d))
            continue;
        if (++c->retries >= IV_RETRIES) {
            // basic failed but descriptors are known: keep the device usable (generic) instead of FAILED
            finish(c, c->d->interview == ZB_IV_BASIC && c->d->n_ep);
            continue;
        }
        send_step(c);
    }
}

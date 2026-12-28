// Integration glue: core <-> library <-> handlers <-> MQTT.
// Everything here runs in the zb_core task except the MQTT set/cmd entry points (they post to the core queue).
#include <stdio.h>
#include <time.h>
#include <string.h>
#include "xzg_zigbee.h"
#include "zb_core.h"
#include "zb_handlers.h"
#include "zb_lib.h"
#include "zb_mqtt.h"
#include "zb_disc.h"
#include "../core/zb_port.h"
#include "../core/zb_core_int.h"
#include "../core/zb_trace.h"
#include "zb_zclf.h"
#include "zb_groups.h"
#include "zb_power.h"
#include "zb_avail.h"
#include "zb_change.h"

static const char *TAG = "zb_glue";

static struct { uint64_t ieee; uint8_t ep, tries; uint32_t due; char json[96]; } s_pend;
// A set for a device whose interview (or library lookup) is still running is kept here and sent when it is finished.
// Sending at once raced the interview: the frames of the command took the place of the interview requests in the
// (indirect) queue of a sleepy device and the Basic step was lost (no manufacturer/model = no library, missing data).
// homed has no actions before the interview is finished (the command is simply not possible); we keep it instead.
#define DEFER_N 4
#define DEFER_MS 120000u
static struct { uint64_t ieee; uint8_t ep; uint32_t ms; char json[96]; } s_defer[DEFER_N];
// first key of a set (SET_RESULT key), "" when none
static void set_result(uint64_t ieee, uint8_t ep, const char *json, int status)
{
    if (!zb_change_on())
        return;
    cJSON *v = cJSON_Parse(json);
    const char *k = cJSON_IsObject(v) && v->child ? v->child->string : NULL;
    zb_change_add(ZB_CH_SET_RESULT, zb_dev_find(ieee), ieee, ep, k, NULL, NULL, status);
    cJSON_Delete(v);
}
static bool set_busy(const zb_device_t *d) { return d->interview != ZB_IV_DONE || d->lib_state == ZB_LIB_PENDING; }
static void sse_state(const zb_device_t *d);
static void rst_tick(uint32_t now) // homed "<property>ResetTimeout" for any property (handlers keep the timers)
{
    uint64_t ieee;
    char key[40];
    while (zb_handlers_reset_due(now, &ieee, key, sizeof(key))) {
        zb_device_t *d = zb_dev_find(ieee);
        if (d && !d->removed && zb_handlers_reset_apply(d, key)) {
            zb_trace_ev("%s %04x %s reset", d->name, d->nwk, key);
            d->st_dirty = true;
            sse_state(d);
            zb_mqtt_publish_device(d, false);
        }
    }
}
static uint32_t s_boot_ms;
static void keep_hashes(void);
static void read_scaling(zb_device_t *d);
static void color_caps_read(zb_device_t *d, uint8_t ep);

// ---------------------------------------------------------------- HA discovery
void zb_disc_publish(const zb_device_t *d) __attribute__((weak));
void zb_disc_tick(void) __attribute__((weak));
// core task: announce every device again (after MQTT (re)connect, discovery switched on)
void zb_disc_resend_hook(void)
{
    for (int i = 0; i < zb_dev_count(); i++)
        zb_disc_publish(zb_dev_at(i));
    for (int i = 0; i < zb_group_count(); i++)
        zb_disc_publish(zb_group_at(i));
}

// ---------------------------------------------------------------- SSE (/events, zb_* names of §4); the host provides zb_sse_send
#include "xzg_zigbee_port.h"
static void sse(const char *ev, cJSON *j) // consumes j
{
    if (zb_sse_send && j) {
        char *s = cJSON_PrintUnformatted(j);
        if (s)
            zb_sse_send(ev, s);
        cJSON_free(s);
    }
    cJSON_Delete(j);
}
static void sse_state(const zb_device_t *d)
{
    if (!zb_sse_send || !d->state)
        return;
    cJSON *j = cJSON_CreateObject();
    char s[ZB_GROUP_ID_STR_MAX];
    zb_group_id_str(d->ieee, s); // "group_<id>" for a group
    cJSON_AddStringToObject(j, "ieee", s);
    cJSON_AddItemToObject(j, "values", cJSON_Duplicate(d->state, 1));
    cJSON_AddNumberToObject(cJSON_GetObjectItem(j, "values"), "linkQuality", d->lqi);
    sse("zb_state", j);
}
// extra: optional JSON fields of the event object (NULL = none)
static void sse_event_x(const char *ev, uint64_t ieee, const char *extra)
{
    if (!zb_sse_send)
        return;
    cJSON *j = extra ? cJSON_Parse(extra) : NULL;
    if (extra && !j)
        return;
    if (!j)
        j = cJSON_CreateObject();
    char s[ZB_GROUP_ID_STR_MAX];
    zb_group_id_str(ieee, s);
    cJSON_AddStringToObject(j, "event", ev);
    cJSON_AddStringToObject(j, "ieee", s);
    sse("zb_event", j);
}
static void sse_event(const char *ev, uint64_t ieee) { sse_event_x(ev, ieee, NULL); }

// ---------------------------------------------------------------- library
static struct { uint32_t hash; esp_err_t res; } s_lib_last[8]; // for the debug lookup
static unsigned s_lib_last_i;

static void lib_done(uint32_t hash, esp_err_t res, const zb_desc_t *d, void *ctx)
{
    (void)d;
    (void)ctx;
    s_lib_last[s_lib_last_i++ % 8].hash = hash;
    s_lib_last[(s_lib_last_i - 1) % 8].res = res;
    uint16_t r = res == ESP_OK ? 1 : res == ESP_ERR_NOT_FOUND ? 2 : (res == ESP_ERR_INVALID_STATE || res == ESP_ERR_NOT_SUPPORTED || res == ESP_ERR_INVALID_RESPONSE) ? 3 : res == ESP_ERR_NO_MEM ? 4 : 0;
    uint8_t b[4] = {hash, hash >> 8, hash >> 16, hash >> 24};
    zb_cmd_post(ZB_CMD_LIB_DONE, 0, r, b, 4);
}

// debug lookup (GET /api/zigbee/lib): no device needed, same chain as an interview
cJSON *zb_glue_lib_lookup(const char *manuf, const char *model)
{
    if (strlen(manuf) > ZB_LIB_MANUF_MAX || strlen(model) > ZB_LIB_MODEL_MAX)
        return NULL;
    uint32_t h = zb_lib_hash(manuf, model);
    char hs[9];
    zb_lib_hash_str(h, hs);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "hash", hs);
    const zb_desc_t *d = zb_lib_get(h);
    if (d) {
        cJSON_AddStringToObject(j, "state", "ok");
        cJSON_AddStringToObject(j, "text", d->text);
        cJSON_AddStringToObject(j, "vendor", d->vendor);
        cJSON_AddStringToObject(j, "manuf", d->manuf);
        cJSON_AddStringToObject(j, "model", d->model);
        cJSON_AddNumberToObject(j, "props", d->n_prop);
        zb_lib_release(d);
    } else {
        esp_err_t last = ESP_OK;
        for (int i = 0; i < 8; i++)
            if (s_lib_last[i].hash == h)
                last = s_lib_last[i].res;
        if (last != ESP_OK) { // answered: report once, the next call asks again
            cJSON_AddStringToObject(j, "state", last == ESP_ERR_NOT_FOUND ? "missing" : last == ESP_ERR_NO_MEM ? "nomem" : esp_err_to_name(last));
            for (int i = 0; i < 8; i++)
                if (s_lib_last[i].hash == h)
                    s_lib_last[i].hash = 0;
        } else
            cJSON_AddStringToObject(j, "state", zb_lib_request(h, manuf, model) == ESP_OK ? "pending" : "busy");
    }
    zb_lib_stat_t st;
    zb_lib_status(&st);
    cJSON_AddNumberToObject(j, "reqs", st.reqs);
    cJSON_AddNumberToObject(j, "cached", st.cached);
    cJSON_AddNumberToObject(j, "neg", st.neg);
    cJSON_AddNumberToObject(j, "schema", st.schema);
    cJSON_AddNumberToObject(j, "cond", st.cond);
    return j;
}

// names of list (prop or act) for one endpoint, NULL-terminated; NULL when no description (generic)
static const char *const *names_for(const zb_device_t *d, uint8_t ep, bool act, const char **buf, int cap)
{
    const zb_desc_t *ds = (const zb_desc_t *)d->desc;
    if (!ds)
        return NULL;
    int kind = act ? ZB_ACT : ZB_PROP, k = 0;
    for (uint16_t i = 0; i < zb_desc_n(ds, kind) && k < cap - 1; i++) {
        zb_lib_ref_t r = zb_desc_ref(ds, kind, i);
        bool use = !ep || r.ep == ep || !r.ep;
        for (int q = 0; !ep && use && q < k; q++) // every endpoint: each name once (a description stores a string once)
            use = buf[q] != r.name;
        if (use)
            buf[k++] = r.name;
    }
    buf[k] = NULL;
    return buf;
}

static int tx(const zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    if (zb_is_group(d->ieee)) // homed multicastRequest(id, groupId, src ep 1, dst ep 0xFF, cluster, payload)
        return zb_core_send_group(zb_group_of(d->ieee), 1, cluster, zcl, len) == ESP_OK ? 0 : -1;
    return zb_core_send_zcl(d, ep, cluster, zcl, len) == ESP_OK ? 0 : -1;
}

// homed ZigBee::groupAction: the action builds one frame from the key/value (no device options, like homed), sent
// once to the group. The group device carries the common exposes/actions of the members, so zb_handlers_set() with the
// group device = intersection of what the members accept. Returns the number of commands (<0 = nothing applicable).
int zb_glue_group_set(uint16_t id, const cJSON *values)
{
    const zb_device_t *g = zb_group_dev(zb_group_ieee(id));
    if (!g || !cJSON_IsObject(values))
        return -1;
    s_pend.ieee = 0;
    cJSON *v = cJSON_Duplicate(values, true);
    if (!v)
        return -1;
    const char *buf[ZB_LIB_MAX_REF + 1];
    int n = zb_handlers_set((zb_device_t *)g, 0, v, names_for(g, 0, true, buf, ZB_LIB_MAX_REF + 1));
    ZB_LOGI(TAG, "%s set: %d command(s) to group %u", g->name, n, id);
    cJSON_Delete(v);
    return n;
}

void zb_hook_device_event(const zb_device_t *cd, const char *event);
// ---------------------------------------------------------------- homed polls: read attributes on setup and every pollInterval
static void poll_ep(zb_device_t *d, uint8_t ep) // ep 0 = every endpoint (homed setupEndpoint emits pollRequest for all polls)
{
    const zb_desc_t *ds = (const zb_desc_t *)d->desc;
    for (uint16_t i = 0; ds && i < ds->n_poll; i++) {
        zb_lib_poll_t q = zb_desc_poll(ds, i);
        if (ep && q.ep != ep)
            continue;
        uint8_t z[8];
        size_t n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, &q.a, 1);
        esp_err_t e = zb_core_send_zcl(d, q.ep, q.c, z, n);
        ZB_LOGD(TAG, "%s poll ep %u %04x/%04x: %s", d->name, q.ep, q.c, q.a, esp_err_to_name(e));
    }
    for (int k = 0; k < d->n_ep; k++)
        if (!ep || d->ep[k].ep == ep)
            d->ep[k].poll_ms = zb_ms();
}

static void poll_tick(uint32_t now, zb_device_t *d)
{
    const zb_desc_t *ds = (const zb_desc_t *)d->desc;
    if (!ds || !ds->n_poll || !d->bound || d->bind_due || !d->active || d->offline)
        return;
    for (int k = 0; k < d->n_ep; k++) {
        uint32_t iv = zb_poll_interval_ms(d->options, ds, d->ep[k].ep);
        if (zb_poll_due(now, d->ep[k].poll_ms, iv))
            poll_ep(d, d->ep[k].ep);
    }
}

// ---------------------------------------------------------------- homed ZigBee::interviewQuirks (after bindings/reportings)
static bool quirk_opt(const zb_device_t *d, const char *key) { return zb_handlers_opt_true(d, key); }
static void quirk_send(zb_device_t *d, uint16_t cluster, const uint8_t *z, size_t n, const char *what)
{
    esp_err_t e = zb_core_send_zcl(d, 0x01, cluster, z, n);
    ZB_LOGI(TAG, "%s %s: %s", d->name, what, esp_err_to_name(e));
}
static void interview_quirks(zb_device_t *d, uint64_t coord_ieee)
{
    uint8_t z[40], b[32];
    size_t n;
    if (quirk_opt(d, "ikeaCover") && zb_fw_version_cmp(d->fw, "24.0.0") >= 0) { // poll control check-in interval 172800 qs (12 h)
        const uint8_t v[4] = {0x00, 0xA3, 0x02, 0x00};
        n = zclf_build_write(z, sizeof(z), zb_core_tsn(), 0, 0x0000, 0x23, v, 4);
        quirk_send(d, 0x0020, z, n, "polling configuration request");
    }
    if (quirk_opt(d, "ikeaRemote")) { // old IKEA remotes only work bound to their group 0x0385
        uint16_t len = zb_fw_version_cmp(d->fw, "2.4.0") < 0 ? zdo_build_bind_group(b, d->ieee, 0x01, 0x0006, 0x0385)
                                                             : zdo_build_bind(b, d->ieee, 0x01, 0x0006, coord_ieee, 1);
        esp_err_t e = zb_core_adapter()->send_zdo(d->nwk, 0x0021, b, len);
        ZB_LOGI(TAG, "%s IKEA remote binding: %s", d->name, esp_err_to_name(e));
    }
    if (!strcmp(d->model, "lumi.switch.n3acn3")) {
        const uint8_t v = 0x01;
        n = zclf_build_write(z, sizeof(z), zb_core_tsn(), 0x115F, 0x0200, 0x20, &v, 1);
        quirk_send(d, 0xFCC0, z, n, "magic request");
    }
    if (quirk_opt(d, "tuyaMagic")) { // Tuya: read of these Basic attributes in one request unlocks the reports
        static const uint16_t ids[] = {0x0004, 0x0000, 0x0001, 0x0005, 0x0007, 0xFFFE};
        n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, ids, 6);
        quirk_send(d, 0x0000, z, n, "magic request");
    }
    if (quirk_opt(d, "tuyaDataQuery")) {
        const uint8_t q[3] = {0x01, zb_core_tsn(), 0x03}; // cluster specific, Tuya data query
        quirk_send(d, 0xEF00, q, 3, "data query request");
    }
    if (!strcmp(d->manuf, "_TZ3000_xwh1e22x")) { // scene switch: groups 1001..1008 for buttons 1..8
        uint8_t *p = z;
        *p++ = 0x11; *p++ = zb_core_tsn(); *p++ = 0xF0; *p++ = 0x08; // cluster specific, no default response
        for (uint8_t i = 0; i < 8; i++) {
            uint16_t g = 1001 + i;
            *p++ = g & 0xFF; *p++ = g >> 8; *p++ = i + 1;
        }
        quirk_send(d, 0x0004, z, p - z, "groups setup request");
    }
}

// ---------------------------------------------------------------- bind + configure reporting from the description
void zb_diag_read_attrs(zb_device_t *d, uint8_t only_ep, uint16_t only_cl);
static void bind_report(zb_device_t *d)
{
    zb_diag_read_attrs(d, 0, 0); // homed reads the property attributes after the interview; also shows per-attribute status
    const zb_desc_t *ds = (const zb_desc_t *)d->desc;
    zb_adapter_info_t in;
    const zb_adapter_ops_t *a = zb_core_adapter();
    if (a->get_info(&in) != ESP_OK)
        return;
    uint8_t b[32];
    if (!ds) { // generic mode = homed recognizeDevice: bindings + reportings of the shared generic table
        read_scaling(d);
        for (int k = 0; k < d->n_ep; k++)
            for (int j = 0; d->ep[k].in && j < d->ep[k].n_in && d->ep[k].profile == 0x0104; j++) {
                uint16_t c = d->ep[k].in[j];
                const zb_generic_t *g = zb_generic_find(d, c);
                if (!g)
                    continue;
                if (g->bind) {
                    uint16_t n = zdo_build_bind(b, d->ieee, d->ep[k].ep, c, in.ieee, 1);
                    esp_err_t e = a->send_zdo(d->nwk, 0x0021, b, n);
                    ZB_LOGI(TAG, "%s generic bind ep %u cluster %04x: %s", d->name, d->ep[k].ep, c, esp_err_to_name(e));
                }
                for (int r = 0; r < g->n_rep; r++) {
                    const zb_generic_rep_t *x = &g->rep[r];
                    uint8_t z[24], *p = z;
                    *p++ = 0x00; *p++ = zb_core_tsn(); *p++ = 0x06; // configure reporting
                    *p++ = 0x00; *p++ = x->attr; *p++ = x->attr >> 8; *p++ = x->type;
                    *p++ = x->min; *p++ = x->min >> 8; *p++ = x->max; *p++ = x->max >> 8;
                    int vs = zclf_value_size(x->type, NULL, 8);
                    if (vs > 0 && vs <= 8) // analog types carry a reportable change
                        for (int q = 0; q < vs; q++)
                            *p++ = (uint8_t)(x->change >> (8 * (q < 4 ? q : 3)));
                    esp_err_t e = zb_core_send_zcl(d, d->ep[k].ep, c, z, p - z);
                    ZB_LOGI(TAG, "%s generic report ep %u %04x/%04x: %s", d->name, d->ep[k].ep, c, x->attr, esp_err_to_name(e));
                }
            }
        for (int k = 0; k < d->n_ep; k++)
            for (int j = 0; d->ep[k].in && j < d->ep[k].n_in; j++)
                if (d->ep[k].in[j] == 0x0300 && d->ep[k].profile == 0x0104 && zb_generic_find(d, 0x0300))
                    color_caps_read(d, d->ep[k].ep); // mains only (zb_generic_find), as homed
        interview_quirks(d, in.ieee); // homed: configureDevice, then interviewQuirks
        return;
    }
    for (uint16_t i = 0; i < ds->n_bind; i++) {
        zb_lib_bind_t x = zb_desc_bind(ds, i);
        uint16_t n = zdo_build_bind(b, d->ieee, x.ep, x.c, in.ieee, 1);
        esp_err_t e = a->send_zdo(d->nwk, 0x0021, b, n);
        ZB_LOGI(TAG, "%s bind ep %u cluster %04x: %s", d->name, x.ep, x.c, esp_err_to_name(e));
    }
    for (uint16_t i = 0; i < ds->n_rep; i++) {
        zb_lib_rep_t x = zb_desc_rep(ds, i), *r = &x;
        uint8_t z[24], *p = z;
        *p++ = 0x00; *p++ = zb_core_tsn(); *p++ = 0x06; // configure reporting
        *p++ = 0x00; *p++ = r->a; *p++ = r->a >> 8; *p++ = r->t;
        *p++ = r->min; *p++ = r->min >> 8; *p++ = r->max; *p++ = r->max >> 8;
        int vs = zclf_value_size(r->t, NULL, 8);
        if (vs > 0 && vs <= 8) { // analog types carry a reportable change
            for (int k = 0; k < vs; k++)
                *p++ = (uint8_t)(((uint32_t)r->ch) >> (8 * (k < 4 ? k : 3)));
        }
        esp_err_t e = zb_core_send_zcl(d, r->ep, r->c, z, p - z);
        ZB_LOGI(TAG, "%s report ep %u %04x/%04x min %u max %u: %s", d->name, r->ep, r->c, r->a, r->min, r->max, esp_err_to_name(e));
    }
    interview_quirks(d, in.ieee);
    poll_ep(d, 0);
}

// Start with many devices: everything for all of them at once (reads, bindings, reportings; 20-40 frames each) flooded the
// radio, and the devices may not even exist any more. So a mains device first gets a probe (a read of its state), one device
// per PROBE_GAP_MS; only an answer (zb_hook_aps_rx) brings the configuration, one mains device per BIND_GAP_MS. The only
// "queue" is a flag in the device record. A silent device is probed PROBE_ROUNDS times, later its first message does it.
#ifndef PROBE_GAP_MS // host test: shorter
#define PROBE_GAP_MS 500u
#define PROBE_ROUND_MS 30000u // from the end of a round to the next one
#define PROBE_ROUNDS 3
#define BIND_GAP_MS 1000u
#endif
static struct { int next, rounds; uint32_t due, bind_last; } s_boot;

static void probe_start(void) // network (re)started
{
    s_boot.next = 0;
    s_boot.rounds = PROBE_ROUNDS;
    s_boot.due = zb_ms();
}

static void probe(zb_device_t *d) // On/Off of every endpoint, so that the state is complete after a reboot; else Basic
{
    const uint16_t id = 0x0000;
    int sent = 0;
    for (int pass = 0; pass < 2 && !sent; pass++)
        for (int k = 0; k < d->n_ep; k++)
            for (int j = 0; j < d->ep[k].n_in; j++)
                if (d->ep[k].in[j] == (pass ? 0x0000 : 0x0006) && (!pass || !sent)) {
                    uint8_t z[8];
                    size_t n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, &id, 1);
                    zb_core_send_zcl(d, d->ep[k].ep, d->ep[k].in[j], z, n);
                    sent++;
                }
}

// A sleepy device listens only now, right after its message: at once. Mains devices wait for their turn.
static void bind_request(zb_device_t *d)
{
    d->bound = true;
    d->bind_due = d->rx_on_idle;
    if (!d->bind_due)
        bind_report(d);
}

static void boot_tick(uint32_t now) // every tick, core task
{
    if (now - s_boot.bind_last >= BIND_GAP_MS)
        for (int i = 0; i < zb_dev_count(); i++) {
            zb_device_t *d = zb_dev_at(i);
            if (!d->bind_due || d->removed)
                continue;
            d->bind_due = false;
            s_boot.bind_last = now;
            bind_report(d);
            break;
        }
    if (!s_boot.rounds || (int32_t)(now - s_boot.due) < 0)
        return;
    while (s_boot.next < zb_dev_count()) {
        zb_device_t *d = zb_dev_at(s_boot.next++);
        if (d->bound || d->removed || d->interview != ZB_IV_DONE || !d->rx_on_idle)
            continue;
        probe(d);
        s_boot.due = now + PROBE_GAP_MS;
        return;
    }
    s_boot.next = 0;
    s_boot.rounds--;
    s_boot.due = now + PROBE_ROUND_MS;
}

// ---------------------------------------------------------------- generic mode: scaling from the device
// 0x0B04 0x0600..0x0605 (AC voltage/current/power multiplier, divisor), 0x0702 0x0301/0x0302 (multiplier, divisor)
static void read_scaling(zb_device_t *d)
{
    for (int k = 0; k < d->n_ep; k++)
        for (int j = 0; j < d->ep[k].n_in; j++) {
            uint16_t c = d->ep[k].in[j];
            static const uint16_t el[] = {0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605}, me[] = {0x0301, 0x0302},
                                  dc[] = {0x0200, 0x0201, 0x0202, 0x0203, 0x0204, 0x0205};
            if (c != 0x0B04 && c != 0x0702)
                continue;
            uint8_t z[24];
            size_t n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, c == 0x0B04 ? el : me, c == 0x0B04 ? 6 : 2);
            zb_core_send_zcl(d, d->ep[k].ep, c, z, n);
            if (c == 0x0B04) { // DC multipliers/divisors (0x0100 dcVoltage, 0x0103 dcCurrent, 0x0106 dcPower)
                n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, dc, 6);
                zb_core_send_zcl(d, d->ep[k].ep, c, z, n);
            }
        }
}

// 0..5 AC (0x0600..0x0605), 6..7 metering (0x0301, 0x0302), 8..13 DC (0x0200..0x0205)
typedef struct { int64_t v[14]; bool have[14]; } scal_t;
static void scal_cb(const zcl_attr_t *a, void *arg)
{
    scal_t *s = arg;
    int64_t v;
    int i = a->id >= 0x0600 && a->id <= 0x0605 ? a->id - 0x0600 : a->id == 0x0301 ? 6 : a->id == 0x0302 ? 7
          : a->id >= 0x0200 && a->id <= 0x0205 ? 8 + a->id - 0x0200 : -1;
    if (i >= 0 && !a->status && zcl_attr_int(a, &v) && v > 0) {
        s->v[i] = v;
        s->have[i] = true;
    }
}

static bool opt_div(zb_device_t *d, const char *k, scal_t *s, int mul, int div)
{
    if (!s->have[div] && !s->have[mul])
        return false;
    double f = (double)(s->have[div] ? s->v[div] : 1) / (double)(s->have[mul] ? s->v[mul] : 1);
    if (!d->options)
        d->options = cJSON_CreateObject();
    cJSON_DeleteItemFromObject(d->options, k);
    cJSON_AddNumberToObject(d->options, k, f);
    ZB_LOGI(TAG, "%s: generic %s = %g", d->name, k, f);
    return true;
}

// The DC divider of a device that has only the AC scaling: the same factor (homed sets ac*Divider and dc*Divider always
// together). Without it a device reporting both 0x0505 and 0x0100 (ZigUSB C6) showed 5.16 V and at once 516 V: the same
// "voltage" key, written scaled from 0x0505 and raw from 0x0100.
static void dc_like_ac(zb_device_t *d, const char *dc, const char *ac)
{
    const cJSON *a = d->options ? cJSON_GetObjectItemCaseSensitive(d->options, ac) : NULL;
    if (!cJSON_IsNumber(a) || cJSON_GetObjectItemCaseSensitive(d->options, dc))
        return;
    cJSON_AddNumberToObject(d->options, dc, a->valuedouble);
    ZB_LOGI(TAG, "%s: generic %s = %g (as %s)", d->name, dc, a->valuedouble, ac);
}

// generic light (homed InterviewStatus::ColorCapabilities + recognizeDevice CLUSTER_COLOR_CONTROL):
// capabilities bit 0 hue/saturation, 3 xy, 4 color temperature -> reportings colorHS/colorXY/colorTemperature (0..600 s)
static void color_report(zb_device_t *d, uint8_t ep, uint16_t caps)
{
    static const struct { uint16_t mask, a; uint8_t t; } r[] = {
        {0x0001, 0x0000, 0x20}, {0x0001, 0x0001, 0x20}, {0x0008, 0x0003, 0x21}, {0x0008, 0x0004, 0x21}, {0x0010, 0x0007, 0x21}};
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) {
        if (!(caps & r[i].mask) || (r[i].mask == 0x0001 && (caps & 0x0008))) // xy wins over hs (homed)
            continue;
        uint8_t z[16], *p = z;
        *p++ = 0x00; *p++ = zb_core_tsn(); *p++ = 0x06; *p++ = 0x00; *p++ = r[i].a; *p++ = r[i].a >> 8; *p++ = r[i].t;
        *p++ = 0; *p++ = 0; *p++ = 600 & 0xFF; *p++ = 600 >> 8;
        int vs = zclf_value_size(r[i].t, NULL, 8);
        for (int k = 0; k < vs && vs <= 8; k++)
            *p++ = k ? 0 : 1; // reportable change 1 (homed default)
        esp_err_t e = zb_core_send_zcl(d, ep, 0x0300, z, p - z);
        ZB_LOGI(TAG, "%s generic report ep %u 0300/%04x: %s", d->name, ep, r[i].a, esp_err_to_name(e));
    }
}

static void color_caps_read(zb_device_t *d, uint8_t ep)
{
    char k[32];
    snprintf(k, sizeof(k), ZB_COLOR_CAPS_KEY, ep);
    if (d->options && cJSON_GetObjectItemCaseSensitive(d->options, k)) {
        color_report(d, ep, zb_generic_color_caps(d, ep));
        return;
    }
    uint8_t z[8];
    uint16_t id = 0x400A;
    size_t n = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, &id, 1);
    esp_err_t e = zb_core_send_zcl(d, ep, 0x0300, z, n);
    ZB_LOGI(TAG, "%s: read color capabilities ep %u: %s", d->name, ep, esp_err_to_name(e));
}

static void color_cb(const zcl_attr_t *a, void *arg)
{
    int64_t v;
    if (a->id == 0x400A && !a->status && zcl_attr_int(a, &v))
        *(int32_t *)arg = (int32_t)v;
}

static bool on_color_caps(zb_device_t *d, const zb_evt_t *e)
{
    zcl_hdr_t h;
    if (d->desc || e->cluster != 0x0300 || !zcl_parse_hdr(e->data, e->len, &h) || (h.fc & ZCL_FC_CLUSTER) || h.cmd != ZCL_CMD_READ_ATTR_RSP)
        return false;
    int32_t caps = -1;
    zcl_parse_attrs(h.cmd, e->data + h.hdr_len, e->len - h.hdr_len, color_cb, &caps);
    if (caps < 0)
        return false;
    char k[32];
    snprintf(k, sizeof(k), ZB_COLOR_CAPS_KEY, e->src_ep);
    if (!d->options)
        d->options = cJSON_CreateObject();
    cJSON_DeleteItemFromObject(d->options, k);
    cJSON_AddNumberToObject(d->options, k, caps);
    ZB_LOGI(TAG, "%s: color capabilities ep %u = 0x%04lx", d->name, e->src_ep, (unsigned long)caps);
    zb_core_save(d);
    color_report(d, e->src_ep, zb_generic_color_caps(d, e->src_ep));
    zb_hook_device_event(d, "updated"); // exposes / discovery depend on it
    return true;
}

static bool on_scaling(zb_device_t *d, const zb_evt_t *e)
{
    zcl_hdr_t h;
    if (d->desc || (e->cluster != 0x0B04 && e->cluster != 0x0702) || !zcl_parse_hdr(e->data, e->len, &h) || (h.fc & ZCL_FC_CLUSTER) ||
        h.cmd != ZCL_CMD_READ_ATTR_RSP)
        return false;
    scal_t s = {0};
    zcl_parse_attrs(h.cmd, e->data + h.hdr_len, e->len - h.hdr_len, scal_cb, &s);
    int got = 0;
    for (int i = 0; i < 14; i++)
        got += s.have[i];
    if (!got)
        return false;
    if (e->cluster == 0x0B04) {
        opt_div(d, "acVoltageDivider", &s, 0, 1);
        opt_div(d, "acCurrentDivider", &s, 2, 3);
        opt_div(d, "acPowerDivider", &s, 4, 5);
        opt_div(d, "dcVoltageDivider", &s, 8, 9);
        opt_div(d, "dcCurrentDivider", &s, 10, 11);
        opt_div(d, "dcPowerDivider", &s, 12, 13);
        dc_like_ac(d, "dcVoltageDivider", "acVoltageDivider"); // no-op once the device answered its own DC scaling
        dc_like_ac(d, "dcCurrentDivider", "acCurrentDivider");
        dc_like_ac(d, "dcPowerDivider", "acPowerDivider");
    } else
        opt_div(d, "energyDivider", &s, 6, 7);
    zb_core_save(d);
    return true;
}

// ---------------------------------------------------------------- hooks from the core
void zb_hook_aps_rx(zb_device_t *d, const zb_evt_t *e)
{
    if (e->profile != 0x0104 && e->profile != 0xC05E)
        return;
    if (!d->bound && (d->lib_state == ZB_LIB_OK || d->lib_state == ZB_LIB_GENERIC || d->lib_state == ZB_LIB_MISSING || d->lib_state == ZB_LIB_NOMEM) && d->interview == ZB_IV_DONE) {
        bind_request(d); // first message after boot/library: (re)apply bindings + reporting
    }
    const char *buf[ZB_LIB_MAX_REF + 1];
    const char *const *props = names_for(d, e->src_ep, false, buf, ZB_LIB_MAX_REF + 1);
    if (zb_diag_on_zcl(d, e) || on_scaling(d, e) || on_color_caps(d, e))
        return;
    zcl_hdr_t h;
    if (zcl_parse_hdr(e->data, e->len, &h) && !(h.fc & (ZCL_FC_CLUSTER | ZCL_FC_DIR_SRV2CLI)) && h.cmd == ZCL_CMD_READ_ATTR) {
        time_t now = time(NULL); // homed answers read requests of devices (Time cluster: clocks, thermostats)
        struct tm g;
        gmtime_r(&now, &g);
        g.tm_isdst = -1;
        int32_t tz = (int32_t)(now - mktime(&g));
        uint8_t z[80];
        size_t n = zclf_build_time_rsp(z, sizeof(z), h.tsn, h.manuf, e->data + h.hdr_len, e->len - h.hdr_len, (int64_t)now, tz,
                                       zb_handlers_opt_true(d, "utcTime"));
        esp_err_t er = zb_core_send_zcl(d, e->src_ep, e->cluster, z, n);
        ZB_LOGI(TAG, "%s read request %04x answered: %s", d->name, e->cluster, esp_err_to_name(er));
        return;
    }
    if (zcl_parse_hdr(e->data, e->len, &h) && !(h.fc & ZCL_FC_CLUSTER) && h.cmd == 0x07)
        ZB_LOGI(TAG, "%s cluster %04x configure reporting rsp: 0x%02x%s", d->name, e->cluster, e->len > h.hdr_len ? e->data[h.hdr_len] : 0,
                e->len > h.hdr_len + 1 ? " (per attribute)" : "");
    int n = zb_handlers_rx(d, e->src_ep, e->cluster, e->data, e->len, props);
    if (n > 0) {
        d->st_dirty = true;
        zb_group_on_state(d); // the groups of this endpoint show the last report
        if (s_pend.ieee == d->ieee) {
            s_pend.ieee = 0; // the device answered the set
            set_result(d->ieee, s_pend.ep, s_pend.json, 0);
        }
        sse_state(d); // before publish: MQTT removes event keys
        zb_mqtt_publish_device(d, false);
    }
}

void zb_hook_device_event(const zb_device_t *cd, const char *event)
{
    zb_device_t *d = (zb_device_t *)cd;
    if (!strcmp(event, "groupState")) { // MQTT is already published by groups.c; SSE = zb_state of the group device
        sse_state(d);
        return;
    }
    if (!strcmp(event, "groupRequest")) {
        uint16_t group;
        uint8_t status;
        char x[80];
        bool ok = zb_group_last(NULL, &group, &status);
        snprintf(x, sizeof(x), "\"groupId\":%u,\"success\":%s,\"status\":%u", group, ok ? "true" : "false", status);
        sse_event_x(event, d->ieee, x);
        zb_mqtt_publish_event(event, d->ieee, x);
        return;
    }
    if (!strcmp(event, "interviewFinished") || !strcmp(event, "library") || !strcmp(event, "joined") || !strcmp(event, "left"))
        zb_group_devices_changed(); // exposes / members of the groups
    if (strcmp(event, "updated") && strcmp(event, "library"))
        sse_event(event, d->ieee);
    if (strcmp(event, "left") && zb_sse_send) {
        cJSON *j = zb_dev_json(d, false);
        if (j && d->offline)
            cJSON_ReplaceItemInObject(j, "active", cJSON_CreateFalse());
        sse("zb_device", j);
    }
    if (!strcmp(event, "left")) {
        zb_diag_forget(d);
        zb_mqtt_publish_event(event, d->ieee, NULL);
        zb_mqtt_remove(d->ieee); // also clears the HA discovery configs
        return;
    }
    if (zb_disc_publish && (!strcmp(event, "interviewFinished") || !strcmp(event, "library") || !strcmp(event, "updated")))
        zb_disc_publish(d); // interview done, description changed or renamed: HA configs (deduplicated inside)
    if (!strcmp(event, "joined") || !strcmp(event, "interviewFinished") || !strcmp(event, "interviewFailed") || !strcmp(event, "limitReached"))
        zb_mqtt_publish_event(event, d->ieee, NULL);
    if (!strcmp(event, "interviewFinished") || !strcmp(event, "joined")) {
        zb_mqtt_publish_avail(d->ieee, true);
        zb_mqtt_publish_device(d, true);
    }
    if (!strcmp(event, "updated") && d->active && !d->offline)
        zb_mqtt_publish_avail(d->ieee, true);
    if (!strcmp(event, "interviewFinished"))
        keep_hashes();
    if (!strcmp(event, "interviewFinished"))
        d->bound = d->bind_due = false; // (re)interview: bindings/reporting again once the library answered
    if (!strcmp(event, "interviewFinished") && !zb_ps_battery(d->power_source))
        zb_group_restore(d->ieee); // homed configureDevice: groups of a mains device, 10 s later
    if (!strcmp(event, "library")) {
        if (d->lib_state == ZB_LIB_MISSING)
            zb_mqtt_publish_event("libraryMissing", d->ieee, NULL);
        if (d->lib_state != ZB_LIB_PENDING && d->interview == ZB_IV_DONE && d->active && !d->bound) {
            bind_request(d); // network is up: the device is active only after we heard it
        }
        ZB_LOGI(TAG, "%s: library %s", d->name, d->lib_state == ZB_LIB_OK ? "ok" : d->lib_state == ZB_LIB_MISSING ? "missing" : "generic");
    }
}

void zb_hook_status(void)
{
    zb_mqtt_publish_status();
    if (zb_sse_send) {
        sse("zb_status", xzg_zigbee_status_json());
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "permitJoin", zb_core_permit_left());
        sse("zb_permit", p);
    }
    cJSON *st = xzg_zigbee_status_json();
    const cJSON *v = cJSON_GetObjectItem(st, "state");
    bool up = cJSON_IsString(v) && !strcmp(v->valuestring, "up");
    cJSON_Delete(st);
    if (!up)
        return;
    probe_start();
}

static bool defer_set(const zb_device_t *d, uint8_t ep, const char *json)
{
    if (strlen(json) >= sizeof(s_defer[0].json))
        return false;
    int k = 0;
    for (int i = 0; i < DEFER_N; i++) { // the same device and endpoint: the newer command wins; else a free/the oldest slot
        if (s_defer[i].ieee == d->ieee && s_defer[i].ep == ep) { k = i; break; }
        if (!s_defer[i].ieee || (s_defer[k].ieee && (int32_t)(s_defer[i].ms - s_defer[k].ms) < 0))
            k = i;
    }
    s_defer[k].ieee = d->ieee;
    s_defer[k].ep = ep;
    s_defer[k].ms = zb_ms();
    strcpy(s_defer[k].json, json);
    return true;
}

static void defer_tick(uint32_t now)
{
    for (int i = 0; i < DEFER_N; i++) {
        if (!s_defer[i].ieee)
            continue;
        zb_device_t *d = zb_dev_find(s_defer[i].ieee);
        bool old = now - s_defer[i].ms > DEFER_MS;
        if (!d || d->removed || d->interview == ZB_IV_FAILED || old) {
            ZB_LOGW(TAG, "%016llx: deferred set %s dropped (%s)", (unsigned long long)s_defer[i].ieee, s_defer[i].json,
                    !d || d->removed ? "gone" : old ? "interview too long" : "interview failed");
            s_defer[i].ieee = 0;
            continue;
        }
        if (set_busy(d))
            continue;
        char j[sizeof(s_defer[i].json)];
        uint8_t ep = s_defer[i].ep;
        strcpy(j, s_defer[i].json);
        s_defer[i].ieee = 0;
        ZB_LOGI(TAG, "%s: interview finished, sending deferred set %s", d->name, j);
        zb_glue_set(d, ep, j);
    }
}

void zb_glue_set(zb_device_t *d, uint8_t ep, const char *json)
{
    if (set_busy(d)) {
        bool ok = defer_set(d, ep, json);
        ZB_LOGW(TAG, "%s set %s during the interview (%s): %s", d->name, json, zb_iv_name(d->interview), ok ? "deferred" : "dropped (too long)");
        return;
    }
    if (strlen(json) < sizeof(s_pend.json)) { // resent once when the device does not report back (lost first frame after boot)
        s_pend.ieee = d->ieee;
        s_pend.ep = ep;
        s_pend.due = zb_ms() + 3000;
        s_pend.tries = 0;
        strcpy(s_pend.json, json);
    }
    cJSON *v = cJSON_Parse(json);
    if (!v)
        return;
    const char *buf[ZB_LIB_MAX_REF + 1];
    const char *const *acts = names_for(d, ep, true, buf, ZB_LIB_MAX_REF + 1);
    int n = zb_handlers_set(d, ep, v, acts);
    ZB_LOGI(TAG, "%s set %s: %d command(s)", d->name, json, n);
    cJSON_Delete(v);
}

static void keep_hashes(void)
{
    uint32_t *h = zb_malloc(ZB_LIB_KEEP_MAX * sizeof(*h));
    size_t n = 0;
    if (!h) // the previous list stays
        return;
    for (int i = 0; i < zb_dev_count() && n < ZB_LIB_KEEP_MAX; i++)
        if (zb_dev_at(i)->lib_hash)
            h[n++] = zb_dev_at(i)->lib_hash;
    zb_lib_keep(h, n);
    zb_free(h);
}

#define STATE_SAVE_MS 60000u

void zb_diag_cmd(const cJSON *j);
// User device options (homed options.json: user options win over the description). {"op":"options","ieee":..,
// "options":{"key":value,"gone":null}} merges into d->options (null deletes) and persists it in devdb.
static void set_options(const cJSON *j)
{
    uint64_t ieee = 0;
    const char *is = cJSON_GetStringValue(cJSON_GetObjectItem(j, "ieee"));
    const cJSON *o = cJSON_GetObjectItem(j, "options"), *it;
    zb_device_t *d = is && zb_ieee_parse(is, &ieee) ? zb_dev_find(ieee) : NULL;
    if (!d || !cJSON_IsObject(o))
        return;
    if (!d->options)
        d->options = cJSON_CreateObject();
    cJSON_ArrayForEach(it, o) {
        cJSON_DeleteItemFromObjectCaseSensitive(d->options, it->string);
        if (!cJSON_IsNull(it))
            cJSON_AddItemToObject(d->options, it->string, cJSON_Duplicate(it, 1));
    }
    ZB_LOGI(TAG, "%s: options updated", d->name);
    zb_trace_ev("%s %04x options updated", d->name, d->nwk);
    zb_core_save(d);
    zb_handlers_reset_forget(d->ieee); // new timeouts apply from now on
    zb_handlers_reset_restore(d);
    zb_core_notify(d, "updated");
}

void zb_glue_cmd(const char *json)
{
    cJSON *j = cJSON_Parse(json);
    const char *op = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "op")) : NULL;
    if (op && !strcmp(op, "options"))
        set_options(j);
    else if (op && !strcmp(op, "group"))
        zb_group_cmd_core(j);
    else if (j)
        zb_diag_cmd(j);
    cJSON_Delete(j);
}

static void lib_watch(void) // every tick, core task
{
    static uint32_t gen, was;
    zb_lib_stat_t st;
    zb_lib_status(&st);
    uint32_t g = zb_lib_gen(), v = (uint32_t)st.cond << 16 | (st.fails > 0xffff ? 0xffff : st.fails);
    if (g != gen) { // new library URL, or the library answers again
        gen = g;
        for (int i = 0; i < zb_dev_count(); i++) {
            zb_device_t *d = zb_dev_at(i);
            if (!d->desc && (d->lib_state == ZB_LIB_MISSING || d->lib_state == ZB_LIB_GENERIC || d->lib_state == ZB_LIB_NOMEM))
                d->lib_state = ZB_LIB_NONE; // requested again by the tick
        }
    }
    if (v != was) {
        was = v;
        zb_mqtt_publish_status();
        if (zb_sse_send)
            sse("zb_status", xzg_zigbee_status_json());
    }
}

void zb_glue_tick(void) // 100 ms, core task
{
    zb_lib_tick();
    lib_watch();
    boot_tick(zb_ms());
    defer_tick(zb_ms());
    zb_mqtt_tick();
    zb_diag_tick();
    if (zb_disc_tick)
        zb_disc_tick(); // HA discovery queue: 5 configs per second
    uint32_t now = zb_ms();
    rst_tick(now);
    if (s_pend.ieee && (int32_t)(now - s_pend.due) >= 0) {
        zb_device_t *d = zb_dev_find(s_pend.ieee);
        if (d && s_pend.tries++ < 1) {
            ZB_LOGW(TAG, "%s: no answer to set %s, resending", d->name, s_pend.json);
            cJSON *v = cJSON_Parse(s_pend.json);
            const char *buf[ZB_LIB_MAX_REF + 1];
            if (v)
                zb_handlers_set(d, s_pend.ep, v, names_for(d, s_pend.ep, true, buf, ZB_LIB_MAX_REF + 1));
            cJSON_Delete(v);
            s_pend.due = now + 3000;
        } else {
            if (d)
                set_result(s_pend.ieee, s_pend.ep, s_pend.json, 1); // no answer after the retry
            s_pend.ieee = 0;
        }
    }
    static uint32_t last, ping_last;
    if (now - last < 1000)
        return;
    last = now;
    if (!ping_last || now - ping_last >= ZB_AVAIL_PING_MS) { // homed pingDevices: Read Basic 0x0000 of silent mains devices
        ping_last = now ? now : 1;
        for (int i = 0; i < zb_dev_count(); i++) {
            zb_device_t *d = zb_dev_at(i);
            if (!zb_avail_need_ping(now, d->seen_ms ? d->seen_ms : s_boot_ms, d->rx_on_idle, d->active, d->removed))
                continue;
            for (int k = 0; k < d->n_ep; k++)
                for (int j = 0; j < d->ep[k].n_in; j++)
                    if (d->ep[k].in[j] == 0x0000) {
                        uint8_t z[8];
                        uint16_t id = 0x0000;
                        size_t len = zclf_build_read(z, sizeof(z), zb_core_tsn(), 0, &id, 1);
                        esp_err_t e = zb_core_send_zcl(d, d->ep[k].ep, 0x0000, z, len);
                        ZB_LOGI(TAG, "%s: ping (read basic ep %u): %s", d->name, d->ep[k].ep, esp_err_to_name(e));
                        zb_trace_ev("%s %04x ping ep %u", d->name, d->nwk, d->ep[k].ep);
                    }
        }
    }
    for (int i = 0; i < zb_dev_count(); i++) {
        zb_device_t *d = zb_dev_at(i);
        if (d->removed)
            continue;
        if (d->lib_state == ZB_LIB_NONE && d->lib_hash && d->interview == ZB_IV_DONE // start: more models than job slots
            && zb_lib_request(d->lib_hash, d->manuf, d->model) == ESP_OK)
            d->lib_state = ZB_LIB_PENDING;
        poll_tick(now, d);
        zb_handlers_reset_restore(d); // active value restored from flash / library or options loaded later: still falls back
        uint32_t seen = d->seen_ms ? d->seen_ms : s_boot_ms;
        if (!d->offline && zb_avail_expired(now, seen, zb_avail_timeout_ms(d->options, d->rx_on_idle))) {
            d->offline = true;
            ZB_LOGW(TAG, "%s: offline (silent %lu s)", d->name, (unsigned long)((now - seen) / 1000));
            zb_trace_ev("%s %04x offline (silent %lu s)", d->name, d->nwk, (unsigned long)((now - seen) / 1000));
            zb_mqtt_publish_avail(d->ieee, false);
            zb_change_add(ZB_CH_OFFLINE, d, 0, 0, NULL, NULL, NULL, 0);
            zb_hook_device_event(d, "updated");
        }
        if (d->st_dirty && now - d->st_saved_ms > STATE_SAVE_MS) {
            d->st_dirty = false;
            d->st_saved_ms = now;
            zb_core_save(d);
        }
    }
}

// ---------------------------------------------------------------- MQTT core side (MQTT task -> queue)
static int m_set(uint64_t ieee, uint8_t ep, const char *values_json)
{
    return zb_cmd_post(ZB_CMD_SET, ieee, ep, values_json, strlen(values_json)) == ESP_OK ? 0 : -1;
}

static int m_cmd(const char *name, const char *json)
{
    cJSON *j = cJSON_Parse(json ? json : "{}");
    uint64_t ieee = 0;
    const cJSON *ie = cJSON_GetObjectItem(j, "ieee");
    if (cJSON_IsString(ie))
        zb_ieee_parse(ie->valuestring, &ieee);
    int r = -1;
    if (!strcmp(name, "permitJoin")) {
        const cJSON *t = cJSON_GetObjectItem(j, "time");
        r = zb_permit_join(cJSON_IsNumber(t) ? (t->valueint > 254 ? 254 : t->valueint < 0 ? 0 : t->valueint) : 180);
    } else if (ieee && !strcmp(name, "remove"))
        r = zb_cmd_post(ZB_CMD_REMOVE, ieee, 0, NULL, 0);
    else if (ieee && !strcmp(name, "reinterview"))
        r = zb_cmd_post(ZB_CMD_REINTERVIEW, ieee, 0, NULL, 0);
    else if (ieee && !strcmp(name, "rename")) {
        const cJSON *n = cJSON_GetObjectItem(j, "name");
        if (cJSON_IsString(n))
            r = zb_cmd_post(ZB_CMD_RENAME, ieee, 0, n->valuestring, strlen(n->valuestring));
    }
    cJSON_Delete(j);
    return r == ESP_OK ? 0 : -1;
}

static zb_device_t *find_any(uint64_t ieee) // device or group device (groups are published like devices)
{
    zb_device_t *d = zb_dev_find(ieee);
    return d ? d : (zb_device_t *)zb_group_dev(ieee);
}

static const zb_mqtt_core_t s_mcore = {.find = find_any, .set = m_set, .cmd = m_cmd, .status = xzg_zigbee_status_json};

void zb_glue_init(const char *lib_url)
{
    zb_handlers_set_tx(tx);
    zb_mqtt_set_core(&s_mcore);
    char root[64], ext[64];
    snprintf(root, sizeof(root), "%s/lib", zb_fs_root());
    snprintf(ext, sizeof(ext), "%s/external", zb_fs_root()); // external converters, docs/CUSTOM_DEVICES.md
    zb_lib_cfg_t lc = {.url = lib_url, .root = root, .ext = ext, .on_done = lib_done};
    if (zb_lib_init(&lc) != ESP_OK)
        ZB_LOGE(TAG, "library client start failed");
    s_boot_ms = zb_ms();
    keep_hashes();
    // devices restored from the DB: load their descriptions (from the cache, no network when cached)
    for (int i = 0; i < zb_dev_count(); i++) {
        zb_device_t *d = zb_dev_at(i);
        if (d->lib_hash && d->interview == ZB_IV_DONE && zb_lib_request(d->lib_hash, d->manuf, d->model) == ESP_OK)
            d->lib_state = ZB_LIB_PENDING;
    }
}

// ---------------------------------------------------------------- REST (api/zb_http.c weak symbols)
esp_err_t zb_core_permit_join(uint8_t seconds, uint64_t ieee)
{
    (void)ieee; // TODO: permit via one router
    return zb_permit_join(seconds);
}
esp_err_t zb_core_rename(uint64_t ieee, const char *name) { return zb_cmd_post(ZB_CMD_RENAME, ieee, 0, name, strlen(name)); }
esp_err_t zb_core_remove(uint64_t ieee, bool force)
{
    zb_evt_t e = {.type = ZB_EVT_CMD, .status = ZB_CMD_REMOVE, .ieee = ieee, .tsn = force}; // tsn = force: no leave
    return zb_core_post(&e);
}
esp_err_t zb_core_reinterview(uint64_t ieee) { return zb_cmd_post(ZB_CMD_REINTERVIEW, ieee, 0, NULL, 0); }
esp_err_t zb_core_set_values(uint64_t ieee, uint8_t ep, const cJSON *values)
{
    char *s = cJSON_PrintUnformatted(values);
    if (!s)
        return ESP_ERR_NO_MEM;
    esp_err_t e = zb_cmd_post(ZB_CMD_SET, ieee, ep, s, strlen(s));
    cJSON_free(s);
    return e;
}
cJSON *xzg_zigbee_devices_json(void)
{
    return zb_api_devices_json(); // locks inside
}
esp_err_t xzg_zigbee_device_json(uint64_t ieee, cJSON **out)
{
    *out = zb_api_device_json(ieee); // locks inside
    if (*out) {
        zb_core_lock();
        zb_device_t *d = zb_dev_find(ieee);
        if (d && d->state)
            cJSON_AddItemToObject(*out, "state", cJSON_Duplicate(d->state, true));
        const zb_desc_t *ds = d ? (const zb_desc_t *)d->desc : NULL;
        if (d) {
            // generic mode: the shared generic table (same exposes as HA/HOMEd discovery); else see zb_api_device_desc()
            if (!ds)
                cJSON_AddItemToObject(*out, "exposes", zb_expose_json(d));
            else {
                cJSON *de = cJSON_AddObjectToObject(*out, "desc");
                char h[9];
                zb_lib_hash_str(ds->hash, h);
                cJSON_AddStringToObject(de, "hash", h);
                cJSON_AddStringToObject(de, "text", ds->text);
                cJSON_AddStringToObject(de, "vendor", ds->vendor);
            }
            cJSON_AddItemToObject(*out, "options", d->options ? cJSON_Duplicate(d->options, 1) : cJSON_CreateObject());
            cJSON_AddBoolToObject(*out, "online", !d->offline);
            cJSON_AddNumberToObject(*out, "manufCode", d->manuf_code);
        }
        zb_core_unlock();
    }
    return *out ? ESP_OK : ESP_ERR_NOT_FOUND;
}

// The part of the device object that comes from the description, written from the binary form (a tree of the options of
// a 20-button keypad takes 110 KB). The description is held, not the core lock: the client may read slowly.
const zb_desc_t *zb_api_device_desc(uint64_t ieee)
{
    zb_core_lock();
    zb_device_t *d = zb_dev_find(ieee);
    const zb_desc_t *ds = d ? (const zb_desc_t *)d->desc : NULL;
    if (ds)
        zb_lib_hold(ds);
    zb_core_unlock();
    return ds;
}
void zb_api_desc_write(const zb_desc_t *ds, zb_out_t *o) // "exposes":[...],"descOptions":{...}
{
    static const char *const meta[] = {"unit", "type", "class", "enum", "min", "max"};
    bool multi = zb_fmt_multi_ep(ds);
    zb_val_t v, m;
    const char *k;
    char b[40];
    zb_out_raw(o, "\"exposes\":[");
    for (uint16_t i = 0; i < ds->n_exp; i++) { // EXP of §4 from the description, options give unit/type
        zb_lib_ref_t r = zb_desc_ref(ds, ZB_EXP, i);
        zb_out_raw(o, i ? ",{\"name\":" : "{\"name\":");
        zb_out_str(o, r.name);
        snprintf(b, sizeof(b), ",\"ep\":%u,\"key\":", r.ep);
        zb_out_raw(o, b);
        zb_out_str(o, zb_fmt_key(b, sizeof(b), r.name, r.ep, multi));
        if (zb_desc_opt(ds, r.name, &v))
            for (int q = 0; zb_val_at(&v, q, &m, &k); q++)
                for (size_t x = 0; k && x < sizeof(meta) / sizeof(meta[0]); x++)
                    if (!strcmp(k, meta[x])) {
                        zb_out_raw(o, ",");
                        zb_out_str(o, k);
                        zb_out_raw(o, ":");
                        zb_val_print(o, &m);
                    }
        zb_out_raw(o, "}");
    }
    zb_out_raw(o, "]");
    for (uint16_t i = 0; (k = zb_desc_opt_at(ds, i, &v)); i++) {
        zb_out_raw(o, i ? "," : ",\"descOptions\":{");
        zb_out_str(o, k);
        zb_out_raw(o, ":");
        zb_val_print(o, &v);
    }
    if (ds->n_opt)
        zb_out_raw(o, "}");
}

esp_err_t zb_api_glue_cmd(const cJSON *j) // REST -> core queue
{
    char *s = cJSON_PrintUnformatted(j);
    if (!s)
        return ESP_ERR_NO_MEM;
    esp_err_t e = zb_cmd_post(ZB_CMD_GLUE, 0, 0, s, strlen(s));
    cJSON_free(s);
    return e;
}

// ---- Zigbee groups: REST accessors (weak symbols of api/zb_http.c) ----
cJSON *xzg_zigbee_groups_json(void) { return zb_groups_json(); }
cJSON *xzg_zigbee_group_json(uint16_t id) { return zb_group_json(id); }
esp_err_t zb_api_group_cmd(const cJSON *j, cJSON **out) { return zb_group_api(j, out); }

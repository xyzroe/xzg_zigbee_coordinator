// zb_core task: event queue, device ownership, dispatch (docs/ZIGBEE_INTERFACES.md §1).
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "xzg_zigbee.h"
#include "zb_core_int.h"
#include "zb_lend.h"
#include "zb_trace.h"
#include "zb_zclf.h"
#include "zb_lib.h"
#include "zb_power.h"
#include "zb_change.h"
#include "radiocnt.h"
#include "zb_handlers.h"

double zbh_opt_num(const zb_device_t *d, const char *key, double def); // handlers/handlers_priv.h: device/library options

#ifndef CONFIG_XZG_ZIGBEE_QUEUE_LEN
#define CONFIG_XZG_ZIGBEE_QUEUE_LEN 32
#endif

static const char *TAG = "zb_core";

static struct {
    xzg_zigbee_config_t cfg;
    char url[96];
    const zb_adapter_ops_t *a;
    zb_queue_t *q;
    zb_mutex_t *lock;
    volatile const char *state; // starting / up / down / error
    uint32_t permit_until, started, rx_drop, restart_at;
    bool permit_on; // our window is open until permit_until: the only truth for the permit join state (#43)
    uint8_t tsn;
    bool force_new;
    volatile bool ready; // xzg_zigbee_start() is through: lock, device DB, groups and library client exist
    volatile bool pause_req, paused; // zb_core_pause(): transport closed for the host (radio flashing)
    volatile bool txp_pending, rc_reset; // xzg_zigbee_set_tx_power() / xzg_zigbee_counters_reset(): done by the core task
    int8_t txp_err;                      // 0 ok, 1 refused by the radio, 2 no answer; -1 = default asked, radio reset needed
    zb_radio_counters_t rc;
    uint32_t rc_since, rc_polled;
} c = {.state = "down"};

esp_err_t zb_core_post(const zb_evt_t *e)
{
    if (!c.q || !zb_queue_send(c.q, e, 50)) {
        c.rx_drop++;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t zb_cmd_post(zb_cmd_t cmd, uint64_t ieee, uint16_t arg, const void *data, uint16_t len)
{
    zb_evt_t e = {.type = ZB_EVT_CMD, .status = (uint8_t)cmd, .ieee = ieee, .nwk = arg};
    if (len) {
        e.data = zb_malloc(len + 1);
        if (!e.data)
            return ESP_ERR_NO_MEM;
        memcpy(e.data, data, len);
        e.data[len] = 0;
        e.len = len;
    }
    esp_err_t r = zb_core_post(&e);
    if (r != ESP_OK)
        zb_free(e.data);
    return r;
}

bool zb_core_ready(void) { return c.ready; }
void zb_core_lock(void) { zb_mutex_lock(c.lock); }
void zb_core_unlock(void) { zb_mutex_unlock(c.lock); }
const zb_adapter_ops_t *zb_core_adapter(void) { return c.a; }
uint8_t zb_core_tsn(void) { return ++c.tsn; }
uint8_t zb_core_permit_left(void)
{
    if (!c.permit_on)
        return 0;
    int32_t l = (int32_t)(c.permit_until - zb_ms());
    return l > 0 ? (uint8_t)((l + 999) / 1000) : 0;
}

esp_err_t zb_core_send_zcl(const zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    zb_aps_tx_t tx = {.dst_nwk = d->nwk, .dst_ep = ep, .src_ep = 1, .profile = 0x0104, .cluster = cluster, .data = zcl, .len = len,
                      .tsn = len >= 3 ? zcl[(zcl[0] & ZCL_FC_MANUF) ? 3 : 1] : 0};
    return c.a->send_aps(&tx);
}

esp_err_t zb_core_send_group(uint16_t group, uint8_t src_ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    // APS multicast to a group (homed multicastRequest: destination endpoint 0xFF)
    zb_aps_tx_t tx = {.dst_nwk = group, .dst_ep = 0xFF, .src_ep = src_ep, .profile = 0x0104, .cluster = cluster, .group = true,
                      .data = zcl, .len = len, .tsn = len >= 3 ? zcl[(zcl[0] & ZCL_FC_MANUF) ? 3 : 1] : 0};
    return c.a->send_aps(&tx);
}

esp_err_t zb_core_save(const zb_device_t *cd)
{
    zb_device_t *d = (zb_device_t *)cd;
    esp_err_t e = zb_devdb_save(d);
    if (e != ESP_OK) { // filesystem full, no memory: again with the periodic state save
        d->st_dirty = true;
        d->st_saved_ms = zb_ms();
    }
    return e;
}

static bool zb_core_change_init(void (*cb)(const zb_change_t *c));
static void change_event(const zb_device_t *d, const char *event)
{
    if (!zb_change_on() || !d)
        return;
    if (!strcmp(event, "joined"))
        zb_change_add(ZB_CH_JOINED, d, 0, 0, NULL, NULL, NULL, 0);
    else if (!strcmp(event, "left"))
        zb_change_add(ZB_CH_LEFT, d, 0, 0, NULL, NULL, NULL, 0);
    else if (!strcmp(event, "interviewFinished") || !strcmp(event, "interviewFailed"))
        zb_change_add(ZB_CH_INTERVIEW, d, 0, 0, NULL, NULL, NULL, event[9] == 'F' && event[10] == 'a');
    else if (!strcmp(event, "groupRequest")) {
        uint16_t group;
        uint8_t status;
        zb_group_last(NULL, &group, &status);
        zb_change_add(ZB_CH_GROUP_RESULT, d, 0, 0, NULL, NULL, NULL, status);
    }
}
void zb_core_notify(const zb_device_t *d, const char *event)
{
    change_event(d, event);
    if (zb_hook_device_event)
        zb_hook_device_event(d, event);
}
static void notify_status(void)
{
    zb_change_add(ZB_CH_NETWORK, NULL, 0, 0, NULL, NULL, NULL, 0);
    if (zb_hook_status)
        zb_hook_status();
}

// ------------------------------------------------------------ JSON snapshots
cJSON *zb_dev_json(const zb_device_t *d, bool full)
{
    static const char *types[] = {"coord", "router", "end"};
    static const char *libs[] = {"none", "pending", "ok", "missing", "generic", "nomem"};
    char s[ZB_GROUP_ID_STR_MAX], n[5];
    cJSON *j = cJSON_CreateObject();
    zb_group_id_str(d->ieee, s); // "group_<id>" for a group device
    snprintf(n, sizeof(n), "%04x", d->nwk);
    cJSON_AddStringToObject(j, "ieee", s);
    cJSON_AddStringToObject(j, "nwk", n);
    cJSON_AddStringToObject(j, "name", d->name);
    cJSON_AddStringToObject(j, "manuf", d->manuf);
    cJSON_AddStringToObject(j, "model", d->model);
    cJSON_AddStringToObject(j, "fw", d->fw);
    uint8_t lt = (uint8_t)zbh_opt_num(d, "logicalType", d->logical_type); // homed setupDevice: option overrides the node descriptor
    cJSON_AddStringToObject(j, "type", types[lt < 3 ? lt : 2]);
    // homed device.cpp: library option "powerSource" overrides the value read from Basic 0x0007
    uint8_t ps = (uint8_t)zbh_opt_num(d, "powerSource", d->power_source);
    cJSON_AddStringToObject(j, "power", zb_ps_name(ps));
    cJSON_AddNumberToObject(j, "powerSource", ps);
    if (ps & ZB_PS_BACKUP)
        cJSON_AddTrueToObject(j, "batteryBackup"); // bit7: mains/DC device with a secondary battery
    cJSON_AddNumberToObject(j, "lqi", d->lqi);
    cJSON_AddNumberToObject(j, "lastSeen", d->last_seen);
    cJSON_AddStringToObject(j, "interview", d->interview == ZB_IV_DONE ? "done" : zb_iv_name(d->interview));
    cJSON_AddStringToObject(j, "lib", libs[d->lib_state <= ZB_LIB_NOMEM ? d->lib_state : 0]);
    if (d->desc && ((const zb_desc_t *)d->desc)->external) // homed device.cpp: "external": true
        cJSON_AddBoolToObject(j, "external", true);
    cJSON_AddBoolToObject(j, "active", d->active);
    cJSON_AddBoolToObject(j, "online", !d->offline);
    if (full) {
        cJSON *full_j = zb_devdb_to_json(d);
        cJSON *ep = cJSON_DetachItemFromObject(full_j, "ep");
        cJSON_AddItemToObject(j, "ep", ep);
        cJSON_Delete(full_j);
    }
    return j;
}

// snapshot of the device addresses (caller frees *ids with zb_free()), -1 = not started / no memory. With
// xzg_zigbee_device_item_json() the list needs the memory of one device at a time instead of the whole document.
int xzg_zigbee_device_ids(uint64_t **ids)
{
    *ids = NULL;
    if (!c.ready)
        return -1;
    zb_core_lock();
    int n = zb_dev_count();
    if (n && !(*ids = zb_malloc(n * sizeof(**ids))))
        n = -1;
    for (int i = 0; i < n; i++)
        (*ids)[i] = zb_dev_at(i)->ieee;
    zb_core_unlock();
    return n;
}

bool xzg_zigbee_device_item_json(uint64_t ieee, char **txt)
{
    *txt = NULL;
    zb_core_lock();
    zb_device_t *d = zb_dev_find(ieee);
    cJSON *j = d ? zb_dev_json(d, false) : NULL;
    zb_core_unlock();
    if (j)
        *txt = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return d != NULL;
}

cJSON *zb_api_devices_json(void)
{
    if (!c.ready)
        return NULL;
    cJSON *r = cJSON_CreateObject();
    cJSON *a = cJSON_AddArrayToObject(r, "devices");
    zb_core_lock();
    for (int i = 0; i < zb_dev_count(); i++)
        cJSON_AddItemToArray(a, zb_dev_json(zb_dev_at(i), false));
    zb_core_unlock();
    return r;
}

cJSON *zb_api_device_json(uint64_t ieee)
{
    if (!c.ready)
        return NULL;
    zb_core_lock();
    zb_device_t *d = zb_dev_find(ieee);
    cJSON *j = d ? zb_dev_json(d, true) : NULL;
    zb_core_unlock();
    return j;
}

cJSON *xzg_zigbee_status_json(void)
{
    cJSON *j = cJSON_CreateObject();
    zb_adapter_info_t in = {0};
    if (c.a && c.a->get_info)
        c.a->get_info(&in);
    char s[17], p[5];
    cJSON_AddNumberToObject(j, "mode", c.a ? 1 : 0);
    cJSON_AddStringToObject(j, "state", (const char *)c.state);
    cJSON_AddStringToObject(j, "adapter", c.a ? c.a->name : "");
    cJSON_AddStringToObject(j, "fw", in.fw);
    zb_ieee_str(in.ieee, s);
    cJSON_AddStringToObject(j, "ieee", s);
    cJSON_AddNumberToObject(j, "channel", in.channel);
    // TX power: "txPower" = dBm in effect (null = the radio does not tell), "txPowerSet" = asked dBm or "default"
    if (in.tx_power_known)
        cJSON_AddNumberToObject(j, "txPower", in.tx_power);
    else
        cJSON_AddNullToObject(j, "txPower");
    if (c.cfg.tx_power_set)
        cJSON_AddNumberToObject(j, "txPowerSet", c.cfg.tx_power);
    else
        cJSON_AddStringToObject(j, "txPowerSet", "default");
    if (c.txp_err) {
        static const char *const te[] = {"resetNeeded", "", "refused", "noAnswer"};
        cJSON_AddStringToObject(j, "txPowerError", te[c.txp_err + 1]);
    }
    snprintf(p, sizeof(p), "%04x", in.pan_id);
    cJSON_AddStringToObject(j, "panId", p);
    zb_net_params_t np;
    if (zb_kv_get("zbNet", &np, sizeof(np))) {
        zb_ieee_str(np.ext, s);
        cJSON_AddStringToObject(j, "extPanId", s);
    }
    cJSON_AddNumberToObject(j, "permitJoin", zb_core_permit_left());
    cJSON_AddNumberToObject(j, "devices", zb_dev_count());
    cJSON_AddNumberToObject(j, "maxDevices", c.cfg.max_devices);
    if (zb_devdb_skipped()) // saved devices above the limit: not loaded, their records stay on the flash
        cJSON_AddNumberToObject(j, "skipped", zb_devdb_skipped());
    cJSON_AddNumberToObject(j, "rxDrop", c.rx_drop);
    if (zb_change_on())
        cJSON_AddNumberToObject(j, "changeDrops", zb_change_drops());
    static const char *const fs[] = {"ok", "noCache", "full"};
    cJSON_AddStringToObject(j, "storage", fs[zb_fs_state()]);
    cJSON_AddNumberToObject(j, "uptime", c.started ? (zb_ms() - c.started) / 1000 : 0);
    if (c.a) // transport stats of the coordinator link (own TCP/UART counters, independent of the UART bridge)
    {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "type", c.cfg.transport.url && !strncmp(c.cfg.transport.url, "tcp://", 6) ? "tcp" : "uart");
        cJSON_AddNumberToObject(t, "rx", in.tr.rx_bytes);
        cJSON_AddNumberToObject(t, "tx", in.tr.tx_bytes);
        cJSON_AddNumberToObject(t, "connects", in.tr.connects);
        cJSON_AddNumberToObject(t, "errors", in.tr.errors);
        cJSON_AddItemToObject(j, "transport", t);
    }
    zb_lib_stat_t ls;
    zb_lib_status(&ls);
    cJSON *lib = cJSON_AddObjectToObject(j, "lib"); // the web API adds "url"
    cJSON_AddStringToObject(lib, "state", zb_lib_cond_str(ls.cond));
    cJSON_AddNumberToObject(lib, "cached", ls.cached);
    if (ls.fails) { // index.json not usable: how often in a row, last HTTP status (0 = no answer)
        cJSON_AddNumberToObject(lib, "fails", ls.fails);
        cJSON_AddNumberToObject(lib, "http", ls.http);
    }
    return j;
}

// ------------------------------------------------------------ dispatch
static void touch(zb_device_t *d, uint8_t lqi)
{
    d->last_seen = zb_unix();
    d->seen_ms = zb_ms();
    if (lqi)
        d->lqi = lqi;
    if (!d->active || d->offline) {
        if (d->offline)
            zb_trace_ev("%s %04x online again", d->name, d->nwk);
        zb_change_add(ZB_CH_ONLINE, d, 0, 0, NULL, NULL, NULL, 0);
        d->active = true;
        d->offline = false;
        zb_core_notify(d, "updated");
    }
}

static void on_annce(const zb_evt_t *e)
{
    char s[17];
    zb_ieee_str(e->ieee, s);
    zb_device_t *d = zb_dev_find(e->ieee);
    bool is_new = !d;
    if (!d) {
        d = zb_devdb_add(e->ieee, e->nwk);
        if (!d && zb_devdb_on_flash(e->ieee)) { // paired, but not loaded because of the limit: it stays in the network
            ZB_LOGW(TAG, "%s ignored: saved, but above the device limit %u", s, c.cfg.max_devices);
            return;
        }
        if (!d) {
            ZB_LOGW(TAG, "device limit %u reached, %s told to leave", c.cfg.max_devices, s);
            c.a->leave(e->ieee, e->nwk, false);
            zb_device_t tmp = {.ieee = e->ieee, .nwk = e->nwk};
            zb_core_notify(&tmp, "limitReached");
            return;
        }
    }
    bool nwk_changed = d->nwk != e->nwk;
    d->nwk = e->nwk;
    d->removed = false;
    if (e->status != 0xFF) {
        d->rx_on_idle = e->status & 0x08;
    }
    touch(d, 0);
    ZB_LOGI(TAG, "%s %s nwk %04x (%s)", s, is_new ? "joined" : "rejoined", e->nwk, e->status == 0xFF ? "tc" : "annce");
    if (is_new)
        zb_core_notify(d, "joined");
    if (d->interview != ZB_IV_DONE) { // homed deviceJoined: an unfinished (also failed) interview restarts on rejoin
        if (d->interview == ZB_IV_NEW || d->interview == ZB_IV_FAILED || e->status != 0xFF)
            zb_iv_start(d);
    } else if (nwk_changed)
        zb_core_save(d);
}

static void on_leave(const zb_evt_t *e)
{
    zb_device_t *d = zb_dev_find(e->ieee);
    char s[17];
    zb_ieee_str(e->ieee, s);
    ZB_LOGI(TAG, "%s left (rejoin %u)", s, e->status);
    if (!d || e->status)
        return;
    zb_iv_forget(d);
    d->removed = true;
    zb_core_notify(d, "left");
    zb_devdb_remove(d);
}

static void on_aps(const zb_evt_t *e)
{
    zb_device_t *d = zb_dev_find_nwk(e->nwk);
    if (!d) { // not in the DB (lost/erased file system): ask its IEEE address, then it is (re)added and interviewed
        static uint16_t last_nwk;
        static uint32_t last_ms;
        if ((e->nwk != last_nwk && (!zb_devdb_skipped() || zb_ms() - last_ms > 5000)) || zb_ms() - last_ms > 30000) {
            last_nwk = e->nwk;
            last_ms = zb_ms();
            uint8_t b[4] = {e->nwk & 0xFF, e->nwk >> 8, 0, 0}; // nwk, single response, start 0
            c.a->send_zdo(e->nwk, 0x0001, b, 4);
            ZB_LOGW(TAG, "aps from unknown %04x cluster %04x: IEEE_addr_req", e->nwk, e->cluster);
        }
        return;
    }
    touch(d, e->lqi);
    if (e->profile == 0xA1E0 || !e->len)
        return;
    zb_iv_on_rx(d);
    if (zb_iv_on_zcl(d, e))
        return;
    if (e->cluster == ZCL_CLUSTER_GROUPS && e->profile == 0x0104)
        zb_group_on_zcl(d, e); // answers to Add/Remove/View/Get membership/Remove all groups
    if (e->cluster == 0x0019 && zb_ota_on_zcl(d, e)) return; // OTA Upgrade server (core/ota.c)
    zcl_hdr_t h;
    if (zcl_parse_hdr(e->data, e->len, &h) && !(h.fc & ZCL_FC_CLUSTER) && h.cmd == ZCL_CMD_REPORT_ATTR && !(h.fc & ZCL_FC_DISABLE_DEFRSP) && !e->status) {
        uint8_t r[8];
        size_t n = zcl_build_default_rsp(r, sizeof(r), h.fc, h.manuf, h.tsn, h.cmd, 0);
        zb_aps_tx_t tx = {.dst_nwk = d->nwk, .dst_ep = e->src_ep, .src_ep = e->dst_ep, .profile = e->profile, .cluster = e->cluster, .data = r, .len = n, .tsn = h.tsn};
        c.a->send_aps(&tx);
    }
    if (zb_hook_aps_rx)
        zb_hook_aps_rx(d, e);
}

static void on_cmd(const zb_evt_t *e)
{
    zb_device_t *d = e->ieee ? zb_dev_find(e->ieee) : NULL;
    switch ((zb_cmd_t)e->status) {
    case ZB_CMD_PERMIT: {
        uint8_t t = e->nwk > 254 ? 254 : (uint8_t)e->nwk;
        if (c.a->permit_join(t, 0xFFFC) == ESP_OK) {
            c.permit_until = zb_ms() + t * 1000u;
            c.permit_on = t != 0;
            ZB_LOGI(TAG, "permit join %u s", t);
            notify_status();
        }
        break;
    }
    case ZB_CMD_REMOVE:
        if (!d)
            break;
        if (!e->tsn)
            c.a->leave(d->ieee, d->nwk, false);
        zb_iv_forget(d);
        d->removed = true;
        zb_core_notify(d, "left");
        zb_devdb_remove(d);
        break;
    case ZB_CMD_RENAME:
        if (d && e->data) {
            snprintf(d->name, sizeof(d->name), "%s", (const char *)e->data);
            zb_core_save(d);
            zb_core_notify(d, "updated");
        }
        break;
    case ZB_CMD_REINTERVIEW:
        if (d)
            zb_iv_start(d);
        break;
    case ZB_CMD_LIB_DONE:
        if (e->len >= 4) {
            uint32_t h = (uint32_t)e->data[0] | (e->data[1] << 8) | (e->data[2] << 16) | ((uint32_t)e->data[3] << 24);
            for (int i = 0; i < zb_dev_count(); i++) {
                zb_device_t *x = zb_dev_at(i);
                if (x->lib_hash != h || !e->nwk)
                    continue;
                if (e->nwk == 1) {
                    const zb_desc_t *nd = zb_lib_get(h); // may be a new one (external converter added / changed)
                    if (nd && (const zb_desc_t *)x->desc != nd) {
                        if (x->desc)
                            zb_lib_release((const zb_desc_t *)x->desc);
                        x->desc = (struct zb_desc *)nd;
                    } else if (nd)
                        zb_lib_release(nd);
                    x->lib_state = x->desc ? ZB_LIB_OK : ZB_LIB_GENERIC;
                } else {
                    if (x->desc) { // generic mode: handlers by cluster
                        zb_lib_release((const zb_desc_t *)x->desc);
                        x->desc = NULL;
                    }
                    x->lib_state = e->nwk == 2 ? ZB_LIB_MISSING : e->nwk == 4 ? ZB_LIB_NOMEM : ZB_LIB_GENERIC;
                }
                zb_core_notify(x, "library");
            }
        }
        break;
    case ZB_CMD_GLUE:
        if (e->data && zb_glue_cmd)
            zb_glue_cmd((const char *)e->data);
        break;
    case ZB_CMD_SET:
        if (!d && zb_is_group(e->ieee)) { // T/zigbee/group_<id>/set: action to the group
            if (!e->data || !zb_glue_group_set)
                break;
            cJSON *v = cJSON_Parse((const char *)e->data);
            int n = cJSON_IsObject(v) ? zb_glue_group_set(zb_group_of(e->ieee), v) : -1;
            if (n <= 0)
                ZB_LOGW(TAG, "group %u set %s: nothing sent (%d)", zb_group_of(e->ieee), (const char *)e->data, n);
            cJSON_Delete(v);
        } else if (d && e->data && zb_glue_set)
            zb_glue_set(d, (uint8_t)e->nwk, (const char *)e->data);
        else
            ZB_LOGW(TAG, "set for an unknown device %016llx dropped", (unsigned long long)e->ieee);
        break;
    }
}

static void dispatch(const zb_evt_t *e)
{
    switch (e->type) {
    case ZB_EVT_NET_UP:
        c.state = "up";
        notify_status();
        break;
    case ZB_EVT_NET_DOWN:
        c.state = "down";
        c.restart_at = zb_ms() + 2000;
        notify_status();
        break;
    case ZB_EVT_ADAPTER_ERR:
        c.state = "error";
        c.restart_at = zb_ms() + 5000;
        notify_status();
        break;
    case ZB_EVT_DEV_ANNCE: on_annce(e); break;
    case ZB_EVT_DEV_LEAVE: on_leave(e); break;
    case ZB_EVT_APS_RX: on_aps(e); break;
    case ZB_EVT_ZDO_RX: {
        zb_device_t *d = zb_dev_find_nwk(e->nwk);
        if (!d && e->cluster == 0x8001 && e->len >= 11 && !e->data[0]) { // IEEE_addr_rsp of an unknown sender -> join it
            zb_evt_t a = {.type = ZB_EVT_DEV_ANNCE, .nwk = (uint16_t)(e->data[9] | (e->data[10] << 8)), .status = 0xFF};
            for (int k = 8; k >= 1; k--)
                a.ieee = (a.ieee << 8) | e->data[k];
            on_annce(&a);
            d = zb_dev_find_nwk(e->nwk);
        }
        if (zb_hook_zdo_rx)
            zb_hook_zdo_rx(d, e); // d == NULL for the coordinator (nwk 0) and unknown senders
        if (d) {
            touch(d, 0);
            if ((e->cluster == 0x8021 || e->cluster == 0x8022) && e->len)
                ZB_LOGI(TAG, "%s %04x: %s rsp status 0x%02x", d->name, d->nwk, e->cluster == 0x8021 ? "bind" : "unbind", e->data[0]);
            zb_iv_on_zdo(d, e);
        }
        break;
    }
    case ZB_EVT_TX_STATUS:
        zb_rc_tx(&c.rc, c.a == &zb_adapter_zstack, e->status);
        if (e->status)
            ZB_LOGW(TAG, "tx tsn %u failed, status 0x%02x (%s)", e->tsn, e->status, zb_trace_txerr(e->status));
        break;
    case ZB_EVT_PERMIT:
        // Only informative. The radio reports any Mgmt_Permit_Join it receives, e.g. the one a freshly joined router
        // broadcasts (BDB network steering, 180 s); it must not move our deadline (#43). As homed: the host owns it.
        ZB_LOGD(TAG, "radio reports permit join %u s", e->status);
        break;
    case ZB_EVT_CMD: on_cmd(e); break;
    }
}

static bool bring_up(void)
{
    c.state = "starting";
    esp_err_t r = zb_network_start(c.a, c.cfg.channel, c.force_new);
    c.force_new = false; // a failed formation goes on with the saved parameters
    c.state = r == ESP_OK ? "up" : "error";
    if (r == ESP_OK)
        c.txp_pending = c.cfg.tx_power_set; // the radios forget it over a reset
    if (r == ESP_OK && c.txp_err < 0 && !c.cfg.tx_power_set)
        c.txp_err = 0; // reset done: default in effect
    zb_adapter_info_t in = {0};
    if (r == ESP_OK && c.a->get_info(&in) == ESP_OK && in.channel >= 11 && in.channel <= 26) {
        c.cfg.channel = in.channel;
        if (c.cfg.on_network)
            c.cfg.on_network(in.channel, in.pan_id);
    }
    notify_status();
    return r == ESP_OK;
}

static void counters_reset_now(void)
{
    if (!c.rc_reset)
        return;
    c.rc_reset = false;
    zb_rc_zero(&c.rc);
    c.rc_since = zb_ms();
}

static void apply_tx_power(void)
{
    c.txp_pending = false;
    if (!c.cfg.tx_power_set)
        return;
    esp_err_t r = c.a->set_tx_power ? c.a->set_tx_power(c.cfg.tx_power) : ESP_ERR_NOT_SUPPORTED;
    c.txp_err = r == ESP_OK ? 0 : r == ESP_ERR_INVALID_ARG ? 1 : 2;
    if (r != ESP_OK)
        ZB_LOGW(TAG, "tx power %d dBm: %s", c.cfg.tx_power, esp_err_to_name(r));
    notify_status();
}

// TX power changes and chip counters, network up only (core lock held, like every adapter call of the core task)
static void radio_tick(void)
{
    if (strcmp((const char *)c.state, "up"))
        return;
    if (c.txp_pending)
        apply_tx_power();
    if (!c.a->read_counters)
        return;
    if (c.rc_reset || zb_ms() - c.rc_polled >= 60000) {
        c.rc_polled = zb_ms();
        c.a->read_counters(&c.rc); // read-and-clear: totals here, no 16-bit wrap
    }
    counters_reset_now();
}

static void tick(void)
{
    if (c.pause_req != c.paused) { // zb_core_pause(): only the core task touches the adapter
        if (c.pause_req) {
            c.a->deinit();
            c.permit_on = false;
            c.restart_at = 0;
            c.state = "paused";
            c.paused = true;
            ZB_LOGW(TAG, "paused: transport closed");
            notify_status();
            return;
        }
        c.paused = false;
        c.restart_at = zb_ms(); // full re-init below (transport + network from the saved parameters)
    }
    if (c.paused)
        return;
    // The end of our window: close by broadcast, every time. Routers that joined meanwhile reopened the network
    // for themselves and their neighbours (BDB steering), the radio's own timer would not close those (#43).
    if (c.permit_on && (int32_t)(zb_ms() - c.permit_until) >= 0) {
        c.permit_on = false;
        esp_err_t r = c.a->permit_join(0, 0xFFFC);
        ZB_LOGI(TAG, "permit join over, closed: %s", esp_err_to_name(r));
        notify_status();
    }
    zb_iv_tick();
    zb_group_tick(zb_ms());
    zb_ota_tick();
    if (zb_glue_tick)
        zb_glue_tick();
    radio_tick();
    if (c.restart_at && (int32_t)(zb_ms() - c.restart_at) >= 0 && zb_lend_active()) {
        // a borrower (radio tools: IEEE write, CCFG read, NV erase) resets the chip on purpose and still talks to
        // it: a re-init now would close the transport under it. Retry once the loan is over.
        c.restart_at = zb_ms() + 1000;
    } else if (c.restart_at && (int32_t)(zb_ms() - c.restart_at) >= 0) {
        c.restart_at = 0;
        ZB_LOGW(TAG, "restarting adapter (transport + network)");
        c.a->deinit();
        if (c.a->init(&c.cfg.transport) != ESP_OK || !bring_up())
            c.restart_at = zb_ms() + 15000;
    }
    static uint32_t last_iv;
    if (zb_ms() - last_iv > 10000) { // deferred interviews (queue was full)
        last_iv = zb_ms();
        for (int i = 0; i < zb_dev_count(); i++) {
            zb_device_t *d = zb_dev_at(i);
            if (d->interview == ZB_IV_NEW && d->active)
                zb_iv_start(d);
        }
    }
}

// One step of the core task. The application hook runs after the core lock is released (zb_change_flush).
static void core_step_evt(zb_evt_t *e)
{
    zb_core_lock();
    dispatch(e);
    zb_core_unlock();
    zb_free(e->data);
    zb_change_flush();
}
static void core_step_tick(void)
{
    zb_core_lock();
    tick();
    zb_core_unlock();
    zb_change_flush();
}

static void core_task(void *arg)
{
    (void)arg;
    zb_evt_t e;
    c.state = "starting";
    if (c.a->init(&c.cfg.transport) != ESP_OK || !bring_up()) {
        ZB_LOGE(TAG, "adapter start failed, retry in 15 s");
        c.state = "error";
        c.restart_at = zb_ms() + 15000;
    }
    uint32_t last = zb_ms();
    for (;;) {
        if (zb_queue_recv(c.q, &e, 100))
            core_step_evt(&e);
        if (zb_ms() - last >= 100) {
            last = zb_ms();
            core_step_tick();
        }
    }
}

esp_err_t xzg_zigbee_start(const xzg_zigbee_config_t *cfg)
{
    if (c.q)
        return ESP_ERR_INVALID_STATE;
    c.cfg = *cfg;
    snprintf(c.url, sizeof(c.url), "%s", cfg->transport.url ? cfg->transport.url : "");
    c.cfg.transport.url = c.url;
    const zb_adapter_ops_t *a;
    switch (cfg->adapter) {
    case ZB_ADP_ZSTACK: a = &zb_adapter_zstack; break;
    case ZB_ADP_EZSP: a = &zb_adapter_ezsp; break;
    case ZB_ADP_ZBOSS: a = &zb_adapter_zboss; break;
    default: ZB_LOGE(TAG, "adapter %d not supported yet", cfg->adapter); return ESP_ERR_NOT_SUPPORTED;
    }
    if (!a->alloc())
        return ESP_ERR_NO_MEM;
    c.a = a; // after alloc(): other tasks call get_info()
    c.q = zb_queue_new(sizeof(zb_evt_t), CONFIG_XZG_ZIGBEE_QUEUE_LEN);
    c.lock = zb_mutex_new();
    if (!c.q || !c.lock)
        return ESP_ERR_NO_MEM;
    zb_port_set_root(cfg->fs_root);
    zb_port_set_fs_free(cfg->fs_free);
    zb_devdb_init(zb_fs_root(), cfg->max_devices);
    zb_devdb_load();
    zb_groups_init();
    zb_core_change_init(cfg->change); // NULL: no heap
    if (zb_glue_init)
        zb_glue_init(cfg->lib_url);
    c.started = zb_ms();
    zb_rc_init(&c.rc, a == &zb_adapter_zstack, a == &zb_adapter_ezsp);
    c.rc_since = c.rc_polled = zb_ms();
    if (!zb_task("zb_core", core_task, NULL, 8192, 5))
        return ESP_ERR_NO_MEM;
    c.ready = true;
    return ESP_OK;
}

bool zb_core_pause(bool on, uint32_t wait_ms)
{
    if (!c.ready)
        return true; // never started: nothing holds the transport
    c.pause_req = on;
    for (uint32_t t = 0; c.paused != on; t += 50) {
        if (t >= wait_ms)
            return false;
        zb_sleep(50);
    }
    return true;
}

esp_err_t zb_permit_join(uint8_t seconds) { return zb_cmd_post(ZB_CMD_PERMIT, 0, seconds, NULL, 0); }
void zb_core_force_new_network(void) { c.force_new = true; }
bool zb_core_request_network(const zb_net_req_t *r) { return zb_network_request(r); }
bool zb_core_network_info(zb_net_info_t *o) { return zb_network_info(o); }
void zb_core_forget_network(void)
{
    zb_net_params_t p;
    memset(&p, 0, sizeof(p)); // magic 0 = no saved network
    zb_kv_set("zbNet", &p, sizeof(p));
}

void zb_devdb_set_max(uint16_t max_devices);
void zb_core_set_max_devices(uint16_t n)
{
    if (!c.ready)
        return; // xzg_zigbee_start() brings its own limit
    zb_core_lock();
    zb_devdb_set_max(n);
    c.cfg.max_devices = n;
    zb_core_unlock();
}

// ------------------------------------------------------------ application hook / getter
static void handlers_change(const zb_device_t *d, const char *key, uint8_t ep, const cJSON *val, const cJSON *old, bool ev)
{
    zb_change_add(ev ? ZB_CH_ACTION : ZB_CH_VALUE, d, 0, ep, key, val, old, 0);
}
static bool zb_core_change_init(void (*cb)(const zb_change_t *c))
{
    if (!cb)
        return true;
    if (!zb_change_init(cb)) {
        ZB_LOGE(TAG, "change hook: no memory, off");
        return false;
    }
    zb_handlers_on_change(handlers_change);
    return true;
}

bool xzg_zigbee_get(uint64_t ieee, const char *key, char *out, size_t n, uint32_t *age_s)
{
    if (!c.ready || !key || !out || !n)
        return false;
    bool ok = false;
    zb_core_lock();
    zb_device_t *d = zb_dev_find(ieee);
    const cJSON *v = d && d->state ? cJSON_GetObjectItemCaseSensitive(d->state, key) : NULL;
    if (v) {
        char *p = cJSON_PrintUnformatted(v);
        if (p) {
            snprintf(out, n, "%s", p);
            cJSON_free(p);
            ok = true;
            if (age_s) {
                uint32_t now = zb_unix();
                *age_s = d->last_seen && now >= d->last_seen ? now - d->last_seen : 0;
            }
        }
    }
    zb_core_unlock();
    return ok;
}

int xzg_zigbee_online(void)
{
    if (!c.ready)
        return 0;
    int n = 0;
    zb_core_lock();
    for (int i = 0; i < zb_dev_count(); i++) {
        const zb_device_t *d = zb_dev_at(i);
        if (d->active && !d->offline && !d->removed && !zb_is_group(d->ieee))
            n++;
    }
    zb_core_unlock();
    return n;
}

esp_err_t xzg_zigbee_set(uint64_t ieee, uint8_t ep, const char *json)
{
    if (!json)
        return ESP_ERR_INVALID_ARG;
    size_t l = strlen(json);
    if (!l || l > 0xFFFF)
        return ESP_ERR_INVALID_ARG;
    return zb_cmd_post(ZB_CMD_SET, ieee, ep, json, (uint16_t)l);
}

esp_err_t xzg_zigbee_set_tx_power(bool set, int8_t dbm)
{
    if (!c.ready)
        return ESP_ERR_INVALID_STATE;
    zb_core_lock();
    bool was = c.cfg.tx_power_set;
    c.cfg.tx_power_set = set;
    c.cfg.tx_power = dbm;
    if (set)
        c.txp_pending = true;
    else if (was)
        c.txp_err = -1; // the radio keeps the last value until it is reset
    zb_core_unlock();
    return ESP_OK;
}

bool xzg_zigbee_counters(zb_radio_counters_t *out, uint32_t *since_s)
{
    if (!c.ready)
        return false;
    zb_core_lock();
    *out = c.rc;
    if (since_s)
        *since_s = (zb_ms() - c.rc_since) / 1000;
    zb_core_unlock();
    return true;
}

void xzg_zigbee_counters_reset(void)
{
    if (!c.ready)
        return;
    zb_core_lock();
    c.rc_reset = true;
    if (!c.a->read_counters || strcmp((const char *)c.state, "up"))
        counters_reset_now(); // nothing in the chip to clear first
    zb_core_unlock();
}

// Other vendors: Byun, IKEA, Sonoff, Yandex (homed properties/other.cpp)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"

#define PROP(fn) static void fn(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
#define UNUSED_ARGS (void)ep; (void)cluster
#define ZCL_IAS_ZONE_ID 0x0500
#define ZCL_SONOFF 0xFC11
#define ZCL_YANDEX 0xFC03

static int16_t s16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// homed enumValue(name, index, default)
static void set_enum_def(const zb_device_t *d, cJSON *st, const char *key, int index, const char *def)
{
    const cJSON *l = zbh_enum_label(d, key, index);
    if (l) zbh_set_enum(d, st, key, key, index);
    else if (def) zbh_set_str(st, key, def);
}

// any cluster specific command, both directions (notifications from servers)
static bool any_cmd(const uint8_t *zcl, uint16_t len, zcl_frame_t *f) { return zcl_parse(zcl, len, f) && zcl_is_cluster_cmd(f); }

// ---- Byun gas/smoke: alarm = IAS zone status change 0x0021, cleared by attribute 0x0000 == 0 of the vendor cluster ----
typedef struct { bool clear; } byun_ctx_t;
static void byun_cb(const zcl_attr_t *a, void *arg)
{
    if (a->id == 0x0000 && a->vlen >= 1 && a->vlen <= 2 && !(a->val[0] | (a->vlen > 1 ? a->val[1] : 0))) ((byun_ctx_t *)arg)->clear = true;
}
static void byun(uint16_t cluster, uint16_t vendor, const uint8_t *zcl, uint16_t len, const char *key, cJSON *st)
{
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f)) return;
    if (cluster == ZCL_IAS_ZONE_ID)
    {
        if (zcl_is_cluster_cmd(&f) && f.cmd == 0x00 && f.plen >= 2 && zcl_le16(f.payload) == 0x0021) zbh_set_bool(st, key, true);
        return;
    }
    if (cluster != vendor || zcl_is_cluster_cmd(&f)) return;
    byun_ctx_t c = { false };
    zcl_foreach_attr(&f, byun_cb, &c);
    if (c.clear) zbh_set_bool(st, key, false);
}
PROP(p_byun_gas) { (void)d; (void)ep; byun(cluster, 0x040A, zcl, len, "gas", st); }
PROP(p_byun_smoke) { (void)d; (void)ep; byun(cluster, 0x0409, zcl, len, "smoke", st); }

// ---- IKEA ----
// per device: arrow being held (0 none, 'l', 'r') and time of the last arrow release
static struct { uint64_t ieee; char arrow; uint32_t release; bool released; } s_ikea[8];
static int ikea_slot(const zb_device_t *d)
{
    int f = -1;
    for (int i = 0; i < 8; i++)
    {
        if (s_ikea[i].ieee == d->ieee) return i;
        if (!s_ikea[i].ieee && f < 0) f = i;
    }
    if (f < 0) f = (int)(d->ieee % 8);
    memset(&s_ikea[f], 0, sizeof(s_ikea[f]));
    s_ikea[f].ieee = d->ieee;
    return f;
}
// motion sensor: on with timed off (0x42); occupancy is reset after the on time
PROP(p_ikea_occupancy)
{
    UNUSED_ARGS; (void)d;
    zcl_frame_t f;
    if (!zbh_cluster_cmd(zcl, len, &f) || f.cmd != 0x42 || f.plen < 3) return;
    zbh_set_bool(st, "occupancy", true);
    zbh_reset_set("occupancy", (uint32_t)zcl_le16(f.payload + 1) * 100, NULL); // on time, 1/10 s
}
// on/off buttons; ignored for 1 s after an arrow release (the remote sends on/off with it)
PROP(p_ikea_status_action)
{
    UNUSED_ARGS;
    zcl_frame_t f;
    if (!zbh_cluster_cmd(zcl, len, &f) || f.cmd > 0x01) return;
    int i = ikea_slot(d);
    if (s_ikea[i].released && zbh_now() - s_ikea[i].release < 1000) return;
    zbh_set_str(st, "action", f.cmd ? "on" : "off");
}
// arrows: scenes cluster manufacturer commands 0x07 click, 0x08 hold, 0x09 release
PROP(p_ikea_arrow_action)
{
    UNUSED_ARGS;
    zcl_frame_t f;
    if (!zbh_cluster_cmd(zcl, len, &f)) return;
    int i = ikea_slot(d);
    switch (f.cmd)
    {
    case 0x07:
        if (f.plen < 1 || f.payload[0] == 2) return;
        zbh_set_str(st, "action", f.payload[0] ? "leftClick" : "rightClick");
        break;
    case 0x08:
        if (f.plen < 1) return;
        s_ikea[i].arrow = f.payload[0] ? 'l' : 'r';
        zbh_set_str(st, "action", f.payload[0] ? "leftHold" : "rightHold");
        break;
    case 0x09:
        s_ikea[i].release = zbh_now();
        s_ikea[i].released = true;
        if (!s_ikea[i].arrow) return;
        zbh_set_str(st, "action", s_ikea[i].arrow == 'l' ? "leftRelease" : "rightRelease");
        s_ikea[i].arrow = 0;
        break;
    }
}

// ---- Sonoff ----
PROP(p_sonoff_alarm)
{
    UNUSED_ARGS; (void)d;
    zcl_frame_t f;
    if (!any_cmd(zcl, len, &f) || f.cmd != 0x0F || f.plen < 2 || f.payload[0] != 0x04) return;
    zbh_set_bool(st, "alarm", f.payload[1] != 0);
}

// weekly program (cmd 0x13): 01 00 ?? count dayMask 01 (minutes(2) temperature(2) * count)
static const char *const s_week[] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", NULL };
typedef struct { const zb_device_t *d; cJSON *st; } ctx_t;
static void sonoff_thermostat_cb(const zcl_attr_t *a, void *arg)
{
    ctx_t *c = arg;
    const uint8_t *p = a->val;
    switch (a->id)
    {
    case 0x601E: // array: 20 count(2) | enabled ?? ?? 01 ?? sensorType temperature(2)
        if (a->vlen < 11 || !p[3] || p[6] != 0x01) { zbh_set_str(c->st, "sensorType", "internal"); break; }
        zbh_set_enum(c->d, c->st, "sensorType", "sensorType", p[8]);
        zbh_set_num(c->st, "externalTemperature", s16(p + 9) / 100.0);
        break;
    case 0x601F: // struct: count(2) 29 low(2) 29 high(2)
        if (a->vlen < 8) break;
        zbh_set_num(c->st, "hysteresisLow", s16(p + 3) / 100.0);
        zbh_set_num(c->st, "hysteresisHigh", s16(p + 6) / 100.0);
        break;
    case 0x6031: // homed removes the key for an invalid value; here it is left unchanged
        if (a->vlen >= 2 && s16(p) > -27314) zbh_set_num(c->st, "floorTemperature", s16(p) / 100.0);
        break;
    }
}
PROP(p_sonoff_thermostat)
{
    UNUSED_ARGS;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f)) return;
    if (!zcl_is_cluster_cmd(&f))
    {
        ctx_t c = { d, st };
        zcl_foreach_attr(&f, sonoff_thermostat_cb, &c);
        return;
    }
    const uint8_t *p = f.payload;
    if (f.cmd != 0x13 || f.plen < 6 || p[0] != 0x01 || p[1] || p[5] != 0x01 || f.plen < p[3] * 4 + 6) return;
    int t = 0;
    while (t < 7 && !(p[4] & 1 << t)) t++;
    if (t == 7) return;
    for (int i = 0; i < p[3]; i++) zbh_prog_set(st, s_week[t], i + 1, zcl_le16(p + i * 4 + 6), zcl_le16(p + i * 4 + 8) / 100.0);
}

// thresholds 0x7003 string: 04 len flags[3] (value(4) / 1000 per enabled limit); limits current/voltage/power High/Low
static const char *const s_thr_type[] = { "current", "voltage", "power" };
static void sonoff_threshold_cb(const zcl_attr_t *a, void *arg)
{
    cJSON *st = arg;
    if (a->id != 0x7003 || (a->type != 0x41 && a->type != 0x42) || a->vlen < 6 || a->val[1] != 0x04) return;
    const uint8_t *p = a->val + 1; // homed data: without the length prefix
    int n = a->vlen - 1, o = 5;
    char k[40];
    for (int i = 0; i < 6; i++)
    {
        const char *type = s_thr_type[i / 2], *hl = i % 2 ? "Low" : "High";
        bool check = p[i / 2 + 2] & (i % 2 ? 0x02 : 0x01);
        if (i % 4) { snprintf(k, sizeof(k), "%sProtection%s", type, hl); zbh_set_bool(st, k, check); }
        if (!check || n < o + 4) continue;
        snprintf(k, sizeof(k), "%s%s", type, hl);
        zbh_set_num(st, k, u32(p + o) / 1000.0);
        o += 4;
    }
}
PROP(p_sonoff_threshold)
{
    UNUSED_ARGS; (void)d;
    zcl_frame_t f;
    if (zcl_parse(zcl, len, &f) && !zcl_is_cluster_cmd(&f)) zcl_foreach_attr(&f, sonoff_threshold_cb, st);
}

// ---- Yandex: switch settings attributes of 0xFC03 ----
static void yandex_cb(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)a;
    if (isnan(v)) return;
    switch (attr)
    {
    case 0x0001: set_enum_def(d, st, "switchMode", (int)v, NULL); break;
    case 0x0002: set_enum_def(d, st, "switchType", (int)v, NULL); break;
    case 0x0003: set_enum_def(d, st, "powerMode", (int)v, "full"); break;
    case 0x0005: zbh_set_bool(st, "indicator", !v); break;
    case 0x0007: zbh_set_bool(st, "interlock", v != 0); break;
    }
}
PROP(p_yandex_settings) { UNUSED_ARGS; zbh_attrs(d, zcl, len, 0xFFFF, yandex_cb, st); }

const zb_prop_entry_t zb_props_other[] = {
    { "byunGasSensor", p_byun_gas, 0xFFFF },   // 0x040A + IAS zone
    { "byunSmokeSensor", p_byun_smoke, 0xFFFF }, // 0x0409 + IAS zone
    { "ikeaOccupancy", p_ikea_occupancy, ZCL_ON_OFF },
    { "ikeaStatusAction", p_ikea_status_action, ZCL_ON_OFF },
    { "ikeaArrowAction", p_ikea_arrow_action, 0x0005 },
    { "sonoffAlarm", p_sonoff_alarm, ZCL_SONOFF },
    { "sonoffThermostat", p_sonoff_thermostat, ZCL_SONOFF },
    { "sonoffThreshold", p_sonoff_threshold, ZCL_SONOFF },
    { "yandexSettings", p_yandex_settings, ZCL_YANDEX },
    { NULL, NULL, 0 },
};

// ptvo.info custom firmware properties (homed properties/ptvo.cpp)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"

#define PROP(fn) static void fn(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)

// first record of attribute `attr` in a report / read response
typedef struct { uint16_t id; zcl_attr_t a; bool found; } find_ctx_t;
static void find_cb(const zcl_attr_t *a, void *arg)
{
    find_ctx_t *c = arg;
    if (!c->found && a->id == c->id) { c->a = *a; c->found = true; }
}
static bool find_attr(const uint8_t *zcl, uint16_t len, uint16_t id, zcl_attr_t *out)
{
    zcl_frame_t f;
    find_ctx_t c = { .id = id };
    if (!zcl_parse(zcl, len, &f) || zcl_is_cluster_cmd(&f)) return false;
    zcl_foreach_attr(&f, find_cb, &c);
    if (c.found) *out = c.a;
    return c.found;
}

// Status: on/off attribute 0x0000 -> bool (changePattern, waterLeak)
static void status(const uint8_t *zcl, uint16_t len, const char *key, cJSON *st)
{
    zcl_attr_t a;
    if (find_attr(zcl, len, 0x0000, &a) && a.vlen) zbh_set_bool(st, key, a.val[0] != 0);
}
PROP(p_change_pattern) { (void)d; (void)ep; (void)cluster; status(zcl, len, "changePattern", st); }
PROP(p_water_leak) { (void)d; (void)ep; (void)cluster; status(zcl, len, "waterLeak", st); }

// AnalogInput: present value 0x0055 (float / "<name>Divider"); with an id and other analog input properties on the
// endpoint the value is buffered until the description 0x001C ("<id>,...") names it
static struct { uint64_t ieee; uint8_t ep; double v; } s_buf[8];
static void analog(zb_device_t *d, uint8_t ep, const uint8_t *zcl, uint16_t len, const char *prop, const char *name, const char *id,
                   cJSON *st)
{
    zcl_attr_t a;
    int slot = -1, free_slot = -1;
    for (int i = 0; i < 8; i++)
    {
        if (s_buf[i].ieee == d->ieee && s_buf[i].ep == ep) slot = i;
        if (!s_buf[i].ieee && free_slot < 0) free_slot = i;
    }
    if (find_attr(zcl, len, 0x0055, &a))
    {
        double v;
        char k[48];
        if (!zcl_value_num(a.type, a.val, a.vlen, &v)) return;
        snprintf(k, sizeof(k), "%sDivider", name);
        v = (float)(v / zbh_opt_num(d, k, 1));
        if (!id || !zbh_cur_props_on(ZCL_ANALOG_INPUT, prop)) zbh_set_num(st, name, v);
        else
        {
            if (slot < 0) slot = free_slot >= 0 ? free_slot : (int)(d->ieee % 8);
            s_buf[slot].ieee = d->ieee;
            s_buf[slot].ep = ep;
            s_buf[slot].v = v;
        }
    }
    if (id && slot >= 0 && find_attr(zcl, len, 0x001C, &a) && a.vlen && (a.type == 0x42 || a.type == 0x41))
    {
        size_t n = strlen(id), l = a.val[0] == 0xFF ? 0 : a.val[0];
        if (l + 1 > a.vlen) l = a.vlen - 1;
        if (l >= n && !memcmp(a.val + 1, id, n) && (l == n || a.val[1 + n] == ',')) zbh_set_num(st, name, s_buf[slot].v);
    }
}
PROP(p_co2) { (void)cluster; analog(d, ep, zcl, len, "ptvoCO2", "co2", "ppm", st); }
PROP(p_temperature) { (void)cluster; analog(d, ep, zcl, len, "ptvoTemperature", "temperature", "C", st); }
PROP(p_count) { (void)cluster; analog(d, ep, zcl, len, "ptvoCount", "count", NULL, st); }
PROP(p_pattern) { (void)cluster; analog(d, ep, zcl, len, "ptvoPattern", "pattern", NULL, st); }

// SwitchAction: multistate input 0x0055 -> action on/off
PROP(p_switch_action)
{
    (void)d; (void)ep; (void)cluster;
    zcl_attr_t a;
    if (find_attr(zcl, len, 0x0055, &a) && a.vlen) zbh_set_str(st, "action", a.val[0] ? "on" : "off");
}

// ButtonAction: multistate input 0x0055, labels from option action.enum (homed EnumProperty)
PROP(p_button_action)
{
    (void)ep; (void)cluster;
    zcl_attr_t a;
    double v;
    if (find_attr(zcl, len, 0x0055, &a) && zcl_value_num(a.type, a.val, a.vlen, &v)) zbh_set_enum(d, st, "action", "action", (int)v);
}

// SerialData: multistate value 0x000E string -> hex "aa:bb:.."
PROP(p_serial_data)
{
    (void)d; (void)ep; (void)cluster;
    zcl_attr_t a;
    if (!find_attr(zcl, len, 0x000E, &a) || !a.vlen) return;
    const uint8_t *p = a.val;
    uint16_t n = a.vlen;
    if (a.type == 0x41 || a.type == 0x42) { p++; n--; } // length prefix (homed data has none)
    char res[3 * 127 + 1];
    size_t o = 0;
    for (uint16_t i = 0; i < n && i < 127; i++) o += (size_t)snprintf(res + o, sizeof(res) - o, i ? ":%02x" : "%02x", p[i]);
    res[o] = 0;
    zbh_set_str(st, "data", res);
}

const zb_prop_entry_t zb_props_ptvo[] = {
    { "ptvoChangePattern", p_change_pattern, ZCL_ON_OFF },
    { "ptvoWaterLeak", p_water_leak, ZCL_ON_OFF },
    { "ptvoCO2", p_co2, ZCL_ANALOG_INPUT },
    { "ptvoTemperature", p_temperature, ZCL_ANALOG_INPUT },
    { "ptvoCount", p_count, ZCL_ANALOG_INPUT },
    { "ptvoPattern", p_pattern, ZCL_ANALOG_INPUT },
    { "ptvoSwitchAction", p_switch_action, ZCL_MULTISTATE_INPUT },
    { "ptvoButtonAction", p_button_action, ZCL_MULTISTATE_INPUT },
    { "ptvoSerialData", p_serial_data, 0x0014 },
    { NULL, NULL, 0 },
};

// LUMI (Aqara/Xiaomi) properties, basic set (homed properties/lumi.cpp)
#include "zb_power.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"
#include "zb_lib.h"

static bool is_battery(const zb_device_t *d) { return zb_ps_battery((uint8_t)zbh_opt_num(d, "powerSource", d->power_source)); } // homed batteryPowered()

static int percentage(double min, double max, double v)
{
    if (v <= min) return 0;
    if (v >= max) return 100;
    return (int)round((v - min) / (max - min) * 100);
}

static bool model_in(const zb_device_t *d, const char *const *list)
{
    for (int i = 0; list[i]; i++)
        if (!strcmp(d->model, list[i])) return true;
    return false;
}
static uint64_t le(const uint8_t *v, uint16_t n) // little endian unsigned, n <= 8
{
    uint64_t x = 0;
    for (int i = n > 8 ? 7 : n - 1; i >= 0; i--) x = x << 8 | v[i];
    return x;
}
static float le_float(const uint8_t *v, uint16_t n)
{
    uint32_t u = (uint32_t)le(v, n);
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static uint32_t be(const uint8_t *v, uint16_t n)
{
    uint32_t x = 0;
    for (uint16_t i = 0; i < n; i++) x = x << 8 | v[i];
    return x;
}
static const char *const s_motion_ac02[] = { "lumi.motion.ac02", "lumi.motion.acn001", "lumi.motion.agl02", NULL };

// Aqara pet feeder (aqara.feeder.acn001): attr 0xFFF1 = 00 02 seq cmd(4, BE) ... len(1 @7) payload
static void lumi_feeder(zb_device_t *d, const uint8_t *v, uint16_t n, cJSON *st)
{
    if (strcmp(d->model, "aqara.feeder.acn001") || n < 8) return;
    uint32_t cmd = be(v + 3, 4);
    const uint8_t *p = v + 8;
    uint16_t pl = v[7] < n - 8 ? v[7] : (uint16_t)(n - 8);
    switch (cmd)
    {
    case 0x041502BC: // ascii "SS,Z...": feeding source (2 digits) and size (1 digit at 3)
        if (pl >= 4)
        {
            zbh_set_enum(d, st, "feedingSource", "feedingSource", (p[0] - '0') * 10 + (p[1] - '0'));
            zbh_set_num(st, "feedingSize", p[3] - '0');
        }
        break;
    case 0x0D680055: if (pl >= 2) zbh_set_num(st, "portionsPerDay", be(p, 2)); break;
    case 0x0D690055: if (pl >= 4) zbh_set_num(st, "weightPerDay", be(p, 4)); break;
    case 0x04160055: if (pl) zbh_set_bool(st, "childLock", p[0]); break;
    case 0x04170055: if (pl) zbh_set_bool(st, "indicator", p[0]); break;
    case 0x04180055: if (pl) zbh_set_enum(d, st, "operationMode", "operationMode", p[0]); break;
    case 0x0D0B0055: if (pl) zbh_set_bool(st, "error", p[0]); break;
    case 0x0E5C0055: if (pl) zbh_set_num(st, "servingSize", p[0]); break;
    case 0x0E5F0055: if (pl) zbh_set_num(st, "portionWeight", p[0]); break;
    default: break;
    }
}

// Aqara S2 electric thermostat (lumi.airrtc.pcacn2): attr 0x024F, uint64 LE
static void lumi_thermostat_state(zb_device_t *d, uint64_t x, cJSON *st)
{
    uint16_t w;
    if ((w = (uint16_t)(x >> 48)) != 0xFFFF) zbh_set_num(st, "targetTemperature", w / 100.0);
    if ((w = (uint16_t)(x >> 32)) != 0xFFFF) zbh_set_num(st, "temperature", w / 100.0);
    if ((w = (uint16_t)(x >> 20 & 0x0F)) != 0x0F) zbh_set_enum(d, st, "fanMode", "fanMode", w);
    uint8_t m = (uint8_t)(x >> 24);
    if (!(m & 0x10))
    {
        zbh_set_str(st, "systemMode", "off");
        return;
    }
    const char *op = NULL;
    switch (m & 0x0F)
    {
    case 0x00: case 0x08: op = "heat"; break;
    case 0x01: op = "cool"; break;
    case 0x04: op = "fan"; break;
    default: break;
    }
    if (op) { zbh_set_str(st, "operationMode", op); zbh_set_str(st, "systemMode", op); }
}

// Thermostat program (attr 0x0276, 26 bytes): days bitmap @1, 4 x { time BE (2), 00 00, temperature BE (2) }
static void lumi_program(const uint8_t *v, uint16_t n, cJSON *st)
{
    static const char *const days[] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
    char k[40];
    if (n != 26) return;
    for (int i = 0; i < 7; i++)
    {
        snprintf(k, sizeof(k), "schedule%s", days[i]);
        zbh_set_bool(st, k, v[1] >> (i + 1) & 1);
    }
    for (int i = 0; i < 4; i++)
    {
        uint16_t t = (uint16_t)(be(v + i * 6 + 2, 2) & 0x7FFF);
        snprintf(k, sizeof(k), "scheduleP%dHour", i + 1);
        zbh_set_num(st, k, t / 60);
        snprintf(k, sizeof(k), "scheduleP%dMinute", i + 1);
        zbh_set_num(st, k, t % 60);
        snprintf(k, sizeof(k), "scheduleP%dTemperature", i + 1);
        zbh_set_num(st, k, be(v + i * 6 + 6, 2) / 100.0);
    }
}

// homed creates one lumiData object per description entry; an entry with an endpoint array is "multiple". The compiled
// description keeps (ep, name) pairs only: lumiData on several endpoints = an endpoint array entry; an endpoint that has
// it twice also has the plain entry. ep = the frame endpoint when a multiple instance exists, only = no plain instance.
static struct { uint8_t ep; bool only; } s_multi;
static void lumi_multi(const zb_device_t *d, uint8_t ep)
{
    const zb_desc_t *ds = (const zb_desc_t *)d->desc;
    int here = 0;
    bool other = false;
    for (uint16_t i = 0; i < zb_desc_n(ds, ZB_PROP); i++)
    {
        zb_lib_ref_t r = zb_desc_ref(ds, ZB_PROP, i);
        if (strcmp(r.name, "lumiData")) continue;
        if (r.ep == ep) here++;
        else if (r.ep) other = true;
    }
    s_multi.ep = other && here ? ep : 0;
    s_multi.only = s_multi.ep && here == 1;
}

// homed PropertiesLUMI::Data::parseData; v/n = value bytes (string types without the length byte)
static void lumi_dp(zb_device_t *d, uint16_t dp, const uint8_t *v, uint16_t n, cJSON *st)
{
    static const char *const no_temp[] = { "lumi.airrtc.agl001", "lumi.airrtc.pcacn2", "lumi.remote.b286opcn01", "lumi.remote.b486opcn01",
                                           "lumi.remote.b686opcn01", "lumi.sen_ill.mgl01", NULL };
    static const char *const remotes[] = { "lumi.remote.b286opcn01", "lumi.remote.b486opcn01", "lumi.remote.b686opcn01", "lumi.remote.rkba01", NULL };
    static const char *const dual[] = { "lumi.switch.b2nc01", "lumi.switch.b2lc04", NULL };
    static const double smoke[] = { 0.085, 0.088, 0.093, 0.095, 0.100, 0.105, 0.110, 0.115, 0.120, 0.125 };
    bool ac01 = !strcmp(d->model, "lumi.motion.ac01"), pcacn2 = !strcmp(d->model, "lumi.airrtc.pcacn2");
    if (!n) return;
    if (s_multi.only && dp != 0x0200) return; // homed m_multiple: the per-endpoint instance parses switchMode only
    switch (dp)
    {
    case 0x0001:
        if (n <= 2 && is_battery(d)) zbh_set_num(st, "battery", percentage(2850, 3000, (double)le(v, n)));
        break;
    case 0x0003:
        if (!model_in(d, no_temp)) zbh_set_num(st, "temperature", (int8_t)v[0]);
        break;
    case 0x0005:
        if (n <= 2) zbh_set_num(st, "outageCount", (double)le(v, n) - 1);
        break;
    case 0x0009:
        if (model_in(d, remotes)) zbh_set_enum(d, st, "operationMode", "operationMode", v[0]);
        break;
    case 0x0065: case 0x0142:
        if (ac01) zbh_set_bool(st, "occupancy", v[0]);
        break;
    case 0x0066: case 0x010C: case 0x0143:
        if (!ac01) break;
        // homed: 0x0066 is the event below application version 50 (basic 0x0001, read by the interview), else sensitivity
        if (dp == 0x0143 || (dp == 0x0066 && d->version < 50))
        {
            zbh_set_enum(d, st, "event", "event", v[0]);
            zbh_set_bool(st, "occupancy", v[0] != 0x01);
        }
        else
            zbh_set_enum(d, st, "sensitivityMode", "sensitivityMode", v[0]);
        break;
    case 0x0067: case 0x0144:
        if (ac01) zbh_set_enum(d, st, "detectionMode", "detectionMode", v[0]);
        break;
    case 0x0069: case 0x0146:
        if (ac01) zbh_set_enum(d, st, "distanceMode", "distanceMode", v[0]);
        break;
    case 0x0095:
        if (n <= 4) zbh_set_num(st, "energy", round(le_float(v, n) * 100) / 100);
        break;
    case 0x0096:
        if (n <= 4) zbh_set_num(st, "voltage", round(le_float(v, n)) / 10);
        break;
    case 0x0097:
        if (n <= 4) zbh_set_num(st, "current", !strcmp(d->model, "lumi.relay.c2acn01") ? le_float(v, n) : round(le_float(v, n)) / 1000);
        break;
    case 0x0098:
        if (n <= 4) zbh_set_num(st, "power", round(le_float(v, n) * 100) / 100);
        break;
    case 0x00A0: case 0x013A:
        zbh_set_bool(st, !strcmp(d->model, "lumi.sensor_gas.acn02") ? "gas" : "smoke", v[0] != 0);
        break;
    case 0x00A1: case 0x013B:
        if (!strcmp(d->model, "lumi.sensor_gas.acn02")) zbh_set_num(st, "gasConcentration", v[0]);
        else if (v[0] >= 1 && v[0] <= 10) zbh_set_num(st, "smokeConcentration", smoke[v[0] - 1]);
        break;
    case 0x00F0:
        zbh_set_enum(d, st, "indicatorMode", "indicatorMode", v[0]);
        break;
    case 0x0112:
        if (model_in(d, s_motion_ac02) && n <= 4)
        {
            uint32_t x = (uint32_t)le(v, n);
            zbh_set_num(st, "illuminance", x > 130536 ? 0 : (x & 0xFFFF));
            zbh_set_bool(st, "occupancy", true);
        }
        break;
    case 0x0200:
        if (s_multi.ep) // the per-endpoint instance (homed m_multiple): "switchMode_<ep>" even if the cluster is on one endpoint
        {
            char k[24];
            snprintf(k, sizeof(k), "switchMode_%u", s_multi.ep);
            zbh_set_enum(d, st, k, "switchMode", v[0]);
        }
        if (!s_multi.only && !model_in(d, dual)) zbh_set_enum(d, st, "switchMode", "switchMode", v[0]);
        break;
    case 0x0201: case 0xFF19:
        zbh_set_bool(st, "statusMemory", v[0] != 0);
        break;
    case 0x0210:
        if (pcacn2) zbh_set_enum(d, st, "language", "language", v[0]);
        break;
    case 0x024A:
        if (pcacn2) zbh_set_bool(st, "running", v[0] != 0);
        break;
    case 0x024E:
        if (pcacn2) zbh_set_bool(st, "floor", v[0] == 0x03);
        break;
    case 0x024F:
        if (n == 8) lumi_thermostat_state(d, le(v, 8), st);
        break;
    case 0x0276:
        lumi_program(v, n, st);
        break;
    case 0x027E:
        zbh_set_str(st, "sensorType", v[0] ? "external" : "internal");
        break;
    case 0x040A:
        zbh_set_num(st, "battery", v[0]);
        break;
    case 0xFF02:
        if (n >= 7) zbh_set_num(st, "battery", percentage(2850, 3000, (double)le(v + 5, 2)));
        break;
    case 0xFF0D:
        if (!strcmp(d->model, "lumi.vibration.aq1") && (v[0] == 0x01 || v[0] == 0x0B || v[0] == 0x15))
            zbh_set_str(st, "sensitivityMode", v[0] == 0x01 ? "high" : v[0] == 0x0B ? "medium" : "low");
        break;
    case 0xFFF0:
        if (n == 7 && !memcmp(v, "\xaa\x80\x03\xd3\x07", 5) && v[6] == 0x01 && (v[5] == 0x08 || v[5] == 0x0A))
            zbh_set_bool(st, "statusMemory", v[5] == 0x08);
        break;
    case 0xFFF1:
        lumi_feeder(d, v, n, st);
        break;
    default:
        break;
    }
}

// TLV inside attr 0xFF01 (basic, char string) / 0x00F7 (0xFCC0, octet string): tag(1) type(1) value
static void lumi_tlv(zb_device_t *d, const uint8_t *p, uint16_t n, cJSON *st)
{
    uint16_t i = 0;
    while (i + 2 <= n)
    {
        uint8_t tag = p[i], type = p[i + 1];
        uint16_t sz = zcl_value_size(type, p + i + 2, (uint16_t)(n - i - 2));
        if (!sz) break;
        bool str = type == 0x41 || type == 0x42;
        if (!str || sz > 1) lumi_dp(d, tag, p + i + 2 + str, (uint16_t)(sz - str), st);
        i = (uint16_t)(i + 2 + sz);
    }
}

typedef struct { zb_device_t *d; uint16_t cluster; cJSON *st; } lumi_ctx_t;
static void lumi_attr(const zcl_attr_t *a, void *arg)
{
    lumi_ctx_t *c = arg;
    bool str = a->type == 0x41 || a->type == 0x42;
    if (str && !a->vlen) return;
    const uint8_t *v = a->val + str;
    uint16_t n = (uint16_t)(a->vlen - str);
    if (a->id == 0xFF01 || a->id == 0x00F7)
    {
        if (str) lumi_tlv(c->d, v, n, c->st);
    }
    // homed parses every attribute of both clusters; standard basic attributes (0x0001 application version,
    // 0x0005 model id ...) would be misread as data points, so on basic only the LUMI ones are taken
    else if (c->cluster == ZCL_LUMI || a->id == 0xFF02 || a->id == 0xFF0D || a->id == 0xFF19 || a->id == 0xFFF0)
        lumi_dp(c->d, a->id, v, n, c->st);
}
static void p_lumi_data(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    if (cluster != ZCL_BASIC && cluster != ZCL_LUMI) return;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f)) return;
    lumi_ctx_t c = { d, cluster, st };
    lumi_multi(d, ep);
    zcl_foreach_attr(&f, lumi_attr, &c);
    s_multi.ep = 0;
    s_multi.only = false;
}

// Old LUMI buttons: on/off attr 0x0000 / 0x8000 = click count (0 = pressed). homed ButtonAction: a press that is not
// followed by a click within "actionResetTimeout" becomes "hold" (resetValue), the next report then "release".
static bool s_btn_hold;
static void cb_btn(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)a;
    if (isnan(v) || (attr != 0x0000 && attr != 0x8000)) return;
    if (s_btn_hold)
    {
        s_btn_hold = false;
        zbh_set_str(st, "action", "release");
        zbh_reset_set("action", 0, NULL);
        return;
    }
    const char *s = NULL;
    switch ((int)v)
    {
    case 0x01: s = "singleClick"; break;
    case 0x02: s = "doubleClick"; break;
    case 0x03: s = "tripleClick"; break;
    case 0x04: s = "quadrupleClick"; break;
    case 0x80: s = "multipleClick"; break;
    }
    if (s) zbh_set_str(st, "action", s);
    zbh_reset_set("action", v ? 0 : zbh_reset_ms(d, "action"), "hold"); // pressed: hold unless a click follows
}
static void p_lumi_button(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)cluster;
    const cJSON *cur = zbh_state(d, ep, "action");
    s_btn_hold = cJSON_IsString(cur) && !strcmp(cur->valuestring, "hold");
    zbh_attrs(d, zcl, len, 0xFFFF, cb_btn, st);
    s_btn_hold = false;
}

// Multistate input present value 0x0055
static void cb_sw(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)a;
    if (isnan(v) || attr != 0x0055) return;
    const char *s = NULL;
    switch ((int)v)
    {
    case 0x00: case 0x10: s = "hold"; break;
    case 0x01: s = "singleClick"; break;
    case 0x02: s = "doubleClick"; break;
    case 0x03: s = "tripleClick"; break;
    case 0x11: case 0xFF: s = "release"; break;
    case 0x12: s = "shake"; break;
    default: break;
    }
    if (s) zbh_set_str(st, "action", s);
}
static void p_lumi_switch(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x0055, cb_sw, st);
}

// Curtain motors: analog output present value (float) = position
static void cb_cover(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)attr; (void)a;
    if (isnan(v) || v > 100) return;
    if (zbh_opt_bool(d, "invertCover")) v = 100 - v;
    zbh_set_str(st, "cover", v ? "open" : "closed");
    zbh_set_num(st, "position", v);
}
static void p_lumi_cover(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x0055, cb_cover, st);
}

// Knob (LUMI cluster): 0x0233 rotation angle (float, sign = direction), 0x023A = 3 when released
static void cb_dimmer(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)a;
    if (isnan(v)) return;
    if (attr == 0x0233) zbh_set_str(st, "action", v < 0 ? "rotateLeft" : "rotateRight");
    else if (attr == 0x023A && (int)v == 0x03) zbh_set_str(st, "action", "stop");
}
static void p_lumi_dimmer(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep;
    if (cluster == ZCL_LUMI) zbh_attrs(d, zcl, len, 0xFFFF, cb_dimmer, st);
}

// Cube: analog input present value = rotation angle
static void cb_cube_rotation(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)attr; (void)a;
    if (!isnan(v)) zbh_set_str(st, "action", v < 0 ? "rotateLeft" : "rotateRight");
}
static void p_lumi_cube_rotation(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x0055, cb_cube_rotation, st);
}

// Cube: multistate input present value = movement code
static void cb_cube_movement(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)attr; (void)a;
    if (isnan(v) || v < 0 || v > 0xFFFF) return;
    unsigned x = (unsigned)v;
    const char *s = !x ? "shake" : x == 2 ? "wake" : x == 3 ? "fall" : x >= 512 ? "tap" : x >= 256 ? "slide" : x >= 128 ? "flip" : x >= 64 ? "drop" : NULL;
    if (s) zbh_set_str(st, "action", s);
}
static void p_lumi_cube_movement(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x0055, cb_cube_movement, st);
}

// Vibration sensor (door lock cluster): 0x0055 event, 0x0508 three int16 accelerometer axes.
// "vibration" goes back to false with the generic reset timer (option vibrationResetTimeout, homed resetValue)
static void cb_vibration(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d;
    if (attr == 0x0055 && !isnan(v))
    {
        int x = (int)v;
        if (x >= 1 && x <= 3) zbh_set_str(st, "event", x == 1 ? "vibration" : x == 2 ? "tilt" : "drop");
        if (x == 1) zbh_set_bool(st, "vibration", true);
    }
    else if (attr == 0x0508 && a->vlen >= 6 && a->vlen <= 8)
    {
        double x = (int16_t)(a->val[0] | a->val[1] << 8), y = (int16_t)(a->val[2] | a->val[3] << 8), z = (int16_t)(a->val[4] | a->val[5] << 8);
        zbh_set_num(st, "xAngle", round(atan(x / sqrt(y * y + z * z)) * 180 / M_PI));
        zbh_set_num(st, "yAngle", round(atan(y / sqrt(x * x + z * z)) * 180 / M_PI));
        zbh_set_num(st, "zAngle", round(atan(z / sqrt(x * x + y * y)) * 180 / M_PI));
    }
}
static void p_lumi_vibration(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0xFFFF, cb_vibration, st);
}

const zb_prop_entry_t zb_props_lumi[] = {
    { "lumiData", p_lumi_data, 0xFFFF }, // basic 0xFF01 + 0xFCC0
    { "lumiButtonAction", p_lumi_button, ZCL_ON_OFF },
    { "lumiSwitchAction", p_lumi_switch, ZCL_MULTISTATE_INPUT },
    { "lumiCover", p_lumi_cover, 0x000D },
    { "lumiDimmerAction", p_lumi_dimmer, ZCL_LUMI },
    { "lumiCubeRotation", p_lumi_cube_rotation, ZCL_ANALOG_INPUT },
    { "lumiCubeMovement", p_lumi_cube_movement, ZCL_MULTISTATE_INPUT },
    { "lumiVibration", p_lumi_vibration, 0x0101 },
    { NULL, NULL, 0 },
};

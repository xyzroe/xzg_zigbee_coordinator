// Tuya properties (basic set, homed properties/tuya.cpp semantics)
// Data points are described by option "tuyaDataPoints": {"<dp>":{"name":"..","type":"bool|value|enum|raw",
//   "divider":10,"short":true,"round":true,"invert":true}}; enum labels / min / max come from options[name].
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "handlers_priv.h"

#define TUYA_RAW 0
#define TUYA_BOOL 1
#define TUYA_VALUE 2
#define TUYA_STRING 3
#define TUYA_ENUM 4
#define TUYA_BITMAP 5

static const cJSON *dp_item(const zb_device_t *d, uint8_t dp)
{
    char k[4];
    snprintf(k, sizeof(k), "%u", dp);
    return zbh_opt_sub(d, "tuyaDataPoints", k);
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static void dp_update(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    const cJSON *item = dp_item(d, dp);
    const char *name = str_of(item, "name"), *ty = str_of(item, "type");
    if (!name[0]) return;
    if (!strcmp(ty, "bool"))
    {
        if (n < 1) return;
        bool b = v[0] != 0;
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "invert"))) b = !b;
        const cJSON *en = zbh_opt_sub(d, name, "enum");
        if (cJSON_GetArraySize(en) == 2 && cJSON_IsString(cJSON_GetArrayItem(en, b)))
            zbh_set_str(st, name, cJSON_GetArrayItem(en, b)->valuestring);
        else
            zbh_set_bool(st, name, b);
    }
    else if (!strcmp(ty, "value"))
    {
        if (n != 4) return;
        int32_t raw = (int32_t)zcl_be32(v);
        double x = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "short")) ? (double)(int16_t)raw : (double)raw;
        double div;
        if (!zbh_num(cJSON_GetObjectItemCaseSensitive(item, "divider"), &div) || div == 0) div = 1;
        x /= div;
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "round"))) x = round(x);
        double mn, mx;
        if (zbh_num(zbh_opt_sub(d, name, "min"), &mn) && x < mn) return;
        if (zbh_num(zbh_opt_sub(d, name, "max"), &mx) && x > mx) return;
        if (!strcmp(name, "position"))
        {
            if (zbh_opt_bool(d, "invertCover")) x = 100 - x;
            zbh_set_str(st, "cover", x ? "open" : "closed");
        }
        zbh_set_num(st, name, x);
    }
    else if (!strcmp(ty, "enum"))
    {
        if (n < 1) return;
        const cJSON *en = zbh_opt_sub(d, name, "enum");
        const cJSON *lbl = cJSON_GetArrayItem(en, v[0]);
        const cJSON *t = zbh_opt_sub(d, name, "type");
        if (cJSON_IsString(lbl)) zbh_set_str(st, name, lbl->valuestring);
        else if (cJSON_IsString(t) && !strcmp(t->valuestring, "toggle")) zbh_set_bool(st, name, v[0] != 0);
        else zbh_set_num(st, name, v[0]);
    }
    else if (!strcmp(ty, "raw") && !strncmp(name, "electricity", 11) && n >= 8)
    {
        // electricity[_N]: voltage(2 BE)/10, current(3 BE: 1 pad + 2)/1000, power(3 BE)
        int id = name[11] == '_' ? name[12] - '0' : 0;
        char kv[16], kc[16], kp[16];
        snprintf(kv, sizeof(kv), id ? "voltage_%d" : "voltage", id);
        snprintf(kc, sizeof(kc), id ? "current_%d" : "current", id);
        snprintf(kp, sizeof(kp), id ? "power_%d" : "power", id);
        zbh_set_num(st, kv, ((v[0] << 8) | v[1]) / 10.0);
        zbh_set_num(st, kc, ((v[3] << 8) | v[4]) / 1000.0);
        zbh_set_num(st, kp, (v[6] << 8) | v[7]);
    }
    (void)type;
}

// homed PropertiesTUYA::Data::parseCommand: walks the data points of a 0xEF00 report and calls cb for each
typedef void (*tuya_dp_cb)(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st);
static void tuya_parse(zb_device_t *d, const uint8_t *zcl, uint16_t len, tuya_dp_cb cb, cJSON *st)
{
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f) || !zcl_is_cluster_cmd(&f)) return;
    if (f.cmd != 0x01 && f.cmd != 0x02 && f.cmd != 0x05 && f.cmd != 0x06) return;
    const uint8_t *p = f.payload;
    uint16_t left = f.plen;
    if (left < 2) return;
    p += 2; left -= 2; // sequence number
    while (left >= 4)
    {
        uint8_t dp = p[0], type = p[1];
        uint16_t n = (uint16_t)((p[2] << 8) | p[3]);
        if (n > left - 4) return;
        if (type != TUYA_RAW && type != TUYA_BOOL && type != TUYA_VALUE && type != TUYA_ENUM) return;
        if ((type == TUYA_BOOL || type == TUYA_ENUM) && n != 1) return;
        if (type == TUYA_VALUE && n != 4) return;
        cb(d, dp, type, p + 4, n, st);
        p += 4 + n; left -= 4 + n;
    }
}

static void p_tuya_dp(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_update, st);
}

// ---- thermostat programs (homed Holiday/Daily/MoesThermostatProgram): keys "<type>P<n>Hour|Minute|Temperature" ----
static void prog_set(cJSON *st, const char *type, int n, const char *what, double v)
{
    char k[40];
    snprintf(k, sizeof(k), "%sP%d%s", type, n, what);
    zbh_set_num(st, k, v);
}
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void dp_holiday(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    static const char *const types[] = { "weekday", "holiday" }, *const what[] = { "Hour", "Minute", "Temperature" };
    (void)d; (void)type;
    if ((dp != 0x70 && dp != 0x71) || n < 18) return;
    for (int i = 0; i < 18; i++) prog_set(st, types[dp - 0x70], i / 3 + 1, what[i % 3], v[i]);
}
static void p_tuya_holiday(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_holiday, st);
}

static const char *const s_days[] = { "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday" };
static void dp_daily(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    (void)type;
    const cJSON *list = zbh_opt(d, "programDataPoints");
    int day = -1, i = 0;
    for (const cJSON *it = cJSON_IsArray(list) ? list->child : NULL; it; it = it->next, i++)
        if (cJSON_IsNumber(it) && it->valueint == dp) { day = i; break; }
    if (day < 0 || day > 6) return;
    const char *t = s_days[day];
    switch ((int)zbh_opt_num(d, "programType", 0))
    {
    case 1: // 1 byte day + 6 x (time BE & 0xFFF in minutes, temperature BE & 0xFFF / 10)
        if (n < 25) return;
        for (int k = 0; k < 6; k++)
        {
            uint16_t tm = be16(v + 1 + k * 4) & 0x0FFF;
            prog_set(st, t, k + 1, "Hour", tm / 60);
            prog_set(st, t, k + 1, "Minute", tm % 60);
            prog_set(st, t, k + 1, "Temperature", (be16(v + 3 + k * 4) & 0x0FFF) / 10.0);
        }
        break;
    case 2: // 10 x (time in 10 min steps, temperature BE / 10)
        if (n < 30) return;
        for (int k = 0; k < 10; k++)
        {
            uint8_t tm = v[k * 3], h = tm / 6, m = tm % 6 * 10;
            if (h == 24) h = m = 0;
            prog_set(st, t, k + 1, "Hour", h);
            prog_set(st, t, k + 1, "Minute", m);
            prog_set(st, t, k + 1, "Temperature", be16(v + k * 3 + 1) / 10.0);
        }
        break;
    default: // 1 byte day + transitions x (hour, minute, temperature BE / 10)
    {
        int tr = (int)zbh_opt_num(d, "programTransitions", 4);
        if (tr < 1 || n < 1 + tr * 4) return;
        for (int k = 0; k < tr; k++)
        {
            prog_set(st, t, k + 1, "Hour", v[1 + k * 4]);
            prog_set(st, t, k + 1, "Minute", v[2 + k * 4]);
            prog_set(st, t, k + 1, "Temperature", be16(v + 3 + k * 4) / 10.0);
        }
    }
    }
}
static void p_tuya_daily(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_daily, st);
}

static void dp_moes(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    static const char *const types[] = { "weekday", "saturday", "sunday" }, *const what[] = { "Hour", "Minute", "Temperature" };
    (void)d; (void)type;
    if (dp != 0x65 || n < 36) return;
    for (int i = 0; i < 36; i++)
    {
        double x = (int8_t)v[i]; // homed: static_cast<double>(char)
        prog_set(st, types[i / 12], i / 3 % 4 + 1, what[i % 3], (i + 1) % 3 ? x : x / 2);
    }
}
static void p_tuya_moes(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_moes, st);
}

// ---- LED controller (dp 0x3D raw): "0001001400" + H(BE) S(BE, 0..1000) = color; "0000001400" + L + T = white ----
static void dp_led(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    static const uint8_t color[5] = { 0x00, 0x01, 0x00, 0x14, 0x00 }, white[5] = { 0x00, 0x00, 0x00, 0x14, 0x00 };
    (void)d; (void)type;
    if (dp != 0x3D || n < 9) return;
    if (!memcmp(v, color, 5))
    {
        uint8_t rgb[3];
        zbh_hs_to_rgb(be16(v + 5), be16(v + 7) / 1000.0, rgb);
        cJSON *a = cJSON_CreateArray();
        for (int i = 0; i < 3; i++) cJSON_AddItemToArray(a, cJSON_CreateNumber(rgb[i]));
        cJSON_DeleteItemFromObjectCaseSensitive(st, "color");
        cJSON_AddItemToObject(st, "color", a);
        zbh_set_bool(st, "colorMode", true);
    }
    else if (!memcmp(v, white, 5))
    {
        zbh_set_num(st, "colorTemperature", round((1000 - be16(v + 7)) * 347 / 1000.0 + 153));
        zbh_set_bool(st, "colorMode", false);
    }
}
static void p_tuya_led(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_led, st);
}

// ---- cover motor: dp 2 (position) / 3 (current position), 100 = closed unless invertCover ----
static void dp_cover(zb_device_t *d, uint8_t dp, uint8_t type, const uint8_t *v, uint16_t n, cJSON *st)
{
    if ((dp != 0x02 && dp != 0x03) || type != TUYA_VALUE || n != 4) return;
    int32_t x = (int32_t)zcl_be32(v);
    uint8_t pos = (uint8_t)(zbh_opt_bool(d, "invertCover") ? x : 100 - x);
    zbh_set_str(st, "cover", pos ? "open" : "closed");
    zbh_set_num(st, "position", pos);
}
static void p_tuya_cover_motor(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    tuya_parse(d, zcl, len, dp_cover, st);
}

// Tuya on/off cluster attrs: 0x8001 indicator mode, 0x8002 power on status, 0x8004 switch type (TS0001..)
static void cb_tuya_onoff(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)a;
    if (isnan(v)) return;
    int i = (int)v;
    if (attr == 0x8002)
    {
        static const char *const l[] = { "off", "on", "previous" };
        if (i >= 0 && i < 3) zbh_set_str(st, "powerOnStatus", l[i]);
    }
    else if (attr == 0x8001)
    {
        static const char *const l[] = { "off", "default", "inverted", "on" };
        if (i >= 0 && i < 4) zbh_set_str(st, "indicatorMode", l[i]);
    }
}
static void p_tuya_pon(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x8002, cb_tuya_onoff, st);
}
static void p_tuya_indicator(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x8001, cb_tuya_onoff, st);
}
static void cb_tuya_swtype(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)a; (void)attr;
    static const char *const l[] = { "toggle", "static", "momentary" };
    if (!isnan(v) && v >= 0 && v < 3) zbh_set_str(st, "switchType", l[(int)v]);
}
static void p_tuya_switch_type(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0xD030, cb_tuya_swtype, st);
}
// TS004x scene buttons: on/off cluster cmd 0xFD (click type)
static void p_tuya_button(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)d; (void)ep; (void)cluster;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f) || !zcl_is_cluster_cmd(&f) || f.plen < 1) return;
    if (f.cmd == 0xFD)
    {
        static const char *const l[] = { "singleClick", "doubleClick", "hold" };
        if (f.payload[0] < 3) zbh_set_str(st, "action", l[f.payload[0]]);
    }
    else if (f.cmd == 0xFC)
        zbh_set_str(st, "action", f.payload[0] ? "rotateLeft" : "rotateRight");
}

// TS004F operation mode: on/off attr 0x8004, labels from option operationMode.enum (homed EnumProperty)
static void cb_tuya_opmode(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)attr; (void)a;
    if (isnan(v)) return;
    const cJSON *l = zbh_enum_label(d, "operationMode", (int)v);
    if (cJSON_IsString(l)) zbh_set_str(st, "operationMode", l->valuestring);
    else if (cJSON_IsNumber(l)) zbh_set_num(st, "operationMode", l->valuedouble);
}
static void p_tuya_opmode(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0x8004, cb_tuya_opmode, st);
}

// cover switch (TS130F): window covering attrs 0xF000 event, 0xF001 calibration (0 = on), 0xF002 reverse
static void cb_cover_switch(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)a;
    if (isnan(v)) return;
    int i = (int)v;
    bool inv = zbh_opt_bool(d, "invertCover");
    if (attr == 0xF000)
    {
        if (i == 0) zbh_set_str(st, "event", inv ? "close" : "open");
        else if (i == 1) zbh_set_str(st, "event", "stop");
        else if (i == 2) zbh_set_str(st, "event", inv ? "open" : "close");
    }
    else if (attr == 0xF001) zbh_set_bool(st, "calibration", i == 0);
    else if (attr == 0xF002) zbh_set_bool(st, "reverse", i != 0);
}
static void p_tuya_cover_switch(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0xFFFF, cb_cover_switch, st);
}

// TS004x scene: on/off cmd 0xFD, scene number = payload[2]
static void p_tuya_scene(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)d; (void)ep; (void)cluster;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f) || !zcl_is_cluster_cmd(&f) || f.cmd != 0xFD || f.plen < 3) return;
    zbh_set_num(st, "scene", f.payload[2]);
}

// level control attr 0xF000: 0..1000 -> 0..255
static void cb_tuya_level(zb_device_t *d, uint16_t attr, double v, const zcl_attr_t *a, cJSON *st)
{
    (void)d; (void)attr;
    if (isnan(v) || a->vlen > 2) return;
    zbh_set_num(st, "level", round(v / 1000.0 * 255));
}
static void p_tuya_level(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)ep; (void)cluster;
    zbh_attrs(d, zcl, len, 0xF000, cb_tuya_level, st);
}

// protection thresholds: cluster 0xE001 cmds 0xE6/0xE7, records {dp, protection, threshold BE16}
static void p_tuya_threshold(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    static const struct { uint8_t dp; const char *val, *prot; } m[] = {
        { 0x01, "currentThreshold", "currentProtection" },     { 0x03, "voltageHigh", "voltageProtectionHigh" },
        { 0x04, "voltageLow", "voltageProtectionLow" },        { 0x05, "temperatureThreshold", "temperatureProtection" },
        { 0x07, "powerThreshold", "powerProtection" },
    };
    (void)d; (void)ep; (void)cluster;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f) || !zcl_is_cluster_cmd(&f) || (f.cmd != 0xE6 && f.cmd != 0xE7)) return;
    for (int i = 0; i + 3 < f.plen; i += 4)
    {
        const uint8_t *r = f.payload + i;
        for (size_t k = 0; k < sizeof(m) / sizeof(m[0]); k++)
            if (m[k].dp == r[0])
            {
                zbh_set_num(st, m[k].val, be16(r + 2));
                zbh_set_bool(st, m[k].prot, r[1] != 0);
            }
    }
}

// ---- IR blaster (TS1201): code transfer on cluster 0xED00 (homed PropertiesTUYA::IRCode) ----
// One transfer at a time (like the single homed property per device): the message to send (set by the
// tuyaIRCode action) and the buffer of a learned code.
static struct { uint64_t ieee; char *msg; uint16_t msg_len; uint8_t *buf; uint32_t len, have; } s_ir;

void zb_tuya_ir_message(const zb_device_t *d, const char *msg)
{
    free(s_ir.msg);
    s_ir.msg = strdup(msg);
    s_ir.msg_len = s_ir.msg ? (uint16_t)strlen(s_ir.msg) : 0;
    s_ir.ieee = d->ieee;
}

static int ir_send(zb_device_t *d, uint8_t ep, uint16_t cluster, uint8_t tsn, uint8_t cmd, const uint8_t *pl, uint16_t n)
{
    uint8_t buf[96];
    uint16_t len = zcl_build_cmd(buf, sizeof(buf), true, 0, tsn, cmd, pl, n);
    return len ? zbh_send_raw(d, ep, cluster, buf, len) : -1;
}

static void b64(const uint8_t *in, uint32_t n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t o = 0;
    for (uint32_t i = 0; i < n; i += 3)
    {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[v >> 18 & 63];
        out[o++] = t[v >> 12 & 63];
        out[o++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

#define IR_CHUNK 0x38
#define IR_MAX 4096
static void p_tuya_ir(zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    (void)cluster;
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f) || !zcl_is_cluster_cmd(&f)) return;
    const uint8_t *p = f.payload;
    uint16_t n = f.plen;
    uint8_t pl[8 + IR_CHUNK + 2];
    switch (f.cmd)
    {
    case 0x00: // device starts sending a learned code: {seq(2), length LE32, ...}
    {
        if (n < 16 || n + 1 > sizeof(pl)) return;
        uint32_t total = (uint32_t)p[2] | (uint32_t)p[3] << 8 | (uint32_t)p[4] << 16 | (uint32_t)p[5] << 24;
        free(s_ir.buf);
        s_ir.buf = NULL;
        s_ir.have = 0;
        s_ir.len = total <= IR_MAX ? total : 0;
        s_ir.ieee = d->ieee;
        pl[0] = 0;
        memcpy(pl + 1, p, n);
        ir_send(d, ep, ZCL_TUYA_IR_DATA, f.tsn, 0x01, pl, (uint16_t)(n + 1));
        memcpy(pl, p, 2);
        memset(pl + 2, 0, 4);
        pl[6] = IR_CHUNK;
        ir_send(d, ep, ZCL_TUYA_IR_DATA, f.tsn, 0x02, pl, 7);
        break;
    }
    case 0x02: // device requests a chunk of our message: {seq(2), position LE32, size}
    {
        if (n < 7 || s_ir.ieee != d->ieee || !s_ir.msg) return;
        uint32_t pos = (uint32_t)p[2] | (uint32_t)p[3] << 8 | (uint32_t)p[4] << 16 | (uint32_t)p[5] << 24;
        uint8_t size = p[n - 1], crc = 0, cnt = 0;
        if (size > IR_CHUNK) size = IR_CHUNK;
        if (pos < s_ir.msg_len) cnt = (uint8_t)(s_ir.msg_len - pos < size ? s_ir.msg_len - pos : size);
        pl[0] = 0;
        memcpy(pl + 1, p, 6);
        pl[7] = cnt;
        for (int i = 0; i < cnt; i++) crc += (uint8_t)(pl[8 + i] = (uint8_t)s_ir.msg[pos + i]);
        pl[8 + cnt] = crc;
        ir_send(d, ep, ZCL_TUYA_IR_DATA, f.tsn, 0x03, pl, (uint16_t)(9 + cnt));
        break;
    }
    case 0x03: // chunk of a learned code: {0, seq(2), position LE32, size, data, crc}
    {
        if (n < 9 || s_ir.ieee != d->ieee || !s_ir.len) return;
        uint8_t cnt = p[7], crc = 0;
        if (8u + cnt + 1 > n) return;
        for (int i = 0; i < cnt; i++) crc += p[8 + i];
        if (crc != p[n - 1]) return;
        uint32_t pos = (uint32_t)p[3] | (uint32_t)p[4] << 8 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 24;
        if (s_ir.have + cnt > s_ir.len) return;
        if (!s_ir.buf && !(s_ir.buf = malloc(s_ir.len))) return;
        memcpy(s_ir.buf + s_ir.have, p + 8, cnt);
        s_ir.have += cnt;
        pos += cnt;
        if (pos >= s_ir.len)
        {
            pl[0] = 0;
            memcpy(pl + 1, p + 1, 2);
            pl[3] = pl[4] = 0;
            ir_send(d, ep, ZCL_TUYA_IR_DATA, f.tsn, 0x04, pl, 5);
            break;
        }
        memcpy(pl, p + 1, 2);
        pl[2] = (uint8_t)pos; pl[3] = (uint8_t)(pos >> 8); pl[4] = (uint8_t)(pos >> 16); pl[5] = (uint8_t)(pos >> 24);
        pl[6] = IR_CHUNK;
        ir_send(d, ep, ZCL_TUYA_IR_DATA, f.tsn, 0x02, pl, 7);
        break;
    }
    case 0x05: // transfer done: stop learning, publish the code (base64)
    {
        static const char study[] = "{\"study\":1}";
        ir_send(d, ep, ZCL_TUYA_IR_CONTROL, f.tsn, 0x00, (const uint8_t *)study, sizeof(study) - 1);
        if (s_ir.ieee != d->ieee) return;
        char *out = malloc(s_ir.have / 3 * 4 + 8);
        if (!out) return;
        b64(s_ir.buf ? s_ir.buf : (const uint8_t *)"", s_ir.have, out);
        zbh_set_str(st, "irCode", out);
        free(out);
        free(s_ir.buf);
        s_ir.buf = NULL;
        s_ir.len = s_ir.have = 0;
        break;
    }
    }
}

const zb_prop_entry_t zb_props_tuya[] = {
    { "tuyaDataPoints", p_tuya_dp, ZCL_TUYA },
    { "tuyaPowerOnStatus", p_tuya_pon, ZCL_ON_OFF },
    { "tuyaIndicatorMode", p_tuya_indicator, ZCL_ON_OFF },
    { "tuyaSwitchType", p_tuya_switch_type, ZCL_TUYA_SWITCH_MODE },
    { "tuyaButtonAction", p_tuya_button, ZCL_ON_OFF },
    { "tuyaCoverMotor", p_tuya_cover_motor, ZCL_TUYA },
    { "tuyaDailyThermostatProgram", p_tuya_daily, ZCL_TUYA },
    { "tuyaHolidayThermostatProgram", p_tuya_holiday, ZCL_TUYA },
    { "tuyaMoesThermostatProgram", p_tuya_moes, ZCL_TUYA },
    { "tuyaLedController", p_tuya_led, ZCL_TUYA },
    { "tuyaOperationMode", p_tuya_opmode, ZCL_ON_OFF },
    { "tuyaCoverSwitch", p_tuya_cover_switch, ZCL_WINDOW_COVERING },
    { "tuyaButtonScene", p_tuya_scene, ZCL_ON_OFF },
    { "tuyaLevel", p_tuya_level, ZCL_LEVEL },
    { "tuyaThreshold", p_tuya_threshold, ZCL_TUYA_SWITCH_MODE },
    { "tuyaIRCode", p_tuya_ir, ZCL_TUYA_IR_DATA },
    { NULL, NULL, 0 },
};

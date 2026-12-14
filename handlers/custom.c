// User defined properties and actions from the device options "customAttributes" / "customCommands"
// ("_<ep>" variants win), homed PropertiesCustom / ActionsCustom (properties/other.cpp, actions/other.cpp,
// DeviceList::setupEndpoint). customAttributes.<key> = {clusterId, attributeId, dataType, type (bool|value|enum|
// time|string), divider, offset, manufacturerCode, action, reporting}; customCommands.<key> = {clusterId,
// manufacturerCode, action}: the command id is the index in option[<key>].enum.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"

static const char *const s_types[] = { "bool", "value", "enum", "time", "string", NULL };

static double num(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}
static int type_of(const cJSON *o)
{
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "type");
    for (int i = 0; cJSON_IsString(t) && s_types[i]; i++)
        if (!strcmp(t->valuestring, s_types[i])) return i;
    return -1;
}
static double divider(const cJSON *o) { double v = num(o, "divider", 0); return v > 0 ? v : 1; }

// fixed size of a numeric ZCL data type (homed zclDataSize), 0 = not numeric
static int dt_size(uint8_t dt)
{
    switch (dt)
    {
    case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: return 1;
    case 0x19: case 0x21: case 0x29: case 0x31: return 2;
    case 0x1a: case 0x22: case 0x2a: return 3;
    case 0x1b: case 0x23: case 0x2b: case 0x39: case 0xe2: return 4;
    case 0x1c: case 0x24: case 0x2c: return 5;
    case 0x1d: case 0x25: case 0x2d: return 6;
    case 0x1e: case 0x26: case 0x2e: return 7;
    case 0x1f: case 0x27: case 0x2f: case 0x3a: return 8;
    }
    return 0;
}
static bool dt_signed(uint8_t dt) { return dt >= 0x28 && dt <= 0x2f; }

// value of the configured data type from the attribute bytes (zero padded as homed does)
static bool decode(uint8_t dt, const uint8_t *p, uint16_t n, double *out)
{
    uint8_t b[8] = { 0 };
    memcpy(b, p, n < 8 ? n : 8);
    int sz = dt_size(dt);
    if (!sz) return false;
    if (dt == 0x39) { float f; memcpy(&f, b, 4); *out = f; return true; }  // little endian hosts (ESP32, x86)
    if (dt == 0x3a) { double v; memcpy(&v, b, 8); *out = v; return true; }
    uint64_t u = 0;
    for (int i = sz - 1; i >= 0; i--) u = u << 8 | b[i];
    if (dt_signed(dt) && sz < 8 && (u >> (sz * 8 - 1) & 1)) u |= ~0ULL << (sz * 8);
    *out = dt_signed(dt) ? (double)(int64_t)u : (double)u;
    return true;
}

typedef struct { zb_device_t *d; const char *key; const cJSON *o; cJSON *st; } attr_ctx_t;
static void attr_cb(const zcl_attr_t *a, void *arg)
{
    attr_ctx_t *c = arg;
    if (a->id != (uint16_t)num(c->o, "attributeId", -1)) return;
    uint8_t dt = (uint8_t)num(c->o, "dataType", 0);
    double off = num(c->o, "offset", 0), v = 0;
    int t = type_of(c->o);
    if (t == 4)
    {
        char s[64];
        if (zcl_value_str(a->type, a->val, a->vlen, s, sizeof(s))) zbh_set_str(c->st, c->key, s);
        return;
    }
    if (!decode(dt, a->val, a->vlen, &v)) return;
    char s[8];
    switch (t)
    {
    case 0: zbh_set_bool(c->st, c->key, v != 0); break;
    case 1: zbh_set_num(c->st, c->key, v / divider(c->o) + off); break;
    case 2: zbh_set_enum(c->d, c->st, c->key, c->key, (int)v + (int)off); break;
    case 3:
        snprintf(s, sizeof(s), "%02d:%02d", (int)v / 3600 % 100, (int)v % 3600 / 60);
        zbh_set_str(c->st, c->key, s);
        break;
    }
}

bool zbh_custom_any(const zb_device_t *d)
{
    return cJSON_IsObject(zbh_opt(d, "customAttributes")) || cJSON_IsObject(zbh_opt(d, "customCommands"));
}

void zbh_custom_rx(zb_device_t *d, uint16_t cluster, const uint8_t *zcl, uint16_t len, cJSON *st)
{
    zcl_frame_t f;
    if (!zcl_parse(zcl, len, &f)) return;
    const cJSON *it;
    cJSON_ArrayForEach(it, zbh_opt(d, "customCommands"))
        if (zcl_is_cluster_cmd(&f) && (uint16_t)num(it, "clusterId", -1) == cluster) zbh_set_enum(d, st, it->string, it->string, f.cmd);
    if (zcl_is_cluster_cmd(&f) || (f.cmd != ZCL_CMD_REPORT && f.cmd != ZCL_CMD_READ_RSP)) return;
    cJSON_ArrayForEach(it, zbh_opt(d, "customAttributes"))
    {
        if ((uint16_t)num(it, "clusterId", -1) != cluster || !num(it, "dataType", 0)) continue;
        attr_ctx_t c = { d, it->string, it, st };
        zcl_foreach_attr(&f, attr_cb, &c);
    }
}

// option entry of the custom action `key` with "action": true, NULL if none
const cJSON *zbh_custom_action(const zb_device_t *d, const char *key, bool *command)
{
    const char *kind[] = { "customAttributes", "customCommands" };
    for (int i = 0; i < 2; i++)
    {
        const cJSON *o = cJSON_GetObjectItemCaseSensitive(zbh_opt(d, kind[i]), key);
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "action"))) continue;
        if (!i && !num(o, "dataType", 0)) continue;
        *command = i == 1;
        return o;
    }
    return NULL;
}

int zbh_custom_set(zb_device_t *d, uint8_t ep, const char *key, const cJSON *o, bool command, const cJSON *v)
{
    uint16_t cluster = (uint16_t)num(o, "clusterId", 0), manuf = (uint16_t)num(o, "manufacturerCode", 0);
    if (command)
    {
        int i = zbh_enum_opt_index(d, key, v);
        return i < 0 || i > 255 ? -1 : zbh_send_cmd(d, ep, cluster, manuf, (uint8_t)i, NULL, 0);
    }
    uint8_t dt = (uint8_t)num(o, "dataType", 0);
    double off = num(o, "offset", 0), x = 0;
    int h = 0, m = 0;
    switch (type_of(o))
    {
    case 0: x = cJSON_IsTrue(v) || (cJSON_IsNumber(v) && v->valuedouble != 0) ? 1 : 0; break;
    case 1: if (!zbh_num(v, &x)) return -1; x = (x - off) * divider(o); break;
    case 2: { int i = zbh_enum_opt_index(d, key, v); if (i < 0) return -1; x = i - (int)off; break; }
    case 3: if (!cJSON_IsString(v) || sscanf(v->valuestring, "%d:%d", &h, &m) < 1) return -1; x = h * 3600 + m * 60; break;
    default: return -1;
    }
    uint8_t b[8];
    int sz = dt_size(dt);
    if (!sz) return -1;
    if (dt == 0x39) { float f = (float)x; memcpy(b, &f, 4); }
    else if (dt == 0x3a) memcpy(b, &x, 8);
    else { uint64_t u = (uint64_t)(int64_t)round(x); for (int i = 0; i < sz; i++) b[i] = (uint8_t)(u >> (8 * i)); }
    return zbh_send_write(d, ep, cluster, manuf, (uint16_t)num(o, "attributeId", 0), dt, b, (uint16_t)sz);
}

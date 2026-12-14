// Tuya actions (basic set, homed actions/tuya.cpp)
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "handlers_priv.h"

static int dp_send(zb_device_t *d, uint8_t ep, uint8_t cmd, uint8_t dp, uint8_t type, const uint8_t *val, uint8_t n)
{
    uint8_t pl[6 + 64];
    if (n > sizeof(pl) - 6) return -1;
    uint8_t seq = zbh_tsn();
    pl[0] = 0; pl[1] = seq; pl[2] = dp; pl[3] = type; pl[4] = 0; pl[5] = n;
    memcpy(pl + 6, val, n);
    return zbh_send_cmd(d, ep, ZCL_TUYA, 0, cmd, pl, (uint16_t)(6 + n));
}

// key (full, e.g. "status_2" or "temperature") -> dp item with "name"==key and "action":true
static int a_tuya_dp(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    const char *name = zb_handlers_cur_key();
    const cJSON *map = zbh_opt(d, "tuyaDataPoints");
    uint8_t cmd = zbh_opt_bool(d, "tuyaCustomCommand") ? 0x04 : 0x00;
    if (!cJSON_IsObject(map)) return -1;
    for (const cJSON *it = map->child; it; it = it->next)
    {
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(it, "name"), *t = cJSON_GetObjectItemCaseSensitive(it, "type");
        if (!cJSON_IsString(n) || strcmp(n->valuestring, name) || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "action")) || !cJSON_IsString(t))
            continue;
        int dp = atoi(it->string);
        if (dp <= 0 || dp > 255) return -1;
        bool inv = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "invert"));
        if (!strcmp(t->valuestring, "bool"))
        {
            const cJSON *en = zbh_opt_sub(d, name, "enum");
            int b = -1;
            if (cJSON_IsString(v))
            {
                for (int i = 0; i < cJSON_GetArraySize(en); i++)
                    if (cJSON_IsString(cJSON_GetArrayItem(en, i)) && !strcmp(cJSON_GetArrayItem(en, i)->valuestring, v->valuestring)) b = i;
                if (b < 0 && !strcmp(v->valuestring, "on")) b = 1;
                if (b < 0 && !strcmp(v->valuestring, "off")) b = 0;
                if (b < 0 && !strcmp(v->valuestring, "toggle") && d->state)
                {
                    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(d->state, name);
                    b = cJSON_IsString(cur) && !strcmp(cur->valuestring, "on") ? 0 : 1;
                    inv = false;
                }
            }
            else
            {
                double x;
                if (zbh_num(v, &x)) b = x != 0;
            }
            if (b < 0) return -1;
            if (inv) b = !b;
            uint8_t val = (uint8_t)b;
            return dp_send(d, ep, cmd, (uint8_t)dp, 1, &val, 1);
        }
        if (!strcmp(t->valuestring, "value"))
        {
            double x, mn, mx, div, off = 0, adiv;
            if (!zbh_num(v, &x)) return -1;
            if (zbh_num(zbh_opt_sub(d, name, "min"), &mn) && x < mn) x = mn;
            if (zbh_num(zbh_opt_sub(d, name, "max"), &mx) && x > mx) x = mx;
            if (!zbh_num(cJSON_GetObjectItemCaseSensitive(it, "divider"), &div)) div = 1;
            if (!zbh_num(cJSON_GetObjectItemCaseSensitive(it, "actionDivider"), &adiv)) adiv = 1;
            zbh_num(cJSON_GetObjectItemCaseSensitive(it, "offset"), &off);
            int32_t r = (int32_t)round((x - off) * div * adiv);
            uint8_t b[4] = { (uint8_t)((uint32_t)r >> 24), (uint8_t)((uint32_t)r >> 16), (uint8_t)((uint32_t)r >> 8), (uint8_t)r };
            return dp_send(d, ep, cmd, (uint8_t)dp, 2, b, 4);
        }
        if (!strcmp(t->valuestring, "enum"))
        {
            const cJSON *en = zbh_opt_sub(d, name, "enum");
            int idx = -1;
            if (cJSON_IsString(v))
            {
                for (int i = 0; i < cJSON_GetArraySize(en); i++)
                    if (cJSON_IsString(cJSON_GetArrayItem(en, i)) && !strcmp(cJSON_GetArrayItem(en, i)->valuestring, v->valuestring)) idx = i;
            }
            else if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint < 256)
                idx = v->valueint;
            else if (cJSON_IsBool(v))
                idx = cJSON_IsTrue(v);
            if (idx < 0) return -1;
            uint8_t val = (uint8_t)idx;
            return dp_send(d, ep, cmd, (uint8_t)dp, 4, &val, 1);
        }
        return -1;
    }
    return -1;
}

static int a_tuya_write_enum(zb_device_t *d, uint8_t ep, const cJSON *v, uint16_t cluster, uint16_t attr, const char *const *l)
{
    int i = zbh_enum_index(v, l);
    if (i < 0) return -1;
    uint8_t b = (uint8_t)i;
    return zbh_send_write(d, ep, cluster, 0, attr, 0x30, &b, 1);
}
static int a_tuya_pon(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const l[] = { "off", "on", "previous", NULL };
    return a_tuya_write_enum(d, ep, v, ZCL_ON_OFF, 0x8002, l);
}
static int a_tuya_indicator(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const l[] = { "off", "default", "inverted", "on", NULL };
    return a_tuya_write_enum(d, ep, v, ZCL_ON_OFF, 0x8001, l);
}
static int a_tuya_switch_type(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const l[] = { "toggle", "static", "momentary", NULL };
    return a_tuya_write_enum(d, ep, v, ZCL_TUYA_SWITCH_MODE, 0xD030, l);
}

// TS004F operation mode: on/off attr 0x8004, value index in option operationMode.enum (homed EnumAction)
static int a_tuya_opmode(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    int i = zbh_enum_opt_index(d, "operationMode", v);
    if (i < 0) return -1;
    uint8_t b = (uint8_t)i;
    return zbh_send_write(d, ep, ZCL_ON_OFF, 0, 0x8004, 0x30, &b, 1);
}

// ---- thermostat programs: keys "<type>P<n>Hour|Minute|Temperature" ----
// homed keeps the edited program in the action (m_data, reloaded from the property after a device report);
// here the current state is the base and the new value is stored back into it, so several keys in a row
// build up one program.
static double prog_get(zb_device_t *d, uint8_t ep, const char *type, int n, const char *what, double def)
{
    char k[40];
    double v;
    snprintf(k, sizeof(k), "%sP%d%s", type, n, what);
    return zbh_num(zbh_state(d, ep, k), &v) ? v : def;
}
// key -> type index in types[]; false when the key is not "<type>P<n>(Hour|Minute|Temperature)"
static int prog_type(const char *key, const char *const *types)
{
    const char *p = strchr(key, 'P');
    if (!p || !isdigit((unsigned char)p[1])) return -1;
    const char *w = p + 1;
    while (isdigit((unsigned char)*w)) w++;
    if (strcmp(w, "Hour") && strcmp(w, "Minute") && strcmp(w, "Temperature")) return -1;
    for (int i = 0; types[i]; i++)
        if (strlen(types[i]) == (size_t)(p - key) && !strncmp(types[i], key, (size_t)(p - key))) return i;
    return -1;
}
// store the new value into the state (key as published: "<key>_<ep>" if present)
static bool prog_store(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return false;
    if (!d->state) d->state = cJSON_CreateObject();
    const char *key = zb_handlers_cur_key();
    char k[48];
    snprintf(k, sizeof(k), "%s_%u", key, ep);
    if (!cJSON_GetObjectItemCaseSensitive(d->state, k)) snprintf(k, sizeof(k), "%s", key);
    zbh_set_num(d->state, k, x);
    return true;
}

static int a_tuya_holiday(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const types[] = { "weekday", "holiday", NULL };
    int t = prog_type(zb_handlers_cur_key(), types);
    if (t < 0 || !prog_store(d, ep, v)) return -1;
    uint8_t pl[18];
    for (int i = 0; i < 6; i++)
    {
        pl[i * 3] = (uint8_t)prog_get(d, ep, types[t], i + 1, "Hour", i * 4);
        pl[i * 3 + 1] = (uint8_t)prog_get(d, ep, types[t], i + 1, "Minute", 0);
        pl[i * 3 + 2] = (uint8_t)prog_get(d, ep, types[t], i + 1, "Temperature", 21);
    }
    return dp_send(d, ep, 0x00, (uint8_t)(0x70 + t), 0, pl, sizeof(pl));
}

static const char *const s_days[] = { "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday", NULL };
static int a_tuya_daily(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    int t = prog_type(zb_handlers_cur_key(), s_days);
    if (t < 0 || !prog_store(d, ep, v)) return -1;
    const char *day = s_days[t];
    const cJSON *dps = zbh_opt(d, "programDataPoints");
    int dp = cJSON_IsNumber(cJSON_GetArrayItem(dps, t)) ? cJSON_GetArrayItem(dps, t)->valueint : 0;
    uint8_t pl[64];
    int n = 0;
    switch ((int)zbh_opt_num(d, "programType", 0))
    {
    case 1:
        pl[n++] = (uint8_t)(t + 1);
        for (int i = 0; i < 6; i++)
        {
            uint16_t tm = (uint16_t)(0xA000 | (uint16_t)(prog_get(d, ep, day, i + 1, "Hour", i * 4) * 60 + prog_get(d, ep, day, i + 1, "Minute", 0)));
            uint16_t te = (uint16_t)(0x4000 | (uint16_t)round(prog_get(d, ep, day, i + 1, "Temperature", 21) * 10));
            pl[n++] = (uint8_t)(tm >> 8); pl[n++] = (uint8_t)tm;
            pl[n++] = (uint8_t)(te >> 8); pl[n++] = (uint8_t)te;
        }
        break;
    case 2:
    {
        // day mask by the device's programMode data point ("7+0" all days, "5+2" working days together)
        const cJSON *mode = zbh_state(d, ep, "programMode");
        const char *m = cJSON_IsString(mode) ? mode->valuestring : "";
        if (!strcmp(m, "7+0")) pl[n++] = 0x7F;
        else if (!strcmp(m, "5+2") && t < 5) pl[n++] = 0x1F;
        else pl[n++] = (uint8_t)(1 << t);
        for (int i = 0; i < 10; i++)
        {
            int h = (int)prog_get(d, ep, day, i + 1, "Hour", 0), mi = (int)prog_get(d, ep, day, i + 1, "Minute", 0);
            uint16_t te = (uint16_t)round(prog_get(d, ep, day, i + 1, "Temperature", 21) * 10);
            pl[n++] = (uint8_t)(h || mi >= 10 ? (h * 60 + mi) / 10 : 144);
            pl[n++] = (uint8_t)(te >> 8); pl[n++] = (uint8_t)te;
        }
        dp = 0x6A;
        break;
    }
    default:
    {
        int tr = (int)zbh_opt_num(d, "programTransitions", 4);
        if (tr < 1 || tr > 15) return -1;
        pl[n++] = (uint8_t)(t + 1);
        for (int i = 0; i < tr; i++)
        {
            uint16_t te = (uint16_t)round(prog_get(d, ep, day, i + 1, "Temperature", 21) * 10);
            pl[n++] = (uint8_t)prog_get(d, ep, day, i + 1, "Hour", i * (24 / tr));
            pl[n++] = (uint8_t)prog_get(d, ep, day, i + 1, "Minute", 0);
            pl[n++] = (uint8_t)(te >> 8); pl[n++] = (uint8_t)te;
        }
    }
    }
    if (dp <= 0 || dp > 255) return -1;
    return dp_send(d, ep, 0x00, (uint8_t)dp, 0, pl, (uint8_t)n);
}

static int a_tuya_moes(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const types[] = { "weekday", "saturday", "sunday", NULL };
    if (prog_type(zb_handlers_cur_key(), types) < 0 || !prog_store(d, ep, v)) return -1;
    uint8_t pl[36];
    for (int i = 0; i < 12; i++)
    {
        const char *t = types[i / 4];
        pl[i * 3] = (uint8_t)prog_get(d, ep, t, i % 4 + 1, "Hour", i % 4 * 6);
        pl[i * 3 + 1] = (uint8_t)prog_get(d, ep, t, i % 4 + 1, "Minute", 0);
        pl[i * 3 + 2] = (uint8_t)((int)prog_get(d, ep, t, i % 4 + 1, "Temperature", 21) * 2);
    }
    return dp_send(d, ep, 0x00, 0x65, 0, pl, sizeof(pl));
}

// LED controller dp 0x3D: color -> "0001001400" H S L, colorTemperature -> "0000001400" L T (level from state)
static int a_tuya_led(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    const char *key = zb_handlers_cur_key();
    double lv;
    if (!zbh_num(zbh_state(d, ep, "level"), &lv)) lv = 255;
    uint16_t level = (uint16_t)round(lv * 1000 / 255);
    uint8_t pl[11] = { 0x00, 0x01, 0x00, 0x14, 0x00 };
    if (!strcmp(key, "color"))
    {
        double r, g, b, h, s;
        if (cJSON_GetArraySize(v) < 3 || !zbh_num(cJSON_GetArrayItem(v, 0), &r) || !zbh_num(cJSON_GetArrayItem(v, 1), &g) ||
            !zbh_num(cJSON_GetArrayItem(v, 2), &b))
            return -1;
        uint8_t rgb[3] = { (uint8_t)r, (uint8_t)g, (uint8_t)b };
        zbh_rgb_to_hs(rgb, &h, &s);
        uint16_t hh = (uint16_t)round(h), ss = (uint16_t)round(s * 1000);
        pl[5] = (uint8_t)(hh >> 8); pl[6] = (uint8_t)hh;
        pl[7] = (uint8_t)(ss >> 8); pl[8] = (uint8_t)ss;
        pl[9] = (uint8_t)(level >> 8); pl[10] = (uint8_t)level;
        return dp_send(d, ep, 0x00, 0x3D, 0, pl, 11);
    }
    double ct;
    if (!zbh_num(v, &ct)) return -1;
    uint16_t t = (uint16_t)round(1000 - (ct - 153) * 1000 / 347);
    pl[1] = 0x00;
    pl[5] = (uint8_t)(level >> 8); pl[6] = (uint8_t)level;
    pl[7] = (uint8_t)(t >> 8); pl[8] = (uint8_t)t;
    return dp_send(d, ep, 0x00, 0x3D, 0, pl, 9);
}

// cover motor: "cover" open/stop/close -> dp 1 enum, "position" -> dp 2 value (100 = closed unless invertCover)
static int a_tuya_cover_motor(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    if (!strcmp(zb_handlers_cur_key(), "cover"))
    {
        static const char *const fw[] = { "open", "stop", "close", NULL }, *const rev[] = { "close", "stop", "open", NULL };
        if (!cJSON_IsString(v)) return -1;
        int i = zbh_enum_index(v, zbh_opt_bool(d, "invertCover") != zbh_opt_bool(d, "invertControls") ? rev : fw);
        if (i < 0) return -1;
        uint8_t b = (uint8_t)i;
        return dp_send(d, ep, 0x00, 0x01, 4, &b, 1);
    }
    double x;
    if (!zbh_num(v, &x)) return -1;
    uint32_t p = x < 0 ? 0 : x > 100 ? 100 : (uint32_t)x;
    if (!zbh_opt_bool(d, "invertCover")) p = 100 - p;
    uint8_t b[4] = { 0, 0, 0, (uint8_t)p };
    return dp_send(d, ep, 0x00, 0x02, 2, b, 4);
}

// cover switch: calibration (0xF001, 0 = on), reverse (0xF002)
static int a_tuya_cover_switch(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    bool cal = !strcmp(zb_handlers_cur_key(), "calibration");
    uint8_t b = cal ? (x ? 0 : 1) : (x ? 1 : 0);
    return zbh_send_write(d, ep, ZCL_WINDOW_COVERING, 0, cal ? 0xF001 : 0xF002, 0x30, &b, 1);
}

// level control cmd 0xF0: level 0..255 -> 0..1000 LE, transition 100 LE
static int a_tuya_level(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    uint16_t l = (uint16_t)round((int)x / 255.0 * 1000);
    uint8_t pl[4] = { (uint8_t)l, (uint8_t)(l >> 8), 100, 0 };
    return zbh_send_cmd(d, ep, ZCL_LEVEL, 0, 0xF0, pl, 4);
}

// protection thresholds (cluster 0xE001): value and its protection flag are sent together
static int a_tuya_threshold(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const keys[] = { "currentThreshold", "currentProtection", "voltageHigh", "voltageProtectionHigh", "voltageLow",
                                        "voltageProtectionLow", "temperatureThreshold", "temperatureProtection", "powerThreshold", "powerProtection", NULL };
    static const uint8_t dps[] = { 0x01, 0x03, 0x04, 0x05, 0x07 }, cmds[] = { 0xE7, 0xE7, 0xE7, 0xE6, 0xE6 };
    const char *key = zb_handlers_cur_key();
    int i = 0;
    while (keys[i] && strcmp(keys[i], key)) i++;
    if (!keys[i]) return -1;
    double val, prot;
    if (i % 2)
    {
        if (!zbh_num(v, &prot) || !zbh_num(zbh_state(d, ep, keys[i - 1]), &val)) return -1;
    }
    else
    {
        if (!zbh_num(v, &val)) return -1;
        const cJSON *p = zbh_state(d, ep, keys[i + 1]);
        if (!zbh_num(p, &prot)) prot = 1;
    }
    uint16_t th = (uint16_t)(int)val;
    if (!th) return -1;
    uint8_t pl[4] = { dps[i / 2], (uint8_t)(prot ? 1 : 0), (uint8_t)(th >> 8), (uint8_t)th };
    return zbh_send_cmd(d, ep, ZCL_TUYA_SWITCH_MODE, 0, cmds[i / 2], pl, 4);
}

// IR blaster: announce a message (JSON with the base64 key code) the device then fetches in chunks
static int a_tuya_ir_code(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    if (!cJSON_IsString(v) || !v->valuestring[0]) return -1;
    cJSON *o = cJSON_CreateObject(), *k = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "delay", 300);
    cJSON_AddNumberToObject(k, "freq", 38000);
    cJSON_AddStringToObject(k, "key_code", v->valuestring);
    cJSON_AddNumberToObject(k, "num", 1);
    cJSON_AddNumberToObject(k, "type", 1);
    cJSON_AddItemToObject(o, "key1", k);
    cJSON_AddNumberToObject(o, "key_num", 1);
    char *msg = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!msg) return -1;
    uint32_t n = (uint32_t)strlen(msg);
    zb_tuya_ir_message(d, msg);
    cJSON_free(msg);
    uint8_t pl[16] = { 0, 0, (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24), 0, 0, 0, 0, 0x04, 0xE0, 0x01, 0x02, 0, 0 };
    return zbh_send_cmd(d, ep, ZCL_TUYA_IR_DATA, 0, 0x00, pl, sizeof(pl));
}
static int a_tuya_ir_learn(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    const char *m = x ? "{\"study\":0}" : "{\"study\":1}";
    return zbh_send_cmd(d, ep, ZCL_TUYA_IR_CONTROL, 0, 0x00, (const uint8_t *)m, (uint16_t)strlen(m));
}

const zb_action_entry_t zb_actions_tuya[] = {
    { "tuyaDataPoints", a_tuya_dp, ZCL_TUYA, "*" }, // any key listed in option tuyaDataPoints (full key incl. "_N")
    { "tuyaPowerOnStatus", a_tuya_pon, ZCL_ON_OFF, "powerOnStatus" },
    { "tuyaIndicatorMode", a_tuya_indicator, ZCL_ON_OFF, "indicatorMode" },
    { "tuyaSwitchType", a_tuya_switch_type, ZCL_TUYA_SWITCH_MODE, "switchType" },
    { "tuyaOperationMode", a_tuya_opmode, ZCL_ON_OFF, "operationMode" },
    { "tuyaCoverMotor", a_tuya_cover_motor, ZCL_TUYA, "cover|position" },
    { "tuyaDailyThermostatProgram", a_tuya_daily, ZCL_TUYA, "mondayP*|tuesdayP*|wednesdayP*|thursdayP*|fridayP*|saturdayP*|sundayP*" },
    { "tuyaHolidayThermostatProgram", a_tuya_holiday, ZCL_TUYA, "weekdayP*|holidayP*" },
    { "tuyaMoesThermostatProgram", a_tuya_moes, ZCL_TUYA, "weekdayP*|saturdayP*|sundayP*" },
    { "tuyaLedController", a_tuya_led, ZCL_TUYA, "color|colorTemperature" },
    { "tuyaCoverSwitch", a_tuya_cover_switch, ZCL_WINDOW_COVERING, "calibration|reverse" },
    { "tuyaLevel", a_tuya_level, ZCL_LEVEL, "level" },
    { "tuyaThreshold", a_tuya_threshold, ZCL_TUYA_SWITCH_MODE,
      "currentThreshold|currentProtection|voltageHigh|voltageProtectionHigh|voltageLow|voltageProtectionLow|"
      "temperatureThreshold|temperatureProtection|powerThreshold|powerProtection" },
    { "tuyaIRCode", a_tuya_ir_code, ZCL_TUYA_IR_DATA, "irCode" },
    { "tuyaIRLearn", a_tuya_ir_learn, ZCL_TUYA_IR_CONTROL, "learn" },
    { NULL, NULL, 0, NULL },
};

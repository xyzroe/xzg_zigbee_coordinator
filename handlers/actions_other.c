// Other vendors: Sonoff, Yandex (homed actions/other.cpp)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"

#define ACT(fn) static int fn(zb_device_t *d, uint8_t ep, const cJSON *v)
#define ZCL_SONOFF 0xFC11
#define ZCL_YANDEX 0xFC03
#define YANDEX_MANUF 0x140A

static const char *cur(void) { return zb_handlers_cur_key(); }
// value of `key`: the one being set, else the device state, else def
static double val_num(zb_device_t *d, uint8_t ep, const cJSON *v, const char *key, double def)
{
    double x;
    if (!strcmp(cur(), key)) return zbh_num(v, &x) ? x : NAN;
    return zbh_num(zbh_state(d, ep, key), &x) ? x : def;
}
static const cJSON *val_any(zb_device_t *d, uint8_t ep, const cJSON *v, const char *key)
{
    return !strcmp(cur(), key) ? v : zbh_state(d, ep, key);
}
static void le16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

// ---- Sonoff ----
ACT(a_sonoff_alarm)
{
    double n;
    if (!zbh_num(v, &n)) return -1;
    uint8_t b = n ? 0x00 : 0x01;
    return zbh_send_cmd(d, ep, ZCL_SONOFF, 0, 0x0F, &b, 1);
}

// sensorType / externalTemperature -> array 0x601E; hysteresisLow / hysteresisHigh -> struct 0x601F
ACT(a_sonoff_thermostat)
{
    const char *k = cur();
    if (!strcmp(k, "sensorType") || !strcmp(k, "externalTemperature"))
    {
        const cJSON *t = val_any(d, ep, v, "sensorType");
        cJSON *def = NULL;
        if (!t) t = def = cJSON_CreateString("internal");
        int i = zbh_enum_opt_index(d, "sensorType", t);
        cJSON_Delete(def);
        double e = val_num(d, ep, v, "externalTemperature", 0);
        if (i < 0 || i > 255 || isnan(e)) return -1;
        uint8_t b[11] = { 0x20, 0x08, 0x00, 0x01, 0x01, 0x00, 0x01, 0x03, (uint8_t)i };
        le16(b + 9, (int)round(e * 100));
        if (zbh_send_write(d, ep, ZCL_SONOFF, 0, 0x601E, 0x48, b, sizeof(b))) return -1;
    }
    else
    {
        double lo = val_num(d, ep, v, "hysteresisLow", -0.2), hi = val_num(d, ep, v, "hysteresisHigh", 0.2);
        if (isnan(lo) || isnan(hi)) return -1;
        uint8_t b[8] = { 0x02, 0x00, 0x29, 0, 0, 0x29 };
        le16(b + 3, (int)round(lo * 100));
        le16(b + 6, (int)round(hi * 100));
        if (zbh_send_write(d, ep, ZCL_SONOFF, 0, 0x601F, 0x4C, b, sizeof(b))) return -1;
    }
    if (cJSON_IsString(v)) { if (!d->state) d->state = cJSON_CreateObject(); zbh_set_str(d->state, k, v->valuestring); }
    else zbh_state_store(d, ep, v);
    return 0;
}

// weekly program: 6 transitions of one day, then "01 00 00"
ACT(a_sonoff_program)
{
    static const char *const week[] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", NULL };
    int t = zbh_prog_type(cur(), week);
    if (t < 0 || !zbh_state_store(d, ep, v)) return -1;
    uint8_t b[6 + 24] = { 0x01, 0x01, 0x00, 0x06, (uint8_t)(1 << t), 0x01 };
    for (int i = 0; i < 6; i++)
    {
        le16(b + 6 + i * 4, (int)(zbh_prog_get(d, ep, week[t], i + 1, "Hour", i * 4) * 60 + zbh_prog_get(d, ep, week[t], i + 1, "Minute", 0)));
        le16(b + 8 + i * 4, (int)round(zbh_prog_get(d, ep, week[t], i + 1, "Temperature", 21) * 100));
    }
    static const uint8_t end[] = { 0x01, 0x00, 0x00 };
    if (zbh_send_cmd(d, ep, ZCL_SONOFF, 0, 0x13, b, sizeof(b))) return -1;
    return zbh_send_cmd(d, ep, ZCL_SONOFF, 0, 0x13, end, sizeof(end));
}

// thresholds: string 0x7003 = 04 len flags[3] values; disabled Low/Protection limits are only stored
ACT(a_sonoff_threshold)
{
    static const char *const type[] = { "current", "voltage", "power" };
    uint8_t b[1 + 5 + 24], flags[3] = { 0 };
    int n = 0;
    bool stored = false;
    char k[40];
    for (int i = 0; i < 6; i++)
    {
        const char *hl = i % 2 ? "Low" : "High";
        snprintf(k, sizeof(k), "%s%s", type[i / 2], hl);
        double x = val_num(d, ep, v, k, 0);
        if (i % 4)
        {
            char pk[48];
            snprintf(pk, sizeof(pk), "%sProtection%s", type[i / 2], hl);
            if (!(val_num(d, ep, v, pk, 0) > 0))
            {
                if (!strcmp(k, cur())) stored = zbh_state_store(d, ep, v);
                continue;
            }
        }
        uint32_t u = isnan(x) ? 0 : (uint32_t)round(x * 1000);
        if (!u) return stored ? 0 : -1;
        for (int j = 0; j < 4; j++) b[6 + n + j] = (uint8_t)(u >> (8 * j));
        n += 4;
        flags[i / 2] |= i % 2 ? 0x02 : 0x01;
    }
    b[0] = (uint8_t)(n + 5);
    b[1] = 0x04;
    b[2] = (uint8_t)(n + 3);
    memcpy(b + 3, flags, 3);
    if (zbh_send_write(d, ep, ZCL_SONOFF, 0, 0x7003, 0x42, b, (uint16_t)(n + 6))) return -1;
    zbh_state_store(d, ep, v);
    return 0;
}

// ---- Yandex ----
ACT(a_yandex_common)
{
    const char *k = cur();
    double n;
    if (!strcmp(k, "indicator"))
    {
        if (!zbh_num(v, &n)) return -1;
        uint8_t b = n ? 0x00 : 0x01;
        return zbh_send_write(d, ep, ZCL_YANDEX, YANDEX_MANUF, 0x0005, 0x10, &b, 1);
    }
    bool interlock = !strcmp(k, "interlock");
    int i = interlock ? (zbh_num(v, &n) ? n != 0 : -1) : zbh_enum_opt_index(d, k, v);
    if (i < 0 || i > 127) return -1;
    uint8_t b = (uint8_t)i;
    return zbh_send_cmd(d, ep, ZCL_YANDEX, YANDEX_MANUF, interlock ? 0x07 : 0x03, &b, 1);
}
ACT(a_yandex_switch)
{
    const char *k = cur();
    int i = zbh_enum_opt_index(d, k, v);
    if (i < 0 || i > 127) return -1;
    uint8_t b = (uint8_t)i;
    return zbh_send_cmd(d, ep, ZCL_YANDEX, YANDEX_MANUF, strcmp(k, "switchType") ? 0x01 : 0x02, &b, 1);
}

const zb_action_entry_t zb_actions_other[] = {
    { "sonoffAlarm", a_sonoff_alarm, ZCL_SONOFF, "alarm" },
    { "sonoffThermostat", a_sonoff_thermostat, ZCL_SONOFF, "sensorType|externalTemperature|hysteresisLow|hysteresisHigh" },
    { "sonoffThermostatProgram", a_sonoff_program, ZCL_SONOFF, "sundayP*|mondayP*|tuesdayP*|wednesdayP*|thursdayP*|fridayP*|saturdayP*" },
    { "sonoffThreshold", a_sonoff_threshold, ZCL_SONOFF,
      "currentHigh|currentLow|currentProtectionLow|voltageHigh|voltageLow|voltageProtectionHigh|voltageProtectionLow|powerHigh|powerLow|powerProtectionLow" },
    { "yandexCommonSettings", a_yandex_common, ZCL_YANDEX, "powerMode|interlock|indicator" },
    { "yandexSwitchSettings", a_yandex_switch, ZCL_YANDEX, "switchMode|switchType" },
    { NULL, NULL, 0, NULL },
};

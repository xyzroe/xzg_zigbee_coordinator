// LUMI actions (basic set, homed actions/lumi.cpp)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "handlers_priv.h"

#define LUMI_MANUF 0x115F

static int a_switch_status_memory(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    uint8_t b = x ? 1 : 0;
    return zbh_send_write(d, ep, ZCL_LUMI, LUMI_MANUF, 0x0201, 0x10, &b, 1);
}
static int a_light_status_memory(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    uint8_t b = x ? 1 : 0;
    return zbh_send_write(d, ep, ZCL_BASIC, LUMI_MANUF, 0xFF19, 0x10, &b, 1);
}
// Analog output present value (float), cover position 0..100
static int a_cover_position(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x) || x < 0 || x > 100) return -1;
    if (zbh_opt_bool(d, "invertCover")) x = 100 - x;
    float f = (float)x;
    uint32_t u;
    memcpy(&u, &f, 4);
    uint8_t b[4] = { (uint8_t)u, (uint8_t)(u >> 8), (uint8_t)(u >> 16), (uint8_t)(u >> 24) };
    return zbh_send_write(d, ep, 0x000D, 0, 0x0055, 0x39, b, 4);
}
// open/close via analog output (100/0), stop via multistate output value 2
static int a_cover_status(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    if (!cJSON_IsString(v)) return -1;
    if (!strcmp(v->valuestring, "stop"))
    {
        uint8_t b[2] = { 2, 0 };
        return zbh_send_write(d, ep, 0x0013, 0, 0x0055, 0x21, b, 2);
    }
    cJSON *p = cJSON_CreateNumber(!strcmp(v->valuestring, "open") ? 100 : !strcmp(v->valuestring, "close") ? 0 : -1);
    int r = p->valuedouble < 0 ? -1 : a_cover_position(d, ep, p);
    cJSON_Delete(p);
    return r;
}

// homed CoverStop: multistate output present value 2
static int a_cover_stop(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    if (!cJSON_IsString(v) || strcmp(v->valuestring, "stop")) return -1;
    uint8_t b[2] = { 2, 0 };
    return zbh_send_write(d, ep, 0x0013, 0, 0x0055, 0x21, b, 2);
}

static int write_octets(zb_device_t *d, uint8_t ep, uint16_t cluster, uint16_t attr, const uint8_t *p, uint8_t n)
{
    uint8_t b[64];
    if (n >= sizeof(b)) return -1;
    b[0] = n;
    memcpy(b + 1, p, n);
    return zbh_send_write(d, ep, cluster, LUMI_MANUF, attr, 0x41, b, (uint16_t)(n + 1));
}

// homed BasicStatusMemory: two octet strings to basic 0xFFF0
static int a_basic_status_memory(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    double x;
    if (!zbh_num(v, &x)) return -1;
    static const uint8_t on1[] = { 0xAA, 0x80, 0x05, 0xD1, 0x47, 0x07, 0x01, 0x10, 0x01 }, on2[] = { 0xAA, 0x80, 0x03, 0xD3, 0x07, 0x08, 0x01 };
    static const uint8_t off1[] = { 0xAA, 0x80, 0x05, 0xD1, 0x47, 0x09, 0x01, 0x10, 0x00 }, off2[] = { 0xAA, 0x80, 0x03, 0xD3, 0x07, 0x0A, 0x01 };
    int r = write_octets(d, ep, ZCL_BASIC, 0xFFF0, x ? on1 : off1, sizeof(on1));
    return r ? r : write_octets(d, ep, ZCL_BASIC, 0xFFF0, x ? on2 : off2, sizeof(on2));
}

// homed VibrationSensitivity: high/medium/low -> 1/11/21 to basic 0xFF0D
static int a_vibration_sensitivity(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const l[] = { "high", "medium", "low", NULL };
    if (!cJSON_IsString(v)) return -1;
    int i = zbh_enum_index(v, l);
    if (i < 0) return -1;
    uint8_t b = (uint8_t)(i * 10 + 1);
    return zbh_send_write(d, ep, ZCL_BASIC, LUMI_MANUF, 0xFF0D, 0x20, &b, 1);
}

// homed EnumAction on the LUMI cluster (uint8), labels from option <key>.enum
static int a_operation_mode(zb_device_t *d, uint8_t ep, const cJSON *v) { return zbh_write_enum(d, ep, "operationMode", ZCL_LUMI, LUMI_MANUF, 0x0009, 0x20, v); }
static int a_indicator_mode(zb_device_t *d, uint8_t ep, const cJSON *v) { return zbh_write_enum(d, ep, "indicatorMode", ZCL_LUMI, LUMI_MANUF, 0x00F0, 0x20, v); }
static int a_switch_mode(zb_device_t *d, uint8_t ep, const cJSON *v) { return zbh_write_enum(d, ep, "switchMode", ZCL_LUMI, LUMI_MANUF, 0x0200, 0x20, v); }
static int a_language(zb_device_t *d, uint8_t ep, const cJSON *v) { return zbh_write_enum(d, ep, "language", ZCL_LUMI, LUMI_MANUF, 0x0210, 0x20, v); }

// homed PresenceSensor (lumi.motion.ac01)
static int a_presence_sensor(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    const char *k = zb_handlers_cur_key();
    uint16_t attr = !strcmp(k, "sensitivityMode") ? 0x010C : !strcmp(k, "detectionMode") ? 0x0144 : !strcmp(k, "distanceMode") ? 0x0146 : 0;
    if (attr) return zbh_write_enum(d, ep, k, ZCL_LUMI, LUMI_MANUF, attr, 0x20, v);
    double x;
    if (strcmp(k, "resetPresence") || !zbh_num(v, &x) || !x) return -1;
    uint8_t b = 1;
    return zbh_send_write(d, ep, ZCL_LUMI, LUMI_MANUF, 0x0157, 0x20, &b, 1);
}

// homed PetFeeder (aqara.feeder.acn001): 00 02 seq cmd(4, BE) len value -> 0xFFF1
static int a_pet_feeder(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static uint8_t seq;
    const char *k = zb_handlers_cur_key();
    uint8_t p[16] = { 0x00, 0x02 }, val[4];
    uint8_t n = 1;
    uint32_t cmd;
    double x = 0;
    if (strcmp(k, "operationMode") && !zbh_num(v, &x)) return -1;
    if (!strcmp(k, "feed")) { if (!x) return -1; cmd = 0x04150055; val[0] = 1; }
    else if (!strcmp(k, "childLock")) { cmd = 0x04160055; val[0] = x != 0; }
    else if (!strcmp(k, "indicator")) { cmd = 0x04170055; val[0] = x != 0; }
    else if (!strcmp(k, "operationMode"))
    {
        int i = zbh_enum_opt_index(d, k, v);
        if (i < 0) return -1;
        cmd = 0x04180055; val[0] = (uint8_t)i;
    }
    else if (!strcmp(k, "servingSize") || !strcmp(k, "portionWeight"))
    {
        uint32_t u = (uint32_t)(int32_t)x;
        cmd = k[0] == 's' ? 0x0E5C0055 : 0x0E5F0055;
        val[0] = (uint8_t)(u >> 24); val[1] = (uint8_t)(u >> 16); val[2] = (uint8_t)(u >> 8); val[3] = (uint8_t)u;
        n = 4;
    }
    else return -1;
    p[2] = seq++;
    p[3] = (uint8_t)(cmd >> 24); p[4] = (uint8_t)(cmd >> 16); p[5] = (uint8_t)(cmd >> 8); p[6] = (uint8_t)cmd;
    p[7] = n;
    memcpy(p + 8, val, n);
    return write_octets(d, ep, ZCL_LUMI, 0xFFF1, p, (uint8_t)(8 + n));
}

// homed RadiatorThermostat (lumi.airrtc.agl001): messages to 0xFFF2 with a checksummed header
static const uint8_t s_ext_sensor[8] = { 0x00, 0x15, 0x8D, 0x00, 0x0A, 0xB7, 0x15, 0x6D };
static int radiator_send(zb_device_t *d, uint8_t ep, uint8_t counter, uint8_t action, const uint8_t *v, uint8_t n)
{
    uint8_t m[64];
    if (n + 9 > (int)sizeof(m) - 1) return -1;
    uint8_t h[5] = { 0xAA, 0x71, (uint8_t)(n + 3), 0x44, counter }, sum = 0;
    for (int i = 0; i < 5; i++) sum = (uint8_t)(sum + h[i]);
    memcpy(m, h, 5);
    m[5] = (uint8_t)(512 - sum); m[6] = action; m[7] = 0x41; m[8] = n;
    memcpy(m + 9, v, n);
    return write_octets(d, ep, ZCL_LUMI, 0xFFF2, m, (uint8_t)(9 + n));
}
static uint8_t radiator_hdr(uint8_t *m, uint8_t kind, uint64_t ieee) // timestamp(4, BE) 3D <kind> ieee(8, BE)
{
    uint32_t t = (uint32_t)time(NULL);
    m[0] = (uint8_t)(t >> 24); m[1] = (uint8_t)(t >> 16); m[2] = (uint8_t)(t >> 8); m[3] = (uint8_t)t;
    m[4] = 0x3D; m[5] = kind;
    for (int i = 0; i < 8; i++) m[6 + i] = (uint8_t)(ieee >> (56 - 8 * i));
    return 14;
}
static int a_radiator_thermostat(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    const char *k = zb_handlers_cur_key();
    uint8_t m[56];
    if (!strcmp(k, "sensorType") && cJSON_IsString(v))
    {
        static const uint8_t ext1[] = { 0x00, 0x01, 0x00, 0x55, 0x13, 0x0A, 0x02, 0x00, 0x00, 0x64, 0x04, 0xCE, 0xC2, 0xB6, 0xC8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x3D, 0x64, 0x65 };
        static const uint8_t ext2[] = { 0x08, 0x00, 0x07, 0xFD, 0x16, 0x0A, 0x02, 0x0A, 0xC9, 0xE8, 0xB1, 0xB8, 0xD4, 0xDA, 0xCF, 0xDF, 0xC0, 0xEB, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x3D, 0x04, 0x65 };
        bool ext = !strcmp(v->valuestring, "external");
        int r;
        uint8_t n = radiator_hdr(m, ext ? 0x04 : 0x05, d->ieee);
        if (ext) { memcpy(m + n, s_ext_sensor, 8); memcpy(m + n + 8, ext1, sizeof(ext1)); n = (uint8_t)(n + 8 + sizeof(ext1)); }
        else { memset(m + n, 0, 12); n = (uint8_t)(n + 12); }
        if ((r = radiator_send(d, ep, 0x12, ext ? 0x02 : 0x04, m, n))) return r;
        n = radiator_hdr(m, ext ? 0x05 : 0x04, d->ieee);
        if (ext) { memcpy(m + n, s_ext_sensor, 8); memcpy(m + n + 8, ext2, sizeof(ext2)); n = (uint8_t)(n + 8 + sizeof(ext2)); }
        else { memset(m + n, 0, 12); n = (uint8_t)(n + 12); }
        return radiator_send(d, ep, 0x13, ext ? 0x02 : 0x04, m, n);
    }
    double x;
    if (strcmp(k, "externalTemperature") || !zbh_num(v, &x) || !zbh_state_store(d, ep, v)) return -1;
    float f = (float)(x * 100);
    uint32_t u;
    memcpy(&u, &f, 4);
    memcpy(m, s_ext_sensor, 8);
    m[8] = 0x00; m[9] = 0x01; m[10] = 0x00; m[11] = 0x55;
    m[12] = (uint8_t)(u >> 24); m[13] = (uint8_t)(u >> 16); m[14] = (uint8_t)(u >> 8); m[15] = (uint8_t)u;
    return radiator_send(d, ep, 0x12, 0x05, m, 16);
}

// homed ElectricThermostat (lumi.airrtc.pcacn2): inverted uint64 to 0x024F, only the changed field set
static int a_electric_thermostat(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    const char *k = zb_handlers_cur_key();
    uint64_t x;
    double t;
    if (!strcmp(k, "targetTemperature"))
    {
        if (!zbh_num(v, &t)) return -1;
        x = (uint64_t)(0xFFFF - (int)round(t * 100)) << 48;
    }
    else if (!strcmp(k, "systemMode"))
    {
        if (cJSON_IsTrue(zbh_state(d, ep, "floor")))
        {
            if (!cJSON_IsString(v)) return -1;
            x = (uint64_t)(!strcmp(v->valuestring, "off") ? 0xF7 : 0xE7) << 24;
        }
        else
        {
            static const uint8_t m[] = { 0xF0, 0x0F, 0x0E, 0x0B };
            int i = zbh_enum_opt_index(d, k, v);
            if (i < 0 || i > 3) return -1;
            x = (uint64_t)m[i] << 24;
        }
    }
    else if (!strcmp(k, "fanMode"))
    {
        int i = zbh_enum_opt_index(d, k, v);
        if (i < 0 || i > 0x0F) return -1;
        x = (uint64_t)(0x0F - i) << 20;
    }
    else return -1;
    x = ~x;
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(x >> (8 * i));
    return zbh_send_write(d, ep, ZCL_LUMI, LUMI_MANUF, 0x024F, 0x27, b, 8);
}

// homed ThermostatProgram: keys "schedule<Day>" and "scheduleP<n>Hour|Minute|Temperature"; the edited
// program is the device state with the new value stored first (as the Tuya programs, actions_tuya.c)
static int a_thermostat_program(zb_device_t *d, uint8_t ep, const cJSON *v)
{
    static const char *const days[] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };
    char k[40];
    double x;
    if (!zbh_state_store(d, ep, v)) return -1;
    uint8_t p[26] = { 0x04 };
    for (int i = 0; i < 7; i++)
    {
        snprintf(k, sizeof(k), "schedule%s", days[i]);
        if (zbh_num(zbh_state(d, ep, k), &x) && x) p[1] |= (uint8_t)(1 << (i + 1));
    }
    for (int i = 0; i < 4; i++)
    {
        double h = i * 6, mi = 0, t = 21;
        snprintf(k, sizeof(k), "scheduleP%dHour", i + 1);
        if (zbh_num(zbh_state(d, ep, k), &x)) h = x;
        snprintf(k, sizeof(k), "scheduleP%dMinute", i + 1);
        if (zbh_num(zbh_state(d, ep, k), &x)) mi = x;
        snprintf(k, sizeof(k), "scheduleP%dTemperature", i + 1);
        if (zbh_num(zbh_state(d, ep, k), &x)) t = x;
        uint16_t tm = (uint16_t)((int)h * 60 + (int)mi), te = (uint16_t)round(t * 100);
        uint8_t *q = p + 2 + i * 6;
        q[0] = (uint8_t)(tm >> 8); q[1] = (uint8_t)tm; q[2] = 0; q[3] = 0; q[4] = (uint8_t)(te >> 8); q[5] = (uint8_t)te;
    }
    return write_octets(d, ep, ZCL_LUMI, 0x0276, p, sizeof(p));
}

const zb_action_entry_t zb_actions_lumi[] = {
    { "lumiSwitchStatusMemory", a_switch_status_memory, ZCL_LUMI, "statusMemory" },
    { "lumiLightStatusMemory", a_light_status_memory, ZCL_BASIC, "statusMemory" },
    { "lumiCoverPosition", a_cover_position, 0x000D, "position" },
    { "lumiCoverStatus", a_cover_status, 0x000D, "cover" },
    { "lumiCoverStop", a_cover_stop, 0x0013, "cover" },
    { "lumiBasicStatusMemory", a_basic_status_memory, ZCL_BASIC, "statusMemory" },
    { "lumiVibrationSensitivity", a_vibration_sensitivity, ZCL_BASIC, "sensitivityMode" },
    { "lumiOperationMode", a_operation_mode, ZCL_LUMI, "operationMode" },
    { "lumiIndicatorMode", a_indicator_mode, ZCL_LUMI, "indicatorMode" },
    { "lumiSwitchMode", a_switch_mode, ZCL_LUMI, "switchMode" },
    { "lumiLanguage", a_language, ZCL_LUMI, "language" },
    { "lumiPresenceSensor", a_presence_sensor, ZCL_LUMI, "sensitivityMode|detectionMode|distanceMode|resetPresence" },
    { "lumiPetFeeder", a_pet_feeder, ZCL_LUMI, "feed|childLock|indicator|operationMode|servingSize|portionWeight" },
    { "lumiRadiatorThermostat", a_radiator_thermostat, ZCL_LUMI, "sensorType|externalTemperature" },
    { "lumiElectricThermostat", a_electric_thermostat, ZCL_LUMI, "targetTemperature|systemMode|fanMode" },
    { "lumiThermostatProgram", a_thermostat_program, ZCL_LUMI, "schedule*" },
    { NULL, NULL, 0, NULL },
};

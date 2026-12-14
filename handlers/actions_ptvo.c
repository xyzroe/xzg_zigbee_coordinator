// ptvo.info custom firmware actions (homed actions/ptvo.cpp)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "handlers_priv.h"

#define ACT(fn) static int fn(zb_device_t *d, uint8_t ep, const cJSON *v)

// Status: on/off command
ACT(a_change_pattern)
{
    double n;
    if (!zbh_num(v, &n)) return -1;
    return zbh_send_cmd(d, ep, ZCL_ON_OFF, 0, n ? 0x01 : 0x00, NULL, 0);
}

// AnalogInput: write present value 0x0055 as float * "<name>Divider"
static int analog(zb_device_t *d, uint8_t ep, const char *name, const cJSON *v)
{
    char k[48];
    double n;
    if (!zbh_num(v, &n)) return -1;
    snprintf(k, sizeof(k), "%sDivider", name);
    float f = (float)(n * zbh_opt_num(d, k, 1));
    uint32_t u;
    memcpy(&u, &f, 4);
    uint8_t b[4] = { (uint8_t)u, (uint8_t)(u >> 8), (uint8_t)(u >> 16), (uint8_t)(u >> 24) };
    return zbh_send_write(d, ep, ZCL_ANALOG_INPUT, 0, 0x0055, 0x39, b, 4);
}
ACT(a_count) { return analog(d, ep, "count", v); }
ACT(a_pattern) { return analog(d, ep, "pattern", v); }

// SerialData: hex string -> multistate value 0x000E character string. homed passes the length prefixed value
// to writeAttributeRequest, which prefixes the length again: the device gets [len+1][len][bytes].
static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
ACT(a_serial_data)
{
    if (!cJSON_IsString(v)) return -1;
    uint8_t b[2 + 0x7F];
    int n = 0, hi = -1;
    for (const char *c = v->valuestring; *c; c++) // QByteArray::fromHex skips non hex characters
    {
        int x = hexval((unsigned char)*c);
        if (x < 0) continue;
        if (hi < 0) { hi = x; continue; }
        if (n >= 0x7F) return -1;
        b[2 + n++] = (uint8_t)(hi << 4 | x);
        hi = -1;
    }
    if (!n) return -1;
    b[0] = (uint8_t)(n + 1);
    b[1] = (uint8_t)n;
    return zbh_send_write(d, ep, 0x0014, 0, 0x000E, 0x42, b, (uint16_t)(n + 2));
}

const zb_action_entry_t zb_actions_ptvo[] = {
    { "ptvoChangePattern", a_change_pattern, ZCL_ON_OFF, "changePattern" },
    { "ptvoCount", a_count, ZCL_ANALOG_INPUT, "count" },
    { "ptvoPattern", a_pattern, ZCL_ANALOG_INPUT, "pattern" },
    { "ptvoSerialData", a_serial_data, 0x0014, "data" },
    { NULL, NULL, 0, NULL },
};

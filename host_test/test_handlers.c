// Host tests for line D (ZCL helpers, properties, actions, MQTT). Run: host_test/run.sh
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_handlers.h"
#include "zb_mqtt.h"
#include "zb_disc.h"
#include "zb_lib.h"
#include "../zcl/zb_zcl.h"

static int g_fail, g_pass;
#define CHECK(c) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---------- mocks ----------
static uint8_t tx_buf[16][128];
static uint16_t tx_len[16], tx_cluster[16];
static uint8_t tx_ep[16];
static int tx_n;
static int mock_tx(const zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    (void)d;
    if (tx_n < 16) { memcpy(tx_buf[tx_n], zcl, len); tx_len[tx_n] = len; tx_cluster[tx_n] = cluster; tx_ep[tx_n] = ep; tx_n++; }
    return 0;
}
static uint64_t disc_removed;
void zb_disc_remove(uint64_t ieee) { disc_removed = ieee; }

// Options of the description. With s_opts_desc the options most tests set (set_opts) go there too: the handlers must give
// the same results for a cJSON tree (device options) and for the binary description.
static bool s_opts_desc;
static void set_desc_opt(zb_device_t *d, const char *json) // NULL = no description
{
    zb_fmt_desc_free(d->desc);
    d->desc = NULL;
    if (!json) return;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "o", cJSON_Parse(json));
    d->desc = zb_fmt_desc_build(r, 0, "m", "n", NULL);
    CHECK(d->desc != NULL);
    cJSON_Delete(r);
}
static void set_opts(zb_device_t *d, const char *json)
{
    if (s_opts_desc) set_desc_opt(d, json);
    else d->options = json ? cJSON_Parse(json) : NULL;
}
static void del_opts(zb_device_t *d)
{
    set_desc_opt(d, NULL);
    cJSON_Delete(d->options);
    d->options = NULL;
}

// ---------- helpers ----------
static zb_device_t *mkdev(int n_ep, const uint16_t *clusters, int nc)
{
    zb_device_t *d = calloc(1, sizeof(*d));
    d->ieee = 0x00124b0012345678ULL;
    d->lqi = 120;
    d->power_source = 3;
    d->n_ep = (uint8_t)n_ep;
    d->ep = calloc((size_t)n_ep, sizeof(zb_endpoint_t));
    for (int i = 0; i < n_ep; i++)
    {
        d->ep[i].ep = (uint8_t)(i + 1);
        d->ep[i].n_in = (uint8_t)nc;
        d->ep[i].in = (uint16_t *)clusters;
    }
    return d;
}
static void freedev(zb_device_t *d) { cJSON_Delete(d->state); del_opts(d); free(d->ep); free(d); }

static int hex(const char *s, uint8_t *out)
{
    int n = 0;
    while (s[0] && s[1])
    {
        if (s[0] == ' ') { s++; continue; }
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

// run property `name` on frame `h` (hex) and return the state as compact JSON (static buffer)
static char g_js[2048];
static const char *prop(zb_device_t *d, const char *name, uint16_t cluster, const char *h)
{
    uint8_t b[128];
    int n = hex(h, b);
    zb_prop_fn fn = zb_prop_find(name);
    if (!fn) return "NOFN";
    cJSON *st = cJSON_CreateObject();
    fn(d, 1, cluster, b, (uint16_t)n, st);
    char *s = cJSON_PrintUnformatted(st);
    snprintf(g_js, sizeof(g_js), "%s", s);
    free(s);
    cJSON_Delete(st);
    return g_js;
}
#define PROP_EQ(d, name, cl, h, exp) do { const char *_r = prop(d, name, cl, h); if (strcmp(_r, exp)) { g_fail++; printf("FAIL %d %s: got %s want %s\n", __LINE__, name, _r, exp); } else g_pass++; } while (0)

// run action name with JSON value, check last tx frame hex (tsn byte replaced by XX)
static char g_tx[300];
static const char *act(zb_device_t *d, const char *name, const char *key, const char *val)
{
    tx_n = 0;
    cJSON *values = cJSON_CreateObject();
    cJSON_AddItemToObject(values, key, cJSON_Parse(val));
    const char *list[] = { name, NULL };
    int r = zb_handlers_set(d, 0, values, list);
    cJSON_Delete(values);
    if (r <= 0 || tx_n == 0) { snprintf(g_tx, sizeof(g_tx), "ERR%d", r); return g_tx; }
    int o = 0, hdr = (tx_buf[0][0] & 0x04) ? 3 : 1; // tsn position
    for (int i = 0; i < tx_len[0]; i++)
        o += i == hdr ? snprintf(g_tx + o, sizeof(g_tx) - (size_t)o, "XX") : snprintf(g_tx + o, sizeof(g_tx) - (size_t)o, "%02x", tx_buf[0][i]);
    o += snprintf(g_tx + o, sizeof(g_tx) - (size_t)o, "@%04x/%u", tx_cluster[0], tx_ep[0]);
    return g_tx;
}
#define ACT_EQ(d, name, key, val, exp) do { const char *_r = act(d, name, key, val); if (strcmp(_r, exp)) { g_fail++; printf("FAIL %d %s(%s=%s): got %s want %s\n", __LINE__, name, key, val, _r, exp); } else g_pass++; } while (0)

// ---------- tests ----------
static void test_zcl(void)
{
    uint8_t b[64];
    zcl_frame_t f;
    int n = hex("18 05 0a 00 00 29 0a 09", b);
    CHECK(zcl_parse(b, (uint16_t)n, &f) && f.tsn == 5 && f.cmd == 0x0A && f.plen == 5);
    n = hex("1c 5f 11 07 0a 00", b);
    CHECK(zcl_parse(b, (uint16_t)n, &f) && f.manuf == 0x115F && f.tsn == 7 && f.cmd == 0x0A);
    CHECK(!zcl_parse(b, 2, &f));
    double v;
    uint8_t neg[2] = { 0x18, 0xFC }; // -1000
    CHECK(zcl_value_num(0x29, neg, 2, &v) && v == -1000);
    CHECK(zcl_value_num(0x23, (uint8_t[]){ 1, 2, 3, 4 }, 4, &v) && v == 0x04030201);
    CHECK(zcl_value_num(0x25, (uint8_t[]){ 1, 0, 0, 0, 0, 1 }, 6, &v) && v == 1099511627777.0);
    CHECK(!zcl_value_num(0x21, neg, 1, &v));
    CHECK(zcl_value_size(0x42, (uint8_t[]){ 3, 'a', 'b', 'c' }, 4) == 4);
    CHECK(zcl_value_size(0x42, (uint8_t[]){ 5, 'a' }, 2) == 0);
    char s[8];
    CHECK(zcl_value_str(0x42, (uint8_t[]){ 3, 'a', 'b', 'c' }, 4, s, sizeof(s)) && !strcmp(s, "abc"));
    n = zcl_build_cmd(b, sizeof(b), true, 0, 9, 0x01, NULL, 0);
    CHECK(n == 3 && b[0] == 0x01 && b[1] == 9 && b[2] == 1);
    n = zcl_build_write(b, sizeof(b), 0x115F, 3, 0xFF19, 0x10, (uint8_t[]){ 1 }, 1);
    CHECK(n == 9 && b[0] == 0x04 && b[1] == 0x5F && b[2] == 0x11 && b[4] == 0x02 && b[5] == 0x19 && b[6] == 0xFF && b[7] == 0x10 && b[8] == 1);
    n = zcl_build_read(b, sizeof(b), 0, 4, (uint16_t[]){ 4, 5 }, 2);
    CHECK(n == 7 && b[2] == 0 && b[3] == 4 && b[5] == 5);
}

static int g_cb_count;
static void count_cb(const zcl_attr_t *a, void *arg) { (void)arg; if (a->id == 1) g_cb_count++; }
static void test_zcl_readrsp(void)
{
    uint8_t b[64];
    zcl_frame_t f;
    int n = hex("18 01 01 00 00 86 01 00 00 20 07", b);
    zcl_parse(b, (uint16_t)n, &f);
    g_cb_count = 0;
    CHECK(zcl_foreach_attr(&f, count_cb, NULL) == 1 && g_cb_count == 1);
    n = hex("18 01 0a 00 00 42 05 61 62", b); // truncated string: stop
    zcl_parse(b, (uint16_t)n, &f);
    CHECK(zcl_foreach_attr(&f, count_cb, NULL) == 0);
}

static void test_props_common(void)
{
    static const uint16_t cl[] = { 0 };
    zb_device_t *d = mkdev(1, cl, 1);
    PROP_EQ(d, "status", 6, "18 01 0a 00 00 10 01", "{\"status\":\"on\"}");
    PROP_EQ(d, "status", 6, "18 01 01 00 00 00 10 00", "{\"status\":\"off\"}"); // read rsp
    PROP_EQ(d, "level", 8, "18 01 0a 00 00 20 fe", "{\"level\":254}");
    PROP_EQ(d, "temperature", 0x402, "18 01 0a 00 00 29 0a 09", "{\"temperature\":23.14}");
    PROP_EQ(d, "temperature", 0x402, "18 01 0a 00 00 29 18 fc", "{\"temperature\":-10}");
    PROP_EQ(d, "humidity", 0x405, "18 01 0a 00 00 21 a4 15", "{\"humidity\":55.4}");
    PROP_EQ(d, "pressure", 0x403, "18 01 0a 00 00 29 e3 03", "{\"pressure\":99.5}");
    PROP_EQ(d, "batteryPercentage", 1, "18 01 0a 21 00 20 c8", "{\"battery\":100}");
    PROP_EQ(d, "batteryPercentage", 1, "18 01 0a 21 00 20 64", "{\"battery\":50}");
    PROP_EQ(d, "batteryVoltage", 1, "18 01 0a 20 00 20 1d", "{\"battery\":33}");
    PROP_EQ(d, "occupancy", 0x406, "18 01 0a 00 00 18 01", "{\"occupancy\":true}");
    PROP_EQ(d, "occupancyTimeout", 0x406, "18 01 0a 10 00 21 3c 00", "{\"occupancyTimeout\":60}");
    PROP_EQ(d, "illuminance", 0x400, "18 01 0a 00 00 21 11 75", "{\"illuminance\":993,\"illuminance_raw\":29969}");
    PROP_EQ(d, "colorTemperature", 0x300, "18 01 0a 07 00 21 99 01", "{\"colorTemperature\":409}");
    PROP_EQ(d, "colorMode", 0x300, "18 01 0a 08 00 30 02", "{\"colorMode\":false}");
    PROP_EQ(d, "colorXY", 0x300, "18 01 0a 03 00 21 0d b0 04 00 21 8d 4c", "{\"color\":[255,0,0]}");
    PROP_EQ(d, "colorHS", 0x300, "18 01 0a 00 00 20 55 01 00 20 fe", "{\"color\":[0,255,2]}");
    PROP_EQ(d, "energy", 0x702, "18 01 0a 00 00 25 39 30 00 00 00 00", "{\"energy\":12345}");
    PROP_EQ(d, "voltage", 0xb04, "18 01 0a 05 05 21 e6 00", "{\"voltage\":230}");
    PROP_EQ(d, "current", 0xb04, "18 01 0a 08 05 21 2c 01", "{\"current\":300}");
    PROP_EQ(d, "power", 0xb04, "18 01 0a 0b 05 29 7b 00", "{\"power\":123}");
    PROP_EQ(d, "co2", 0x40d, "18 01 0a 00 00 39 6f 12 03 3a", "{\"co2\":500}");
    PROP_EQ(d, "coverPosition", 0x102, "18 01 0a 08 00 20 28", "{\"cover\":\"open\",\"position\":40}");
    PROP_EQ(d, "powerOnStatus", 6, "18 01 0a 03 40 30 ff", "{\"powerOnStatus\":\"previous\"}");
    PROP_EQ(d, "thermostat", 0x201, "18 01 0a 00 00 29 34 08 12 00 29 d0 07 1c 00 30 04", "{\"temperature\":21,\"targetTemperature\":20,\"systemMode\":\"heat\"}");
    PROP_EQ(d, "childLock", 0x204, "18 01 0a 01 00 30 01", "{\"childLock\":true}");
    PROP_EQ(d, "deviceTemperature", 2, "18 01 0a 00 00 29 1e 00", "{\"temperature\":30}");
    PROP_EQ(d, "analogInput", 0xc, "18 01 0a 55 00 39 00 00 c0 3f", "{\"analogInput\":1.5}");
    PROP_EQ(d, "powerFactor", 0xb04, "18 01 0a 10 05 28 5f", "{\"powerFactor\":0.95}");
    PROP_EQ(d, "pm25", 0x42a, "18 01 0a 00 00 39 00 00 20 41", "{\"pm25\":10}");
    PROP_EQ(d, "switchType", 7, "18 01 0a 00 00 30 01", "{\"switchType\":\"momentary\"}");
    // remote commands (client -> server, cluster specific)
    PROP_EQ(d, "statusAction", 6, "01 10 02", "{\"action\":\"toggle\"}");
    PROP_EQ(d, "levelAction", 8, "01 10 05 00 32", "{\"action\":\"moveLevelUp\",\"moveRate\":50}");
    PROP_EQ(d, "levelAction", 8, "01 10 07", "{\"action\":\"stopLevel\"}");
    PROP_EQ(d, "coverAction", 0x102, "01 10 01", "{\"action\":\"close\"}");
    PROP_EQ(d, "colorAction", 0x300, "01 10 0a 99 01 0a 00", "{\"action\":\"moveToColorTemperature\",\"colorTemperature\":409,\"moveTime\":10}");
    PROP_EQ(d, "scene", 5, "01 10 05 00 00 03", "{\"scene\":3}");
    // IAS zone status change notification (server -> client): alarm1 + battery low
    PROP_EQ(d, "iasContact", 0x500, "19 10 00 09 00 00 01 00 00", "{\"contact\":true,\"tamper\":false,\"batteryLow\":true}");
    PROP_EQ(d, "iasWaterLeak", 0x500, "18 10 0a 02 00 19 00 00", "{\"waterLeak\":false,\"tamper\":false,\"batteryLow\":false}");
    PROP_EQ(d, "iasOccupancy", 0x500, "19 10 00 01 00", "{\"occupancy\":true,\"tamper\":false,\"batteryLow\":false}");
    // options
    set_opts(d, "{\"acPowerDivider\":10,\"battery\":{\"undivided\":true},\"humidityDivider\":10}");
    PROP_EQ(d, "power", 0xb04, "18 01 0a 0b 05 29 7b 00", "{\"power\":12.3}");
    PROP_EQ(d, "batteryPercentage", 1, "18 01 0a 21 00 20 5a", "{\"battery\":90}");
    PROP_EQ(d, "humidity", 0x405, "18 01 0a 00 00 21 2a 02", "{\"humidity\":55.4}");
    // homed ikeaBattery: undivided percentage only for firmware older than 2.4.0 (checkVersion)
    del_opts(d);
    set_opts(d, "{\"ikeaBattery\":true}");
    snprintf(d->fw, sizeof(d->fw), "2.3.075");
    PROP_EQ(d, "batteryPercentage", 1, "18 01 0a 21 00 20 5a", "{\"battery\":90}");
    snprintf(d->fw, sizeof(d->fw), "2.4.5");
    PROP_EQ(d, "batteryPercentage", 1, "18 01 0a 21 00 20 5a", "{\"battery\":45}");
    d->fw[0] = 0;
    CHECK(zb_fw_version_cmp("24.4.5", "24.0.0") == 1 && zb_fw_version_cmp("2.3.075", "2.4.0") == -1 && zb_fw_version_cmp("2.4", "2.4.0") == 0);
    CHECK(zb_fw_version_cmp("1.0-beta", "1.0") == 0 && zb_fw_version_cmp("", "0.0.1") == -1 && zb_fw_version_cmp(NULL, "") == 0);
    del_opts(d);
    set_opts(d, "{\"acPowerDivider\":10,\"battery\":{\"undivided\":true},\"humidityDivider\":10}");
    set_desc_opt(d, "{\"energyDivider\":1000}");
    PROP_EQ(d, "energy", 0x702, "18 01 0a 00 00 25 39 30 00 00 00 00", "{\"energy\":12.345}");
    set_desc_opt(d, NULL);
    // wrong attribute/garbage -> nothing
    PROP_EQ(d, "status", 6, "18 01 0a 01 00 10 01", "{}");
    PROP_EQ(d, "temperature", 0x402, "18 01", "{}");
    CHECK(zb_prop_find("nope") == NULL);
    freedev(d);
}

// golden: real report of Aqara RTCGQ01LM (lumi.sensor_motion, nwk 2bb0) captured on S3 .80 2026-12-12 20:39:54
// MT< 4481 ...0604b02b0101...07 18670a00001801...: ZCL 18 67 0a 0000 18 01 (occupancy bitmap8 = 1)
static void test_lumi_motion_golden(void)
{
    zb_device_t dd = { .ieee = 0x00158d000122a8e8ULL, .nwk = 0x2bb0 }, *d = &dd;
    static const uint8_t zcl[] = { 0x18, 0x67, 0x0a, 0x00, 0x00, 0x18, 0x01 };
    const char *props[] = { "occupancy", "lumiData", NULL };
    uint64_t ie; char k[40];
    set_desc_opt(d, "{\"occupancyResetTimeout\":60}");
    zb_handlers_reset_due(1000, &ie, k, sizeof(k));
    CHECK(zb_handlers_reset_timeout_ms(d, "occupancy") == 60000);
    CHECK(zb_handlers_rx(d, 1, 0x0406, zcl, sizeof(zcl), props) == 1);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(d->state, "occupancy")));
    CHECK(zb_handlers_reset_due(60999, &ie, k, sizeof(k)) == 0);
    CHECK(zb_handlers_rx(d, 1, 0x0406, zcl, sizeof(zcl), props) == 0); // same value: deduped, but timer re-armed
    CHECK(zb_handlers_reset_due(61000, &ie, k, sizeof(k)) == 0);        // re-armed at 60999 -> due 120999
    CHECK(zb_handlers_reset_due(120999, &ie, k, sizeof(k)) == 1 && ie == d->ieee && !strcmp(k, "occupancy"));
    CHECK(zb_handlers_reset_apply(d, k));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(d->state, "occupancy")));
    CHECK(!zb_handlers_reset_apply(d, k)); // already false
    CHECK(zb_handlers_rx(d, 1, 0x0406, zcl, sizeof(zcl), props) == 1); // next motion is a change again
    {   // homed checkTransactionId: the same transaction id is not parsed twice; resetOnPowerOff: listed keys -> 0 on "off"
        zb_device_t d2 = { .ieee = 0x1122334455667788ULL + s_opts_desc }; // the transaction ids are remembered per device
        const char *sp[] = { "status", "power", NULL };
        static const uint8_t on1[] = { 0x18, 0x21, 0x0a, 0x00, 0x00, 0x10, 0x01 }, off1[] = { 0x18, 0x22, 0x0a, 0x00, 0x00, 0x10, 0x00 };
        static const uint8_t pw[] = { 0x18, 0x23, 0x0a, 0x0b, 0x05, 0x29, 0x64, 0x00 };
        d2.options = cJSON_Parse("{\"checkTransactionId\":true,\"resetOnPowerOff\":[\"power\"]}");
        CHECK(zb_handlers_rx(&d2, 1, 0x0006, on1, sizeof(on1), sp) == 1);
        cJSON_ReplaceItemInObject(d2.state, "status", cJSON_CreateString("off"));
        CHECK(zb_handlers_rx(&d2, 1, 0x0006, on1, sizeof(on1), sp) == 0);           // repeated tsn 0x21: dropped
        CHECK(!strcmp(cJSON_GetObjectItem(d2.state, "status")->valuestring, "off"));
        CHECK(zb_handlers_rx(&d2, 1, 0x0B04, pw, sizeof(pw), sp) == 1);
        CHECK(cJSON_GetObjectItem(d2.state, "power")->valuedouble == 100);
        CHECK(zb_handlers_rx(&d2, 1, 0x0006, off1, sizeof(off1), sp) >= 1);
        CHECK(cJSON_GetObjectItem(d2.state, "power")->valuedouble == 0);
        cJSON_Delete(d2.options);
        cJSON_Delete(d2.state);
    }
    // restored from flash: still active -> armed by restore
    zb_handlers_reset_forget(d->ieee);
    zb_handlers_reset_restore(d);
    CHECK(zb_handlers_reset_due(200000, &ie, k, sizeof(k)) == 1 && !strcmp(k, "occupancy"));
    set_desc_opt(d, "{}");
    CHECK(zb_handlers_reset_timeout_ms(d, "occupancy") == 0); // no option: no reset
    CHECK(zb_handlers_rx(d, 1, 0x0406, zcl, sizeof(zcl), props) == 0);
    CHECK(zb_handlers_reset_due(900000, &ie, k, sizeof(k)) == 0);
    set_desc_opt(d, NULL);
    cJSON_Delete(d->state);
}

// generic option mechanism (homed): any "<property>ResetTimeout", per-endpoint "<option>_<ep>", device options win
static void test_generic_options(void)
{
    uint64_t ie; char k[40];
    const uint16_t cl[] = { 0x0500, 0x0B04 };
    zb_device_t *d = mkdev(2, cl, 2);
    // IAS vibration (homed ZoneStatus::resetValue) with a USER option only, multi-endpoint key vibration_2
    static const uint8_t ias[] = { 0x19, 0x05, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00 }; // zone status change, alarm1
    const char *pv[] = { "iasVibration", NULL };
    set_opts(d, "{\"multiEp\":true,\"vibrationResetTimeout\":5,\"vibrationResetTimeout_1\":2}");
    zb_handlers_reset_due(0, &ie, k, sizeof(k));
    CHECK(zb_handlers_rx(d, 2, 0x0500, ias, sizeof(ias), pv) > 0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(d->state, "vibration_2")));
    CHECK(zb_handlers_rx(d, 1, 0x0500, ias, sizeof(ias), pv) > 0);
    CHECK(zb_handlers_reset_timeout_ms(d, "vibration_1") == 2000 && zb_handlers_reset_timeout_ms(d, "vibration_2") == 5000);
    CHECK(zb_handlers_reset_due(2000, &ie, k, sizeof(k)) == 1 && !strcmp(k, "vibration_1") && zb_handlers_reset_apply(d, k));
    CHECK(zb_handlers_reset_due(4999, &ie, k, sizeof(k)) == 0);
    CHECK(zb_handlers_reset_due(5000, &ie, k, sizeof(k)) == 1 && !strcmp(k, "vibration_2") && zb_handlers_reset_apply(d, k));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(d->state, "vibration_1")) && cJSON_IsFalse(cJSON_GetObjectItem(d->state, "vibration_2")));
    // lumiData property timeout resets its occupancy key; warning resets sirenMode to "stop"
    del_opts(d);
    set_opts(d, "{\"lumiDataResetTimeout\":1,\"warningResetTimeout\":3}");
    CHECK(zb_handlers_reset_timeout_ms(d, "occupancy") == 1000 && zb_handlers_reset_timeout_ms(d, "sirenMode") == 3000);
    cJSON_AddStringToObject(d->state, "sirenMode", "fire");
    cJSON_AddTrueToObject(d->state, "strobe");
    zb_handlers_reset_restore(d);
    CHECK(zb_handlers_reset_due(9000, &ie, k, sizeof(k)) == 1 && zb_handlers_reset_apply(d, k));
    CHECK(zb_handlers_reset_due(9000, &ie, k, sizeof(k)) == 1 && zb_handlers_reset_apply(d, k));
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(d->state, "sirenMode")), "stop") && cJSON_IsFalse(cJSON_GetObjectItem(d->state, "strobe")));
    // golden: S60 plug style AC voltage report 0x0505 = 2301; description divider 10, user per-endpoint 100 wins
    static const uint8_t volt[] = { 0x18, 0x01, 0x0a, 0x05, 0x05, 0x21, 0xfd, 0x08 };
    const char *pe[] = { "voltage", NULL };
    del_opts(d);
    cJSON_Delete(d->state);
    d->state = NULL;
    set_desc_opt(d, "{\"acVoltageDivider\":10}");
    zb_handlers_rx(d, 1, 0x0B04, volt, sizeof(volt), pe);
    CHECK(cJSON_GetObjectItem(d->state, "voltage_1") && cJSON_GetObjectItem(d->state, "voltage_1")->valuedouble == 230.1);
    set_opts(d, "{\"acVoltageDivider_1\":100}");
    zb_handlers_rx(d, 1, 0x0B04, volt, sizeof(volt), pe);
    CHECK(cJSON_GetObjectItem(d->state, "voltage_1")->valuedouble == 23.01);
    set_desc_opt(d, NULL);
    zb_handlers_reset_forget(d->ieee);
    freedev(d);
}

static void test_props_tuya_lumi(void)
{
    static const uint16_t cl[] = { 0 };
    zb_device_t *d = mkdev(1, cl, 1);
    set_opts(d, "{\"tuyaDataPoints\":{\"1\":{\"name\":\"status\",\"type\":\"bool\",\"action\":true},"
                             "\"2\":{\"name\":\"temperature\",\"type\":\"value\",\"divider\":10},"
                             "\"4\":{\"name\":\"mode\",\"type\":\"enum\",\"action\":true},"
                             "\"5\":{\"name\":\"target\",\"type\":\"value\",\"divider\":2,\"action\":true},"
                             "\"6\":{\"name\":\"electricity\",\"type\":\"raw\"}},"
                             "\"status\":{\"enum\":[\"off\",\"on\"]},\"mode\":{\"enum\":[\"auto\",\"manual\",\"eco\"]},\"target\":{\"max\":30}}");
    // cmd 0x02 report, seq 0x0010, dp1 bool on, dp2 value 235 (23.5), dp4 enum 2
    PROP_EQ(d, "tuyaDataPoints", 0xef00, "09 33 02 00 10 01 01 00 01 01 02 02 00 04 00 00 00 eb 04 04 00 01 02",
            "{\"status\":\"on\",\"temperature\":23.5,\"mode\":\"eco\"}");
    PROP_EQ(d, "tuyaDataPoints", 0xef00, "09 33 01 00 10 02 02 00 04 ff ff ff 9c", "{\"temperature\":-10}");
    PROP_EQ(d, "tuyaDataPoints", 0xef00, "09 33 01 00 10 06 00 00 08 08 fc 00 01 2c 00 00 64", "{\"voltage\":230,\"current\":0.3,\"power\":100}");
    PROP_EQ(d, "tuyaDataPoints", 0xef00, "09 33 01 00 10 09 01 00 01 01", "{}"); // unknown dp
    PROP_EQ(d, "tuyaDataPoints", 0xef00, "09 33 01 00 10 01 01 00 05 01", "{}"); // truncated
    PROP_EQ(d, "tuyaPowerOnStatus", 6, "18 01 0a 02 80 30 02", "{\"powerOnStatus\":\"previous\"}");
    PROP_EQ(d, "tuyaIndicatorMode", 6, "18 01 0a 01 80 30 01", "{\"indicatorMode\":\"default\"}");
    PROP_EQ(d, "tuyaSwitchType", 0xe001, "18 01 0a 30 d0 30 02", "{\"switchType\":\"momentary\"}");
    PROP_EQ(d, "tuyaButtonAction", 6, "19 01 fd 01", "{\"action\":\"doubleClick\"}");
    del_opts(d);
    // LUMI: basic attr 0xFF01 char string TLV: 01 21 (uint16) 0x0BB8=3000mV, 03 28 (int8) 25, 05 21 0x0003 -> outage 2
    strcpy(d->model, "lumi.weather");
    d->power_source = 3;
    PROP_EQ(d, "lumiData", 0, "1c 5f 11 01 0a 01 ff 42 0c 01 21 b8 0b 03 28 19 05 21 03 00 64 10 01",
            "{\"battery\":100,\"temperature\":25,\"outageCount\":2}");
    // 0xFCC0 attr 0x00F7 octet string: 0x95 float energy 1.5, 0x96 float 2305 -> 230.5V, 0x98 float 12.345 -> 12.35 W
    PROP_EQ(d, "lumiData", 0xfcc0, "1c 5f 11 01 0a f7 00 41 12 95 39 00 00 c0 3f 96 39 00 10 10 45 98 39 1f 85 45 41",
            "{\"energy\":1.5,\"voltage\":230.5,\"power\":12.35}");
    PROP_EQ(d, "lumiData", 0xfcc0, "1c 5f 11 01 0a 01 02 10 01", "{\"statusMemory\":true}");
    PROP_EQ(d, "lumiData", 6, "18 01 0a 00 00 10 01", "{}"); // wrong cluster
    PROP_EQ(d, "lumiButtonAction", 6, "18 01 0a 00 80 20 02", "{\"action\":\"doubleClick\"}");
    PROP_EQ(d, "lumiSwitchAction", 0x12, "18 01 0a 55 00 21 01 00", "{\"action\":\"singleClick\"}");
    PROP_EQ(d, "lumiSwitchAction", 0x12, "18 01 0a 55 00 21 ff 00", "{\"action\":\"release\"}");
    freedev(d);
}

// homed properties/tuya.cpp + actions/tuya.cpp: covers, thermostat programs, LED controller, thresholds, IR blaster
static const char *txhex(int i)
{
    int o = 0;
    for (int k = 0; k < tx_len[i]; k++) o += snprintf(g_tx + o, sizeof(g_tx) - (size_t)o, k == 1 ? "XX" : "%02x", tx_buf[i][k]);
    snprintf(g_tx + o, sizeof(g_tx) - (size_t)o, "@%04x", tx_cluster[i]);
    return g_tx;
}
static void test_tuya_ext(void)
{
    static const uint16_t cl[] = { 0, 6, 8, 0x102, 0xe001, 0xed00, 0xe004, 0xef00 };
    zb_device_t *d = mkdev(1, cl, 8);
    const char *r;
    set_opts(d, "{\"operationMode\":{\"enum\":[\"command\",\"event\"]},\"programDataPoints\":[109,110,111,112,113,114,115]}");
    // cover motor: dp 2 value 30 -> position 70 (100 = closed), dp 3 value 100 -> closed
    PROP_EQ(d, "tuyaCoverMotor", 0xef00, "09 33 02 00 10 02 02 00 04 00 00 00 1e", "{\"cover\":\"open\",\"position\":70}");
    PROP_EQ(d, "tuyaCoverMotor", 0xef00, "09 33 02 00 10 03 02 00 04 00 00 00 64", "{\"cover\":\"closed\",\"position\":0}");
    PROP_EQ(d, "tuyaOperationMode", 6, "18 01 0a 04 80 30 01", "{\"operationMode\":\"event\"}");
    PROP_EQ(d, "tuyaCoverSwitch", 0x102, "18 01 0a 00 f0 30 02 01 f0 30 00 02 f0 30 01",
            "{\"event\":\"close\",\"calibration\":true,\"reverse\":true}");
    PROP_EQ(d, "tuyaButtonScene", 6, "01 05 fd 00 00 03", "{\"scene\":3}");
    PROP_EQ(d, "tuyaLevel", 8, "18 01 0a 00 f0 21 f4 01", "{\"level\":128}");
    PROP_EQ(d, "tuyaThreshold", 0xe001, "09 01 e7 01 01 00 0d 03 00 00 fa",
            "{\"currentThreshold\":13,\"currentProtection\":true,\"voltageHigh\":250,\"voltageProtectionHigh\":false}");
    // LED controller dp 0x3D: color H=0 S=1000 -> red; white T=500 -> 327 mired
    PROP_EQ(d, "tuyaLedController", 0xef00, "09 33 02 00 10 3d 00 00 0b 00 01 00 14 00 00 00 03 e8 03 e8", "{\"color\":[255,0,0],\"colorMode\":true}");
    PROP_EQ(d, "tuyaLedController", 0xef00, "09 33 02 00 10 3d 00 00 09 00 00 00 14 00 03 e8 01 f4", "{\"colorTemperature\":327,\"colorMode\":false}");
    // holiday program dp 0x70: 6 x (hour, minute, temperature)
    r = prop(d, "tuyaHolidayThermostatProgram", 0xef00, "09 33 02 00 10 70 00 00 12 06 00 14 08 1e 12 0b 00 14 0c 00 14 11 00 15 16 00 10");
    CHECK(strstr(r, "\"weekdayP1Hour\":6,\"weekdayP1Minute\":0,\"weekdayP1Temperature\":20,\"weekdayP2Hour\":8,\"weekdayP2Minute\":30") != NULL);
    CHECK(strstr(r, "\"weekdayP6Temperature\":16}") != NULL);
    // daily program, default type (4 transitions): dp 109 = monday
    r = prop(d, "tuyaDailyThermostatProgram", 0xef00, "09 33 02 00 10 6d 00 00 11 01 06 00 00 c8 08 1e 00 aa 11 00 00 d2 16 00 00 b4");
    CHECK(!strcmp(r, "{\"mondayP1Hour\":6,\"mondayP1Minute\":0,\"mondayP1Temperature\":20,\"mondayP2Hour\":8,\"mondayP2Minute\":30,"
                     "\"mondayP2Temperature\":17,\"mondayP3Hour\":17,\"mondayP3Minute\":0,\"mondayP3Temperature\":21,"
                     "\"mondayP4Hour\":22,\"mondayP4Minute\":0,\"mondayP4Temperature\":18}"));
    PROP_EQ(d, "tuyaDailyThermostatProgram", 0xef00, "09 33 02 00 10 6c 00 00 01 01", "{}"); // dp not in programDataPoints
    // moes program dp 0x65: temperature byte / 2
    r = prop(d, "tuyaMoesThermostatProgram", 0xef00, "09 33 02 00 10 65 00 00 24 06 00 28 08 00 2a 12 00 26 16 00 24"
                                                      " 07 00 28 09 00 2a 12 00 26 16 00 24 07 00 28 09 00 2a 12 00 26 16 00 24");
    CHECK(strstr(r, "{\"weekdayP1Hour\":6,\"weekdayP1Minute\":0,\"weekdayP1Temperature\":20,") == r);
    CHECK(strstr(r, "\"sundayP4Temperature\":18}") != NULL);

    // actions
    ACT_EQ(d, "tuyaOperationMode", "operationMode", "\"event\"", "00XX0204803001@0006/1");
    ACT_EQ(d, "tuyaOperationMode", "operationMode", "\"bad\"", "ERR0");
    r = act(d, "tuyaCoverMotor", "cover", "\"open\"");
    CHECK(!strncmp(r, "01XX00", 6) && !strcmp(r + 10, "0104000100@ef00/1"));
    r = act(d, "tuyaCoverMotor", "position", "30");
    CHECK(!strcmp(r + 10, "0202000400000046@ef00/1"));
    ACT_EQ(d, "tuyaCoverSwitch", "calibration", "true", "00XX0201f03000@0102/1");
    ACT_EQ(d, "tuyaCoverSwitch", "reverse", "true", "00XX0202f03001@0102/1");
    ACT_EQ(d, "tuyaLevel", "level", "128", "01XXf0f6016400@0008/1");
    ACT_EQ(d, "tuyaThreshold", "currentThreshold", "13", "01XXe70101000d@e001/1");
    ACT_EQ(d, "tuyaThreshold", "voltageProtectionHigh", "true", "ERR0"); // no voltageHigh known yet
    cJSON_AddNumberToObject(d->state = d->state ? d->state : cJSON_CreateObject(), "voltageHigh", 250);
    ACT_EQ(d, "tuyaThreshold", "voltageProtectionHigh", "false", "01XXe7030000fa@e001/1");
    r = act(d, "tuyaLedController", "color", "[255,0,0]");
    CHECK(!strcmp(r + 10, "3d00000b0001001400000003e803e8@ef00/1"));
    r = act(d, "tuyaLedController", "colorTemperature", "327");
    CHECK(!strcmp(r + 10, "3d000009000000140003e801f3@ef00/1"));
    // holiday: weekdayP1Hour=6 on an empty program -> defaults (i*4 h, 0 min, 21 C)
    r = act(d, "tuyaHolidayThermostatProgram", "weekdayP1Hour", "6");
    CHECK(!strcmp(r + 10, "70000012060015040015080015" "0c0015100015140015@ef00/1"));
    ACT_EQ(d, "tuyaHolidayThermostatProgram", "fooP1Hour", "6", "ERR-1");
    ACT_EQ(d, "tuyaHolidayThermostatProgram", "weekdayP1Foo", "6", "ERR0"); // served key prefix, bad suffix
    // the stored value is the base of the next key
    r = act(d, "tuyaHolidayThermostatProgram", "weekdayP1Minute", "30");
    CHECK(!strcmp(r + 10, "70000012061e15040015080015" "0c0015100015140015@ef00/1"));
    // daily default type: monday is dp 109, empty program -> defaults (i*6 h, 21 C)
    r = act(d, "tuyaDailyThermostatProgram", "mondayP2Temperature", "19.5");
    CHECK(!strcmp(r + 10, "6d000011010000" "00d2060000c30c0000d2120000d2@ef00/1"));
    // moes: weekdayP1Hour/Minute are already in the state (6:30, set above)
    r = act(d, "tuyaMoesThermostatProgram", "weekdayP1Temperature", "22");
    CHECK(!strcmp(r + 10, "65000024" "061e2c06002a0c002a12002a" "00002a06002a0c002a12002a" "00002a06002a0c002a12002a@ef00/1"));
    ACT_EQ(d, "tuyaIRLearn", "learn", "true", "01XX007b227374756479223a307d@e004/1");

    // IR: learning transfer (device -> us)
    tx_n = 0;
    prop(d, "tuyaIRCode", 0xed00, "01 07 00 01 00 0a 00 00 00 00 00 00 00 04 e0 01 02 00 00");
    CHECK(tx_n == 2);
    CHECK(!strcmp(txhex(0), "01XX01000100" "0a00000000000000" "04e0010200" "00@ed00"));
    CHECK(!strcmp(txhex(1), "01XX02010000000000" "38@ed00"));
    tx_n = 0;
    prop(d, "tuyaIRCode", 0xed00, "01 08 03 00 01 00 00 00 00 00 0a 01 02 03 04 05 06 07 08 09 0a 37");
    CHECK(tx_n == 1 && !strcmp(txhex(0), "01XX040001000000@ed00"));
    tx_n = 0;
    PROP_EQ(d, "tuyaIRCode", 0xed00, "01 09 05 01 00", "{\"irCode\":\"AQIDBAUGBwgJCg==\"}");
    CHECK(tx_n == 1 && !strcmp(txhex(0), "01XX007b227374756479223a317d@e004"));
    // IR: sending a code (device fetches our message)
    r = act(d, "tuyaIRCode", "irCode", "\"AbC\"");
    CHECK(!strcmp(r, "01XX00" "0000" "51000000" "00000000" "04e001020000@ed00/1"));
    tx_n = 0;
    prop(d, "tuyaIRCode", 0xed00, "01 0a 02 01 00 00 00 00 00 38");
    CHECK(tx_n == 1 && !strncmp(txhex(0), "01XX030001000000000038" "7b2264656c6179223a3330302c", 48));
    freedev(d);
}

static void test_actions(void)
{
    static const uint16_t cl[] = { 0, 6, 8, 0x300, 0x102, 0x201, 0x406, 0xef00 };
    zb_device_t *d = mkdev(1, cl, 8);
    ACT_EQ(d, "status", "status", "\"on\"", "01XX01@0006/1");
    ACT_EQ(d, "status", "status", "\"off\"", "01XX00@0006/1");
    ACT_EQ(d, "status", "status", "\"toggle\"", "01XX02@0006/1");
    ACT_EQ(d, "status", "status", "true", "01XX01@0006/1");
    ACT_EQ(d, "status", "status", "30", "01XX42002c010000@0006/1");
    ACT_EQ(d, "status", "status", "\"bad\"", "ERR0");
    ACT_EQ(d, "level", "level", "128", "01XX04800000@0008/1");
    ACT_EQ(d, "level", "level", "\"300\"", "01XX04fe0000@0008/1");
    ACT_EQ(d, "colorTemperature", "colorTemperature", "370", "01XX0a72010000@0300/1");
    ACT_EQ(d, "colorXY", "color", "[255,0,0]", "01XX07dba379540000@0300/1");
    ACT_EQ(d, "colorHS", "color", "[0,0,255]", "01XX06a9fe0000@0300/1");
    ACT_EQ(d, "colorXY", "color", "[1,2]", "ERR0");
    ACT_EQ(d, "coverStatus", "cover", "\"close\"", "01XX01@0102/1");
    ACT_EQ(d, "coverPosition", "position", "30", "01XX0546@0102/1");
    ACT_EQ(d, "thermostat", "targetTemperature", "21.5", "00XX021200296608@0201/1");
    ACT_EQ(d, "thermostat", "systemMode", "\"heat\"", "00XX021c003004@0201/1");
    ACT_EQ(d, "occupancyTimeout", "occupancyTimeout", "90", "00XX021000215a00@0406/1");
    ACT_EQ(d, "powerOnStatus", "powerOnStatus", "\"previous\"", "00XX02034030ff@0006/1");
    ACT_EQ(d, "childLock", "childLock", "true", "00XX0201003001@0204/1");
    ACT_EQ(d, "switchType", "switchType", "\"momentary\"", "00XX0200003001@0007/1");
    // tuya
    set_opts(d, "{\"tuyaDataPoints\":{\"1\":{\"name\":\"status\",\"type\":\"bool\",\"action\":true},"
                             "\"4\":{\"name\":\"mode\",\"type\":\"enum\",\"action\":true},"
                             "\"5\":{\"name\":\"target\",\"type\":\"value\",\"divider\":2,\"action\":true},"
                             "\"7\":{\"name\":\"status_2\",\"type\":\"bool\",\"action\":true},"
                             "\"8\":{\"name\":\"ro\",\"type\":\"bool\"}},"
                             "\"mode\":{\"enum\":[\"auto\",\"manual\",\"eco\"]},\"target\":{\"max\":30}}");
    // payload: seq(2) dp type len(2) data; seq = tsn -> mask "XX" covers only ZCL tsn, seq is a separate counter
    const char *r = act(d, "tuyaDataPoints", "status", "\"on\"");
    CHECK(!strncmp(r, "01XX0000", 8) && !strcmp(r + 10, "010100010" "1@ef00/1"));
    r = act(d, "tuyaDataPoints", "mode", "\"manual\"");
    CHECK(!strcmp(r + 10, "0404000101@ef00/1"));
    r = act(d, "tuyaDataPoints", "target", "50"); // clamped to max 30, *2 = 60
    CHECK(!strcmp(r + 10, "050200040000003c@ef00/1"));
    r = act(d, "tuyaDataPoints", "status_2", "\"off\"");
    CHECK(!strcmp(r + 10, "0701000100@ef00/1"));
    ACT_EQ(d, "tuyaDataPoints", "ro", "true", "ERR0"); // no "action":true
    // xyzroe/XZG#273 MOES TS0601 TRV: what the HA climate sends (temp_cmd_t, pr_mode_cmd_t) -> data point writes
    set_opts(d, "{\"tuyaDataPoints\":{\"1\":{\"action\":true,\"name\":\"operationMode\",\"type\":\"enum\"},"
                             "\"2\":{\"action\":true,\"name\":\"targetTemperature\",\"type\":\"value\"},"
                             "\"3\":{\"divider\":10,\"name\":\"temperature\",\"type\":\"value\"}},"
                             "\"operationMode\":{\"enum\":[\"program\",\"manual\",\"temporary\",\"away\"]},"
                             "\"targetTemperature\":{\"max\":35,\"min\":10}}");
    r = act(d, "tuyaDataPoints", "targetTemperature", "22");
    CHECK(!strcmp(r + 10, "0202000400000016@ef00/1"));
    r = act(d, "tuyaDataPoints", "targetTemperature", "21.5"); // no divider: whole degrees only (HA step must be 1)
    CHECK(!strcmp(r + 10, "0202000400000016@ef00/1"));
    r = act(d, "tuyaDataPoints", "targetTemperature", "5"); // clamped to min 10
    CHECK(!strcmp(r + 10, "020200040000000a@ef00/1"));
    r = act(d, "tuyaDataPoints", "operationMode", "\"manual\"");
    CHECK(!strcmp(r + 10, "0104000101@ef00/1"));
    r = act(d, "tuyaDataPoints", "temperature", "20"); // read-only data point
    CHECK(!strncmp(r, "ERR", 3));
    ACT_EQ(d, "tuyaPowerOnStatus", "powerOnStatus", "\"on\"", "00XX02028030" "01@0006/1");
    ACT_EQ(d, "tuyaIndicatorMode", "indicatorMode", "\"inverted\"", "00XX0201803002@0006/1");
    ACT_EQ(d, "tuyaSwitchType", "switchType", "\"static\"", "00XX0230d03001@e001/1");
    del_opts(d);
    // lumi (manufacturer specific write: fc 04 + code 5f11, tsn at index 3)
    ACT_EQ(d, "lumiSwitchStatusMemory", "statusMemory", "true", "045f11XX0201021001@fcc0/1");
    ACT_EQ(d, "lumiLightStatusMemory", "statusMemory", "false", "045f11XX0219ff1000@0000/1");
    ACT_EQ(d, "lumiCoverPosition", "position", "50", "00XX02550039" "00004842@000d/1");
    ACT_EQ(d, "lumiCoverStatus", "cover", "\"stop\"", "00XX025500210200@0013/1");
    CHECK(zb_action_find("status") != NULL && zb_action_find("nope") == NULL);
    freedev(d);
}

static void test_dispatch(void)
{
    static const uint16_t cl[] = { 0, 6 };
    zb_device_t *d = mkdev(2, cl, 2);
    d->power_source = 1; // mains: homed recognizeDevice gives on/off only to mains devices
    uint8_t b[32];
    int n = hex("18 01 0a 00 00 10 01", b);
    CHECK(zb_handlers_rx(d, 2, 6, b, (uint16_t)n, NULL) == 1); // generic: status_2
    CHECK(cJSON_IsString(cJSON_GetObjectItem(d->state, "status_2")) && !strcmp(cJSON_GetObjectItem(d->state, "status_2")->valuestring, "on"));
    CHECK(zb_handlers_rx(d, 2, 6, b, (uint16_t)n, NULL) == 0); // unchanged
    n = hex("01 10 02", b);
    CHECK(zb_handlers_rx(d, 1, 6, b, (uint16_t)n, NULL) == 1); // action_1 (event key always changed)
    CHECK(zb_handlers_rx(d, 1, 6, b, (uint16_t)n, NULL) == 1);
    const char *props[] = { "level", NULL }; // description lists only level: status report ignored
    n = hex("18 01 0a 00 00 10 00", b);
    CHECK(zb_handlers_rx(d, 1, 6, b, (uint16_t)n, props) == 0);
    // set with suffix -> ep 2, generic action
    tx_n = 0;
    cJSON *v = cJSON_Parse("{\"status_2\":\"off\",\"unknown\":1}");
    CHECK(zb_handlers_set(d, 0, v, NULL) == 1 && tx_n == 1 && tx_ep[0] == 2 && tx_cluster[0] == 6);
    cJSON_Delete(v);
    v = cJSON_Parse("{\"unknown\":1}");
    CHECK(zb_handlers_set(d, 0, v, NULL) < 0);
    cJSON_Delete(v);
    // single endpoint -> no suffix; multiEp option forces it
    d->n_ep = 1;
    n = hex("18 01 0a 00 00 10 01", b);
    zb_handlers_rx(d, 1, 6, b, (uint16_t)n, NULL);
    CHECK(cJSON_GetObjectItem(d->state, "status") != NULL);
    set_opts(d, "{\"multiEp\":true}");
    zb_handlers_rx(d, 1, 6, b, (uint16_t)n, NULL);
    CHECK(cJSON_GetObjectItem(d->state, "status_1") != NULL);
    CHECK(zb_handlers_generic_props(0x402) && !strcmp(zb_handlers_generic_props(0x402)[0], "temperature"));
    CHECK(zb_handlers_generic_props(0x1234) == NULL);
    freedev(d);
}

// ---------- MQTT ----------
static char pub_topic[32][96], pub_data[32][256];
static int pub_retain[32], pub_n, sub_n, mqtt_up = 1;
static char sub_topic[8][96];
static uint32_t g_now = 1000;
static int m_pub(const char *t, const char *data, int len, int qos, int retain)
{
    (void)qos;
    if (!mqtt_up) return -1;
    if (pub_n < 32) { snprintf(pub_topic[pub_n], 96, "%s", t); snprintf(pub_data[pub_n], 256, "%.*s", len, data); pub_retain[pub_n] = retain; pub_n++; }
    return 0;
}
static int m_sub(const char *t, int q) { (void)q; if (sub_n < 8) snprintf(sub_topic[sub_n++], 96, "%s", t); return 0; }
static const char *m_base(void) { return "XZG"; }
static uint32_t m_now(void) { return g_now; }
static zb_device_t *g_mdev;
static zb_device_t *m_find(uint64_t ieee) { return g_mdev && g_mdev->ieee == ieee ? g_mdev : NULL; }
static char set_json[128], cmd_name[32], cmd_json[128];
static uint64_t set_ieee;
static int m_set(uint64_t ieee, uint8_t ep, const char *js) { (void)ep; set_ieee = ieee; snprintf(set_json, sizeof(set_json), "%s", js); return 0; }
static int m_cmd(const char *name, const char *js) { snprintf(cmd_name, 32, "%s", name); snprintf(cmd_json, 128, "%s", js); return 0; }
static cJSON *m_status(void) { return cJSON_Parse("{\"state\":\"up\",\"adapter\":\"zstack\",\"channel\":11,\"panId\":\"1a62\",\"permitJoin\":0,\"devices\":1}"); }

static void test_mqtt(void)
{
    static const zb_mqtt_io_t io = { m_pub, m_sub, m_base, m_now, NULL };
    static const zb_mqtt_core_t core = { m_find, m_set, m_cmd, m_status };
    zb_mqtt_set_io(&io);
    zb_mqtt_set_core(&core);
    static const uint16_t cl[] = { 6 };
    g_mdev = mkdev(1, cl, 1);
    char id[17];
    zb_mqtt_ieee_str(g_mdev->ieee, id);
    CHECK(!strcmp(id, "00124b0012345678"));
    uint64_t x;
    CHECK(zb_mqtt_parse_ieee("00124B0012345678", 16, &x) && x == g_mdev->ieee);
    CHECK(!zb_mqtt_parse_ieee("00124b001234567g", 16, &x));

    pub_n = sub_n = 0;
    zb_mqtt_on_connect();
    CHECK(sub_n == 3 && !strcmp(sub_topic[0], "XZG/zigbee/+/set") && !strcmp(sub_topic[1], "XZG/zigbee/+/set/+") && !strcmp(sub_topic[2], "XZG/zigbee/cmd/+"));
    CHECK(pub_n == 1 && !strcmp(pub_topic[0], "XZG/zigbee/status") && pub_retain[0] == 1 && strstr(pub_data[0], "\"state\":\"up\""));

    // state publish + dedup + rate limit
    pub_n = 0;
    g_mdev->state = cJSON_Parse("{\"status\":\"on\",\"power\":12.3}");
    zb_mqtt_publish_device(g_mdev, false);
    CHECK(pub_n == 1 && !strcmp(pub_topic[0], "XZG/zigbee/00124b0012345678/state") && pub_retain[0] == 1);
    CHECK(!strcmp(pub_data[0], "{\"status\":\"on\",\"power\":12.3,\"linkQuality\":120}"));
    g_now += 1000;
    zb_mqtt_publish_device(g_mdev, false); // identical
    CHECK(pub_n == 1);
    zb_mqtt_publish_device(g_mdev, true); // forced
    CHECK(pub_n == 2);
    cJSON_ReplaceItemInObject(g_mdev->state, "power", cJSON_CreateNumber(13));
    g_now += 50; // < ZB_MQTT_MIN_MS -> postponed
    zb_mqtt_publish_device(g_mdev, false);
    CHECK(pub_n == 2);
    zb_mqtt_tick();
    CHECK(pub_n == 2);
    g_now += 200;
    zb_mqtt_tick();
    CHECK(pub_n == 3 && strstr(pub_data[2], "\"power\":13"));
    zb_mqtt_tick();
    CHECK(pub_n == 3);
    // events: published once, removed, identical click published again
    cJSON_AddStringToObject(g_mdev->state, "action", "singleClick");
    zb_mqtt_publish_device(g_mdev, false);
    CHECK(pub_n == 4 && strstr(pub_data[3], "singleClick") && !cJSON_GetObjectItem(g_mdev->state, "action"));
    cJSON_AddStringToObject(g_mdev->state, "action", "singleClick");
    zb_mqtt_publish_device(g_mdev, false);
    CHECK(pub_n == 5);
    zb_mqtt_publish_device(g_mdev, false); // no event, unchanged -> dedup
    CHECK(pub_n == 5);
    // retain option false
    g_now += 1000;
    g_mdev->options = cJSON_Parse("{\"retain\":false}");
    cJSON_ReplaceItemInObject(g_mdev->state, "power", cJSON_CreateNumber(14));
    zb_mqtt_publish_device(g_mdev, false);
    CHECK(pub_n == 6 && pub_retain[5] == 0);
    // global rate limit: 20/s
    g_now += 5000;
    int before = pub_n;
    for (int i = 0; i < 25; i++) zb_mqtt_publish_device(g_mdev, true), g_now += ZB_MQTT_MIN_MS;
    CHECK(pub_n - before >= 20 && pub_n <= 32);
    zb_mqtt_stats_t st;
    zb_mqtt_stats(&st);
    CHECK(st.deduped >= 2 && st.postponed >= 1);
    // broker down: pending, re-sent on tick when up
    g_now += 2000;
    mqtt_up = 0;
    cJSON_ReplaceItemInObject(g_mdev->state, "power", cJSON_CreateNumber(15));
    zb_mqtt_publish_device(g_mdev, false);
    mqtt_up = 1;
    pub_n = 0;
    g_now += 300;
    zb_mqtt_tick();
    CHECK(pub_n == 1 && strstr(pub_data[0], "\"power\":15"));
    zb_mqtt_publish_state(g_mdev->ieee); // via core find -> dedup
    CHECK(pub_n == 1);

    // avail / event / remove
    pub_n = 0;
    zb_mqtt_publish_avail(g_mdev->ieee, false);
    CHECK(!strcmp(pub_topic[0], "XZG/zigbee/00124b0012345678/avail") && !strcmp(pub_data[0], "offline") && pub_retain[0]);
    zb_mqtt_publish_event("joined", g_mdev->ieee, NULL);
    CHECK(!strcmp(pub_topic[1], "XZG/zigbee/event") && !strcmp(pub_data[1], "{\"event\":\"joined\",\"ieee\":\"00124b0012345678\"}") && !pub_retain[1]);
    zb_mqtt_remove(g_mdev->ieee);
    CHECK(pub_n == 4 && !strcmp(pub_data[2], "") && pub_retain[2] && !strcmp(pub_topic[3], "XZG/zigbee/00124b0012345678/avail") && disc_removed == g_mdev->ieee);

    // incoming
#define RX(t, dta) zb_mqtt_on_data(t, (int)strlen(t), dta, (int)strlen(dta))
    set_json[0] = 0;
    CHECK(RX("XZG/zigbee/00124b0012345678/set", "{\"status\":\"on\"}") && set_ieee == g_mdev->ieee && !strcmp(set_json, "{\"status\":\"on\"}"));
    CHECK(RX("XZG/zigbee/00124b0012345678/set/level", "128") && !strcmp(set_json, "{\"level\":128}"));
    CHECK(RX("XZG/zigbee/00124b0012345678/set/status_2", "toggle") && !strcmp(set_json, "{\"status_2\":\"toggle\"}"));
    CHECK(RX("XZG/zigbee/00124b0012345678/set/color", "[1,2,3]") && !strcmp(set_json, "{\"color\":[1,2,3]}"));
    set_json[0] = 0;
    CHECK(RX("XZG/zigbee/00124b0012345678/set", "notjson") && set_json[0] == 0);
    CHECK(RX("XZG/zigbee/00124b0012345678/set", "{}") && set_json[0] == 0);
    CHECK(!RX("XZG/zigbee/00124b0012345678/state", "{}"));
    CHECK(!RX("XZG/zigbee/zz124b0012345678/set", "{}"));
    CHECK(!RX("XZG/cmd/restart", ""));
    CHECK(!RX("other/zigbee/00124b0012345678/set", "{}"));
    CHECK(RX("XZG/zigbee/cmd/permitJoin", "{\"time\":180}") && !strcmp(cmd_name, "permitJoin") && !strcmp(cmd_json, "{\"time\":180}"));
    cmd_name[0] = 0;
    CHECK(RX("XZG/zigbee/cmd/remove", "garbage") && cmd_name[0] == 0);
    CHECK(RX("XZG/zigbee/cmd/reinterview", "") && !strcmp(cmd_name, "reinterview") && !strcmp(cmd_json, "{}"));
    zb_mqtt_stats(&st);
    CHECK(st.rx_set == 4 && st.rx_cmd == 2 && st.rx_bad >= 3);
    freedev(g_mdev);
}

// Generic mode = homed recognizeDevice: every cluster of the shared table, one read-attributes response each.
// Leleka AQ1 (7c2c67fffe5890b4, no description) values are the real ones from the S3 .80 diag (ep 5 0402 = 4590,
// ep 6 0405 = 2443, ep 7 0403 = 1009, ep 4 0400 = 0, ep 3 000c/0055 = 0.0f): the device itself sends 45.9 on the
// temperature cluster and 24.43 on the humidity cluster, the mapping is by cluster as in homed.
typedef struct { uint16_t c; const char *frame, *key; double v; } gen_case_t;
static void test_generic_table(void)
{
    static const gen_case_t cs[] = {
        { 0x0402, "18 01 01 0000 00 29 ee11", "temperature", 45.9 },      // Leleka ep 5
        { 0x0405, "18 01 01 0000 00 21 8b09", "humidity", 24.43 },        // Leleka ep 6
        { 0x0403, "18 01 01 0000 00 29 f103", "pressure", 100.9 },        // Leleka ep 7 (kPa as homed)
        { 0x0400, "18 01 01 0000 00 21 0000", "illuminance", 0 },         // Leleka ep 4
        { 0x000C, "18 01 01 5500 00 39 00000000", "analogInput", 0 },     // Leleka ep 3
        { 0x0400, "18 01 0a 0000 21 1127", "illuminance", 10 },           // 10^((10001-1)/10000) = 10 lx
        { 0x0405, "18 01 0a 0000 21 1027", "humidity", 100 },
        { 0x0405, "18 01 0a 0000 21 b80b", "humidity", 30 },              // 3000 -> 30 (homed: <= 100 stays)
        { 0x0408, "18 01 0a 0000 21 8813", "moisture", 50 },
        { 0x040D, "18 01 0a 0000 39 6f00d839", "co2", 412 },              // 0.000412 -> ppm
        { 0x042A, "18 01 0a 0000 39 00004841", "pm25", 12.5 },
        { 0x042E, "18 01 0a 0000 39 00001643", "voc", 150 },
        { 0x0008, "18 01 0a 0000 20 19", "level", 25 },
        { 0x0102, "18 01 0a 0800 20 32", "position", 50 },
    };
    static const uint16_t cl[] = { 0 };
    zb_device_t *d = mkdev(1, cl, 1);
    d->power_source = 4; // DC = mains (Leleka AQ1)
    uint8_t b[32];
    for (size_t i = 0; i < sizeof(cs) / sizeof(cs[0]); i++)
    {
        int n = hex(cs[i].frame, b);
        cJSON_Delete(d->state); d->state = NULL;
        zb_handlers_rx(d, 1, cs[i].c, b, (uint16_t)n, NULL);
        const cJSON *v = d->state ? cJSON_GetObjectItem(d->state, cs[i].key) : NULL;
        bool ok = cJSON_IsNumber(v) && fabs(v->valuedouble - cs[i].v) < 0.01;
        if (!ok) printf("  generic %04x %s: %s\n", cs[i].c, cs[i].key, v ? cJSON_PrintUnformatted(v) : "missing");
        CHECK(ok);
    }
    int n = hex("18 01 0a 0000 18 01", b); // occupancy bitmap
    cJSON_Delete(d->state); d->state = NULL;
    zb_handlers_rx(d, 1, 0x0406, b, (uint16_t)n, NULL);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(d->state, "occupancy")));
    // power conditions (homed batteryPowered): battery only on battery devices, on/off + level only on mains ones
    n = hex("18 01 0a 2100 20 c8", b);
    cJSON_Delete(d->state); d->state = NULL;
    CHECK(zb_handlers_rx(d, 1, 0x0001, b, (uint16_t)n, NULL) == 0 && zb_generic_find(d, 0x0001) == NULL);
    d->power_source = 3;
    CHECK(zb_handlers_rx(d, 1, 0x0001, b, (uint16_t)n, NULL) == 1 && cJSON_GetObjectItem(d->state, "battery"));
    n = hex("18 01 0a 0000 10 01", b);
    CHECK(zb_handlers_rx(d, 1, 0x0006, b, (uint16_t)n, NULL) == 0 && zb_generic_find(d, 0x0006) == NULL);
    // table: every measurement cluster has its homed reporting (attr/type/min/max/change) and one expose
    const zb_generic_t *g = zb_generic_find(NULL, 0x0402);
    CHECK(g && g->bind && g->n_rep == 1 && g->rep[0].type == 0x29 && g->rep[0].min == 10 && g->rep[0].max == 3600 && g->rep[0].change == 10);
    g = zb_generic_find(NULL, 0x040D);
    CHECK(g && g->n_rep == 1 && g->rep[0].type == 0x39 && !strcmp(g->exposes[0], "co2"));
    g = zb_generic_find(NULL, 0x0B04);
    CHECK(g && g->n_rep == 3 && g->rep[2].attr == 0x050B && !strcmp(g->exposes[2], "power"));
    g = zb_generic_find(NULL, 0x0500);
    CHECK(g && !g->bind && !strcmp(g->exposes[0], "alarm"));
    freedev(d);
}

// stage 3: switchMode and LUMI (homed properties/lumi.cpp, actions/lumi.cpp, common EnumProperty/EnumAction)
static void test_lumi_ext(void)
{
    static const uint16_t cl[] = { 0, 7, 0x0D, 0x0C, 0x12, 0x13, 0x101, 0xFCC0 };
    zb_device_t *d = mkdev(1, cl, 8);
    set_opts(d, "{\"switchMode\":{\"enum\":[\"control\",\"decoupled\"]},\"operationMode\":{\"enum\":[\"command\",\"event\"]},"
                             "\"indicatorMode\":{\"enum\":{\"0\":\"normal\",\"1\":\"reverse\"}},\"language\":{\"enum\":[\"chinese\",\"english\"]},"
                             "\"fanMode\":{\"enum\":[\"low\",\"medium\",\"high\",\"auto\"]},\"systemMode\":{\"enum\":[\"off\",\"heat\",\"cool\",\"fan\"]},"
                             "\"sensitivityMode\":{\"enum\":[\"low\",\"medium\",\"high\"]},\"event\":{\"enum\":[\"enter\",\"leave\"]}}");
    // switchMode (switch configuration 0x0010)
    PROP_EQ(d, "switchMode", 7, "18 01 0a 10 00 30 01", "{\"switchMode\":\"decoupled\"}");
    ACT_EQ(d, "switchMode", "switchMode", "\"decoupled\"", "00XX02100030" "01@0007/1");
    ACT_EQ(d, "switchMode", "switchMode", "\"nope\"", "ERR0");
    // LUMI enum actions: uint8 on 0xFCC0, manufacturer 0x115F
    ACT_EQ(d, "lumiSwitchMode", "switchMode", "\"control\"", "045f11XX0200022000@fcc0/1");
    ACT_EQ(d, "lumiOperationMode", "operationMode", "\"event\"", "045f11XX0209002001@fcc0/1");
    ACT_EQ(d, "lumiIndicatorMode", "indicatorMode", "\"reverse\"", "045f11XX02f0002001@fcc0/1");
    ACT_EQ(d, "lumiLanguage", "language", "\"english\"", "045f11XX0210022001@fcc0/1");
    // lumiData: switchMode / indicatorMode / statusMemory as plain attributes of 0xFCC0
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 00 02 20 01 f0 00 20 01 01 02 10 01", "{\"switchMode\":\"decoupled\",\"indicatorMode\":\"reverse\",\"statusMemory\":true}");
    // cover: analog output float 25.0, inverted -> 75
    PROP_EQ(d, "lumiCover", 0x0D, "18 01 0a 55 00 39 00 00 c8 41", "{\"cover\":\"open\",\"position\":25}");
    if (!d->options) d->options = cJSON_CreateObject();
    cJSON_AddBoolToObject(d->options, "invertCover", true);
    PROP_EQ(d, "lumiCover", 0x0D, "18 01 0a 55 00 39 00 00 c8 41", "{\"cover\":\"open\",\"position\":75}");
    PROP_EQ(d, "lumiCover", 0x0D, "18 01 0a 55 00 39 00 00 c8 42", "{\"cover\":\"closed\",\"position\":0}"); // 100.0f inverted
    ACT_EQ(d, "lumiCoverStop", "cover", "\"stop\"", "00XX0255002102" "00@0013/1");
    ACT_EQ(d, "lumiCoverStop", "cover", "\"open\"", "ERR0");
    // dimmer / cube
    PROP_EQ(d, "lumiDimmerAction", 0xFCC0, "1c 5f 11 01 0a 33 02 39 00 00 20 c1", "{\"action\":\"rotateLeft\"}");
    PROP_EQ(d, "lumiDimmerAction", 0xFCC0, "1c 5f 11 01 0a 3a 02 20 03", "{\"action\":\"stop\"}");
    PROP_EQ(d, "lumiCubeRotation", 0x0C, "18 01 0a 55 00 39 00 00 b4 42", "{\"action\":\"rotateRight\"}");
    PROP_EQ(d, "lumiCubeMovement", 0x12, "18 01 0a 55 00 21 00 00", "{\"action\":\"shake\"}");
    PROP_EQ(d, "lumiCubeMovement", 0x12, "18 01 0a 55 00 21 03 01", "{\"action\":\"slide\"}");
    PROP_EQ(d, "lumiCubeMovement", 0x12, "18 01 0a 55 00 21 41 00", "{\"action\":\"drop\"}");
    // vibration: event + accelerometer (x=0, y=0, z=1000 -> 0/0/90)
    PROP_EQ(d, "lumiVibration", 0x101, "18 01 0a 55 00 21 01 00", "{\"event\":\"vibration\",\"vibration\":true}");
    PROP_EQ(d, "lumiVibration", 0x101, "18 01 0a 08 05 25 00 00 00 00 e8 03", "{\"xAngle\":0,\"yAngle\":0,\"zAngle\":90}");
    ACT_EQ(d, "lumiVibrationSensitivity", "sensitivityMode", "\"medium\"", "045f11XX020dff200b@0000/1");
    // basic status memory: two octet strings to 0xFFF0
    ACT_EQ(d, "lumiBasicStatusMemory", "statusMemory", "true", "045f11XX02f0ff4109aa8005d14707011001@0000/1");
    CHECK(tx_n == 2 && tx_len[1] == 5 + 3 + 8 && tx_buf[1][14] == 0x08);
    strcpy(d->model, "lumi.switch.n1aeu1");
    PROP_EQ(d, "lumiData", 0, "18 01 0a f0 ff 41 07 aa 80 03 d3 07 0a 01", "{\"statusMemory\":false}");

    // presence sensor FP1 (lumi.motion.ac01)
    strcpy(d->model, "lumi.motion.ac01");
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 42 01 20 01 43 01 20 01 0c 01 20 02", "{\"occupancy\":false,\"event\":\"leave\",\"sensitivityMode\":\"high\"}");
    ACT_EQ(d, "lumiPresenceSensor", "sensitivityMode", "\"medium\"", "045f11XX020c012001@fcc0/1");
    // basic 0xFF02 struct (old LUMI sensors): voltage = 3rd item (2 + type/bool + type -> offset 5), 2925 mV = 50 %
    PROP_EQ(d, "lumiData", 0x0000, "18 01 0a 02 ff 4c 06 00 10 01 21 6d 0b 21 a8 01 24 00 00 00 00 00 21 3c 00 20 50",
            "{\"battery\":50}");
    // 0x0066: event below application version 50, sensitivity from 50 (homed version())
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 66 00 20 01", "{\"event\":\"leave\",\"occupancy\":false}");
    d->version = 54;
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 66 00 20 01", "{\"sensitivityMode\":\"medium\"}");
    d->version = 0;
    ACT_EQ(d, "lumiPresenceSensor", "resetPresence", "true", "045f11XX0257012001@fcc0/1");
    ACT_EQ(d, "lumiPresenceSensor", "resetPresence", "false", "ERR0");

    // electric thermostat S2 (lumi.airrtc.pcacn2): 0x024F = target 22.00, temp 21.50, fan low, heat
    strcpy(d->model, "lumi.airrtc.pcacn2");
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 4f 02 27 ff ff 0f 10 66 08 98 08", "{\"targetTemperature\":22,\"temperature\":21.5,\"fanMode\":\"low\",\"operationMode\":\"heat\",\"systemMode\":\"heat\"}");
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a 4f 02 27 ff ff ff 00 ff ff ff ff", "{\"systemMode\":\"off\"}");
    ACT_EQ(d, "lumiElectricThermostat", "targetTemperature", "22", "045f11XX024f0227ffffffffffff9808@fcc0/1");
    ACT_EQ(d, "lumiElectricThermostat", "systemMode", "\"cool\"", "045f11XX024f0227fffffff1ffffffff@fcc0/1");
    ACT_EQ(d, "lumiElectricThermostat", "fanMode", "\"high\"", "045f11XX024f0227ffff2fffffffffff@fcc0/1");
    cJSON_AddBoolToObject(d->state = d->state ? d->state : cJSON_CreateObject(), "floor", true);
    ACT_EQ(d, "lumiElectricThermostat", "systemMode", "\"off\"", "045f11XX024f0227ffffff08ffffffff@fcc0/1");

    // thermostat program 0x0276: Monday+Sunday, P1 06:30 21.5, others 0
    uint8_t pr[26] = { 0x04, 0x82, 0x01, 0x86, 0, 0, 0x08, 0x66 };
    char h[200] = "1c 5f 11 01 0a 76 02 41 1a";
    for (int i = 0; i < 26; i++) snprintf(h + strlen(h), sizeof(h) - strlen(h), " %02x", pr[i]);
    const char *r = prop(d, "lumiData", 0xFCC0, h);
    CHECK(strstr(r, "\"scheduleMonday\":true,\"scheduleTuesday\":false") && strstr(r, "\"scheduleSunday\":true") &&
          strstr(r, "\"scheduleP1Hour\":6,\"scheduleP1Minute\":30,\"scheduleP1Temperature\":21.5"));
    cJSON_Delete(d->state);
    d->state = cJSON_Parse(r);
    ACT_EQ(d, "lumiThermostatProgram", "scheduleP1Temperature", "22", "045f11XX0276024" "11a0482018600000898000000000000000000000000000000000000@fcc0/1");
    ACT_EQ(d, "lumiThermostatProgram", "scheduleTuesday", "true", "045f11XX0276024" "11a0486018600000898000000000000000000000000000000000000@fcc0/1");

    // pet feeder
    strcpy(d->model, "aqara.feeder.acn001");
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a f1 ff 41 0a 00 02 05 0d 68 00 55 02 00 03", "{\"portionsPerDay\":3}");
    PROP_EQ(d, "lumiData", 0xFCC0, "1c 5f 11 01 0a f1 ff 41 09 00 02 05 04 16 00 55 01 01", "{\"childLock\":true}");
    // (the third byte of the payload counts the requests)
    ACT_EQ(d, "lumiPetFeeder", "feed", "true", s_opts_desc ? "045f11XX02f1ff4109000202041500550101@fcc0/1" : "045f11XX02f1ff4109000200041500550101@fcc0/1");
    ACT_EQ(d, "lumiPetFeeder", "servingSize", "2", s_opts_desc ? "045f11XX02f1ff410c0002030e5c00550400000002@fcc0/1" : "045f11XX02f1ff410c0002010e5c00550400000002@fcc0/1");

    // radiator E1: external temperature 21.5 -> float 2150 BE after the sensor id, header checksum 512 - sum
    strcpy(d->model, "lumi.airrtc.agl001");
    r = act(d, "lumiRadiatorThermostat", "externalTemperature", "21.5");
    CHECK(strstr(r, "045f11XX02f2ff4119aa711344127c0541" "10" "00158d000ab7156d" "00010055" "45066000@fcc0/1") != NULL);
    CHECK(cJSON_GetObjectItem(d->state, "externalTemperature") && cJSON_GetObjectItem(d->state, "externalTemperature")->valuedouble == 21.5);
    r = act(d, "lumiRadiatorThermostat", "sensorType", "\"internal\"");
    CHECK(tx_n == 2 && strstr(r, "aa711d44127204411a") && strstr(r, "3d050012" "4b0012345678" "000000000000000000000000@fcc0/1"));
    freedev(d);
}

static void test_ptvo(void)
{
    static const uint16_t cl[] = { 0, 6, 0x0C, 0x12, 0x14 };
    zb_device_t *d = mkdev(1, cl, 5);
    set_opts(d, "{\"action\":{\"enum\":[\"release\",\"single\",\"double\"]},\"countDivider\":10}");
    PROP_EQ(d, "ptvoChangePattern", 6, "18 01 0a 00 00 10 01", "{\"changePattern\":true}");
    PROP_EQ(d, "ptvoWaterLeak", 6, "18 01 0a 00 00 10 00", "{\"waterLeak\":false}");
    PROP_EQ(d, "ptvoSwitchAction", 0x12, "18 01 0a 55 00 21 01 00", "{\"action\":\"on\"}");
    PROP_EQ(d, "ptvoButtonAction", 0x12, "18 01 0a 55 00 21 02 00", "{\"action\":\"double\"}");
    PROP_EQ(d, "ptvoCount", 0x0C, "18 01 0a 55 00 39 00 00 c8 42", "{\"count\":10}"); // 100.0 / countDivider
    PROP_EQ(d, "ptvoTemperature", 0x0C, "18 01 0a 55 00 39 00 00 c8 41", "{\"temperature\":25}"); // alone: no id check
    PROP_EQ(d, "ptvoSerialData", 0x14, "18 01 0a 0e 00 42 03 01 ab ff", "{\"data\":\"01:ab:ff\"}");
    // two analog inputs on one endpoint: value buffered until description "C,..." / "ppm,..."
    const char *props[] = { "ptvoTemperature", "ptvoCO2", NULL };
    cJSON_Delete(d->state); d->state = NULL;
    zb_handlers_rx(d, 1, 0x0C, (const uint8_t *)"\x18\x01\x0a\x55\x00\x39\x00\x00\xc8\x41", 10, props);
    CHECK(!cJSON_GetObjectItem(d->state, "temperature") && !cJSON_GetObjectItem(d->state, "co2"));
    zb_handlers_rx(d, 1, 0x0C, (const uint8_t *)"\x18\x02\x0a\x1c\x00\x42\x04\x43\x2c\x31\x30", 11, props);
    CHECK(cJSON_GetObjectItem(d->state, "temperature") && cJSON_GetObjectItem(d->state, "temperature")->valuedouble == 25);
    CHECK(!cJSON_GetObjectItem(d->state, "co2"));
    // actions
    ACT_EQ(d, "ptvoChangePattern", "changePattern", "true", "01XX01@0006/1");
    ACT_EQ(d, "ptvoCount", "count", "5", "00XX0255003900004842@000c/1"); // 5 * 10 = 50.0f
    ACT_EQ(d, "ptvoSerialData", "data", "\"01:ab\"", "00XX020e0042030201ab@0014/1");
    ACT_EQ(d, "ptvoSerialData", "data", "\"\"", "ERR0");
    freedev(d);
}

static void test_other_vendors(void)
{
    static const uint16_t cl[] = { 0, 5, 6, 0x0409, 0x040A, 0x0500, 0xFC03, 0xFC11 };
    zb_device_t *d = mkdev(1, cl, 8);
    set_opts(d, "{\"sensorType\":{\"enum\":[\"internal\",\"external\",\"floor\"]},\"switchMode\":{\"enum\":[\"single\",\"double\"]},"
                             "\"switchType\":{\"enum\":[\"rocker\",\"button\"]},\"powerMode\":{\"enum\":[\"low\",\"medium\"]}}");
    // Byun: IAS zone status 0x0021 -> alarm, vendor cluster attribute 0 == 0 -> clear
    PROP_EQ(d, "byunGasSensor", 0x0500, "19 01 00 21 00 00 00 00", "{\"gas\":true}");
    PROP_EQ(d, "byunGasSensor", 0x0500, "19 01 00 01 00 00 00 00", "{}");
    PROP_EQ(d, "byunGasSensor", 0x040A, "18 01 0a 00 00 29 00 00", "{\"gas\":false}");
    PROP_EQ(d, "byunSmokeSensor", 0x0409, "18 01 0a 00 00 21 05 00", "{}");
    PROP_EQ(d, "byunSmokeSensor", 0x0409, "18 01 0a 00 00 21 00 00", "{\"smoke\":false}");
    // IKEA arrows / on-off / motion
    PROP_EQ(d, "ikeaArrowAction", 5, "05 7c 11 01 07 01 0d 00", "{\"action\":\"leftClick\"}");
    PROP_EQ(d, "ikeaArrowAction", 5, "05 7c 11 01 07 02 0d 00", "{}");
    PROP_EQ(d, "ikeaArrowAction", 5, "05 7c 11 01 08 00 0d 00", "{\"action\":\"rightHold\"}");
    PROP_EQ(d, "ikeaArrowAction", 5, "05 7c 11 01 09 00 00", "{\"action\":\"rightRelease\"}");
    PROP_EQ(d, "ikeaArrowAction", 5, "05 7c 11 01 09 00 00", "{}");
    PROP_EQ(d, "ikeaStatusAction", 6, "01 01 01", "{}"); // within 1 s after the arrow release
    uint64_t ie; char k[40];
    zb_handlers_reset_due(5000, &ie, k, sizeof(k));
    PROP_EQ(d, "ikeaStatusAction", 6, "01 01 01", "{\"action\":\"on\"}");
    const char *occ[] = { "ikeaOccupancy", NULL };
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x01\x01\x42\x00\x32\x00\x00\x00", 8, occ); // on time 5.0 s
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(d->state, "occupancy")));
    CHECK(zb_handlers_reset_due(9999, &ie, k, sizeof(k)) == 0);
    CHECK(zb_handlers_reset_due(10001, &ie, k, sizeof(k)) == 1 && !strcmp(k, "occupancy"));
    CHECK(zb_handlers_reset_apply(d, k) && cJSON_IsFalse(cJSON_GetObjectItem(d->state, "occupancy")));
    // Sonoff
    PROP_EQ(d, "sonoffAlarm", 0xFC11, "09 01 0f 04 01", "{\"alarm\":true}");
    ACT_EQ(d, "sonoffAlarm", "alarm", "false", "01XX0f01@fc11/1");
    PROP_EQ(d, "sonoffThermostat", 0xFC11, "18 01 0a 1e 60 48 20 08 00 01 01 00 01 03 02 d2 04", "{\"sensorType\":\"floor\",\"externalTemperature\":12.34}");
    PROP_EQ(d, "sonoffThermostat", 0xFC11, "18 01 0a 1f 60 4c 02 00 29 ec ff 29 32 00 31 60 29 c4 09",
            "{\"hysteresisLow\":-0.2,\"hysteresisHigh\":0.5,\"floorTemperature\":25}");
    PROP_EQ(d, "sonoffThermostat", 0xFC11, "09 01 13 01 00 00 02 02 01 68 01 d0 07 b0 04 34 08",
            "{\"mondayP1Hour\":6,\"mondayP1Minute\":0,\"mondayP1Temperature\":20,\"mondayP2Hour\":20,\"mondayP2Minute\":0,\"mondayP2Temperature\":21}");
    ACT_EQ(d, "sonoffThermostat", "externalTemperature", "21.5", "00XX021e60482008000101000103006608@fc11/1");
    ACT_EQ(d, "sonoffThermostat", "hysteresisHigh", "1", "00XX021f604c020029ecff296400@fc11/1");
    ACT_EQ(d, "sonoffThermostatProgram", "sundayP1Temperature", "22", "01XX13010100060101" "00009808" "f0003408e0013408d0023408c0033408b0043408@fc11/1");
    CHECK(tx_n == 2 && tx_len[1] == 6 && tx_buf[1][2] == 0x13);
    PROP_EQ(d, "sonoffThreshold", 0xFC11, "18 01 0a 03 70 42 09 04 07 01 00 00 10 27 00 00",
            "{\"currentHigh\":10,\"currentProtectionLow\":false,\"voltageProtectionHigh\":false,\"voltageProtectionLow\":false,\"powerProtectionLow\":false}");
    cJSON_Delete(d->state); d->state = cJSON_Parse("{\"voltageHigh\":250,\"voltageProtectionHigh\":true,\"powerHigh\":3500}");
    ACT_EQ(d, "sonoffThreshold", "currentHigh", "16", "00XX0203704211040f010101803e000090d00300e0673500@fc11/1");
    // Yandex
    PROP_EQ(d, "yandexSettings", 0xFC03, "1c 0a 14 01 0a 01 00 30 01 03 00 30 05 05 00 10 00 07 00 10 01",
            "{\"switchMode\":\"double\",\"powerMode\":\"full\",\"indicator\":true,\"interlock\":true}");
    ACT_EQ(d, "yandexSwitchSettings", "switchType", "\"button\"", "050a14XX0201@fc03/1");
    ACT_EQ(d, "yandexCommonSettings", "interlock", "true", "050a14XX0701@fc03/1");
    ACT_EQ(d, "yandexCommonSettings", "powerMode", "\"medium\"", "050a14XX0301@fc03/1");
    ACT_EQ(d, "yandexCommonSettings", "indicator", "true", "040a14XX0205001000@fc03/1");
    freedev(d);
}

static void test_common_ext(void)
{
    static const uint16_t cl[] = { 0, 0x0201, 0x0202, 0x0204, 0x0500, 0x0501, 0x0502 };
    zb_device_t *d = mkdev(1, cl, 7);
    set_opts(d, "{\"fanMode\":{\"enum\":[\"off\",\"low\",\"medium\"]},\"displayMode\":{\"enum\":[\"celsius\",\"fahrenheit\"]},"
                             "\"sirenMode\":{\"enum\":[\"stop\",\"burglar\",\"fire\"]},\"sirenLevel\":{\"enum\":[\"low\",\"medium\",\"high\"]},"
                             "\"strobeLevel\":{\"enum\":[\"low\",\"medium\"]},\"programTransitions\":2}");
    PROP_EQ(d, "fanMode", 0x0202, "18 01 0a 00 00 30 02", "{\"fanMode\":\"medium\"}");
    ACT_EQ(d, "fanMode", "fanMode", "\"low\"", "00XX0200003001@0202/1");
    PROP_EQ(d, "displayMode", 0x0204, "18 01 0a 00 00 30 01", "{\"displayMode\":\"fahrenheit\"}");
    ACT_EQ(d, "displayMode", "displayMode", "\"celsius\"", "00XX0200003000@0204/1");
    // IAS ACE
    PROP_EQ(d, "iasContolAction", 0x0501, "01 01 00 03 00 00", "{\"action\":\"armAllZones\"}");
    PROP_EQ(d, "iasContolAction", 0x0501, "01 01 04", "{\"action\":\"panic\"}");
    // IAS zone alarm bit: alarm 1, option iasAlarm2 -> alarm 2
    PROP_EQ(d, "iasContact", 0x0500, "19 01 00 02 00 00 00 00", "{\"contact\":false,\"tamper\":false,\"batteryLow\":false}");
    if (!d->options) d->options = cJSON_CreateObject();
    cJSON_AddBoolToObject(d->options, "iasAlarm2", true);
    PROP_EQ(d, "iasContact", 0x0500, "19 01 00 02 00 00 00 00", "{\"contact\":true,\"tamper\":false,\"batteryLow\":false}");
    // IAS WD warning: fire + strobe, defaults for the rest; sirenMode/strobe reset after duration
    uint64_t ie; char k[40];
    while (zb_handlers_reset_due(1000, &ie, k, sizeof(k))) {}
    ACT_EQ(d, "iasWarning", "sirenMode", "\"fire\"", "01XX0020050032" "00@0502/1");
    ACT_EQ(d, "iasWarning", "strobe", "true", "01XX0024050032" "00@0502/1");
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "sirenMode")->valuestring, "fire") && cJSON_GetObjectItem(d->state, "duration")->valuedouble == 5);
    int n = 0;
    while (zb_handlers_reset_due(1000 + 6000, &ie, k, sizeof(k))) n += zb_handlers_reset_apply(d, k);
    CHECK(n == 2 && !strcmp(cJSON_GetObjectItem(d->state, "sirenMode")->valuestring, "stop") && cJSON_IsFalse(cJSON_GetObjectItem(d->state, "strobe")));
    // thermostat weekly schedule
    PROP_EQ(d, "thermostat", 0x0201, "09 01 00 02 02 01 68 01 d0 07 b0 04 34 08",
            "{\"mondayP1Hour\":6,\"mondayP1Minute\":0,\"mondayP1Temperature\":20,\"mondayP2Hour\":20,\"mondayP2Minute\":0,\"mondayP2Temperature\":21}");
    ACT_EQ(d, "thermostatProgram", "mondayP2Temperature", "18.5", "01XX0102020100003408f0003a07@0201/1");
    freedev(d);
}

static void test_lumi_hold(void)
{
    static const uint16_t cl[] = { 0, 6 };
    zb_device_t *d = mkdev(1, cl, 2);
    const char *props[] = { "lumiButtonAction", NULL };
    uint64_t ie; char k[40];
    while (zb_handlers_reset_due(20000, &ie, k, sizeof(k))) {}
    // without actionResetTimeout: press does nothing, release (1) = singleClick
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x01\x0a\x00\x00\x10\x00", 7, props);
    CHECK(!zb_handlers_reset_due(99999, &ie, k, sizeof(k)));
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x02\x0a\x00\x00\x10\x01", 7, props);
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "action")->valuestring, "singleClick"));
    set_opts(d, "{\"actionResetTimeout\":1}");
    while (zb_handlers_reset_due(20000, &ie, k, sizeof(k))) {}
    // press, then click within the timeout: no hold
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x03\x0a\x00\x00\x10\x00", 7, props);
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x04\x0a\x00\x80\x20\x02", 7, props);
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "action")->valuestring, "doubleClick"));
    CHECK(!zb_handlers_reset_due(22000, &ie, k, sizeof(k)));
    // press and keep: hold after 1 s, then release
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x05\x0a\x00\x00\x10\x00", 7, props);
    CHECK(!zb_handlers_reset_due(22500, &ie, k, sizeof(k)));
    CHECK(zb_handlers_reset_due(23100, &ie, k, sizeof(k)) == 1 && !strcmp(k, "action") && zb_handlers_reset_apply(d, k));
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "action")->valuestring, "hold"));
    zb_handlers_rx(d, 1, 6, (const uint8_t *)"\x18\x06\x0a\x00\x00\x10\x01", 7, props);
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "action")->valuestring, "release"));
    freedev(d);
}

// homed PropertiesCustom / ActionsCustom from options customAttributes / customCommands
static void test_custom(void)
{
    static const uint16_t cl[] = { 0x0000, 0xFC00, 0x0201 };
    zb_device_t *d = mkdev(2, cl, 3);
    set_opts(d, "{\"customAttributes\":{"
        "\"temp\":{\"clusterId\":64512,\"attributeId\":1,\"dataType\":41,\"type\":\"value\",\"divider\":10,\"offset\":1,\"action\":true},"
        "\"mode\":{\"clusterId\":64512,\"attributeId\":2,\"dataType\":48,\"type\":\"enum\",\"offset\":1,\"action\":true,\"manufacturerCode\":4447},"
        "\"lock\":{\"clusterId\":64512,\"attributeId\":3,\"dataType\":16,\"type\":\"bool\",\"action\":true},"
        "\"start\":{\"clusterId\":64512,\"attributeId\":4,\"dataType\":35,\"type\":\"time\",\"action\":true},"
        "\"power\":{\"clusterId\":64512,\"attributeId\":5,\"dataType\":57,\"type\":\"value\"},"
        "\"label\":{\"clusterId\":64512,\"attributeId\":6,\"dataType\":66,\"type\":\"string\"}},"
        "\"customAttributes_2\":{\"temp\":{\"clusterId\":64512,\"attributeId\":7,\"dataType\":32,\"type\":\"value\"}},"
        "\"customCommands\":{\"scene\":{\"clusterId\":64512,\"action\":true}},"
        "\"mode\":{\"enum\":[\"off\",\"auto\",\"heat\"]},\"scene\":{\"enum\":[\"a\",\"b\",\"c\"]},\"multiEp\":false}");
    uint8_t b[96];
    // report: temp int16 -25 -> -2.5 + 1, mode 1 + offset 1 -> "heat", lock true, start 3660 s, power 1.5f
    int n = hex("18 01 0a 0100 29 e7ff 0200 30 01 0300 10 01 0400 23 4c0e0000 0500 39 0000c03f 0600 42 03 6b6974", b);
    CHECK(zb_handlers_rx(d, 1, 0xFC00, b, (uint16_t)n, NULL) > 0);
    char *s = cJSON_PrintUnformatted(d->state);
    CHECK(!strcmp(s, "{\"temp\":-1.5,\"mode\":\"heat\",\"lock\":true,\"start\":\"01:01\",\"power\":1.5,\"label\":\"kit\"}"));
    if (strcmp(s, "{\"temp\":-1.5,\"mode\":\"heat\",\"lock\":true,\"start\":\"01:01\",\"power\":1.5,\"label\":\"kit\"}")) printf("custom: %s\n", s);
    free(s);
    // endpoint 2 has its own definition (customAttributes_2 wins)
    n = hex("18 02 0a 0700 20 2a", b);
    cJSON_Delete(d->state);
    d->state = NULL;
    CHECK(zb_handlers_rx(d, 2, 0xFC00, b, (uint16_t)n, NULL) == 1 && cJSON_GetObjectItem(d->state, "temp")->valuedouble == 42);
    // cluster specific command -> enum label of the command id
    n = hex("11 03 01", b);
    CHECK(zb_handlers_rx(d, 1, 0xFC00, b, (uint16_t)n, NULL) == 1 && !strcmp(cJSON_GetObjectItem(d->state, "scene")->valuestring, "b"));
    // actions
    ACT_EQ(d, "none", "temp", "-1.5", "00XX02010029e7ff@fc00/1");
    ACT_EQ(d, "none", "mode", "\"heat\"", "045f11XX0202003001@fc00/1");
    ACT_EQ(d, "none", "lock", "true", "00XX0203001001@fc00/1");
    ACT_EQ(d, "none", "start", "\"01:01\"", "00XX020400234c0e0000@fc00/1");
    ACT_EQ(d, "none", "scene", "\"c\"", "01XX02@fc00/1");
    ACT_EQ(d, "none", "power", "1", "ERR-1"); // no action flag
    freedev(d);
}

// homed "multiple" lumiData (endpointId array): per-endpoint instance parses switchMode only, as "switchMode_<ep>"
static void test_lumi_multiple(void)
{
    static const uint16_t cl[] = { 0x0000, 0x0006, 0xFCC0 };
    zb_device_t *d = mkdev(2, cl, 3);
    d->ep[1].n_in = 2; // FCC0 on endpoint 1 only
    snprintf(d->model, sizeof(d->model), "lumi.switch.b2nc01");
    static const char OPTS[] = "{\"switchMode\":{\"enum\":[\"decoupled\",\"relay\"]},\"indicatorMode\":{\"enum\":[\"default\",\"inverted\"]}}";
    set_opts(d, OPTS);
    static const char ds[] = "{\"multi\":1,\"p\":[{\"ep\":1,\"n\":[\"lumiData\",\"status\",\"lumiData\"]},{\"ep\":2,\"n\":[\"status\",\"lumiData\"]}]}";
    zb_fmt_desc_free(d->desc); // this one needs its options in the device
    if (!d->options) d->options = cJSON_Parse(OPTS);
    d->desc = zb_fmt_desc_parse(ds, strlen(ds), "LUMI", "lumi.switch.b2nc01", NULL);
    const char *e1[] = { "lumiData", "status", "lumiData", NULL }, *e2[] = { "status", "lumiData", NULL };
    uint8_t b[64];
    int n = hex("1c 5f 11 01 0a 00 02 20 01 f0 00 20 01", b);
    zb_handlers_rx(d, 1, 0xFCC0, b, (uint16_t)n, e1);
    char *s = cJSON_PrintUnformatted(d->state);
    CHECK(!strcmp(s, "{\"switchMode_1\":\"relay\",\"indicatorMode\":\"inverted\"}"));
    if (strcmp(s, "{\"switchMode_1\":\"relay\",\"indicatorMode\":\"inverted\"}")) printf("multiple: %s\n", s);
    free(s);
    // endpoint 2: the multiple instance only (indicatorMode ignored)
    n = hex("1c 5f 11 02 0a 00 02 20 00 f0 00 20 00", b);
    zb_handlers_rx(d, 2, 0xFCC0, b, (uint16_t)n, e2);
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "switchMode_2")->valuestring, "decoupled"));
    CHECK(!strcmp(cJSON_GetObjectItem(d->state, "indicatorMode")->valuestring, "inverted"));
    freedev(d);
}


// issue #44, EFEKTA Egony_Flower: scalar endpoint record, exposes on ep 1, properties on eps 1 (0x0402), 2 (0x0001,
// 0x0408) and 3 (0x0400). The state keys must equal the expose keys (one rule, zb_fmt_multi_ep), and illuminance
// is the lx of the ZCL log value (26892 -> 489 lx, as zigbee2mqtt) with illuminance_raw next to it (this synthetic
// record has no homed "raw" option; the upstream Egony record has one, see PR).
static void test_issue44_egony(void)
{
    const char *js = "{\"e\":[{\"ep\":1,\"x\":[\"battery\",\"illuminance\",\"temperature\",\"moisture\"]}],"
                     "\"p\":[{\"ep\":1,\"n\":[\"temperature\"]},{\"ep\":2,\"n\":[\"batteryPercentage\",\"moisture\"]},{\"ep\":3,\"n\":[\"illuminance\"]}]}";
    static const uint16_t c1[] = { 0x0000, 0x0003, 0x000A, 0x0402 }, c2[] = { 0x0001, 0x0408 }, c3[] = { 0x0400 };
    zb_device_t *d = mkdev(3, c1, 4);
    d->ep[0].ep = 3; d->ep[0].in = (uint16_t *)c3; d->ep[0].n_in = 1;
    d->ep[1].ep = 2; d->ep[1].in = (uint16_t *)c2; d->ep[1].n_in = 2;
    d->ep[2].ep = 1;
    d->desc = zb_fmt_desc_parse(js, strlen(js), "EfektaLab_for_you", "Egony_Flower", NULL);
    CHECK(d->desc && !zb_fmt_multi_ep(d->desc));
    uint8_t b[32];
    const char *pt[] = { "temperature", NULL }, *pm[] = { "batteryPercentage", "moisture", NULL }, *pi[] = { "illuminance", NULL };
    zb_handlers_rx(d, 1, 0x0402, b, (uint16_t)hex("18 01 0a 0000 29 5309", b), pt);  // 2387 -> 23.87
    zb_handlers_rx(d, 2, 0x0408, b, (uint16_t)hex("18 01 0a 0000 21 8813", b), pm);  // 5000 -> 50 %
    zb_handlers_rx(d, 2, 0x0001, b, (uint16_t)hex("18 01 0a 2100 20 c8", b), pm);    // 200 -> 100 %
    zb_handlers_rx(d, 3, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 0c69", b), pi);  // 26892
    char k[48];
    for (uint16_t i = 0; i < zb_desc_n(d->desc, ZB_EXP); i++)
    {
        zb_lib_ref_t r = zb_desc_ref(d->desc, ZB_EXP, i);
        zb_fmt_key(k, sizeof(k), r.name, r.ep, zb_fmt_multi_ep(d->desc));
        if (!cJSON_GetObjectItem(d->state, k)) { printf("FAIL #44 expose key %s not in the state\n", k); g_fail++; }
    }
    CHECK(cJSON_GetObjectItem(d->state, "illuminance") && cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 489);
    CHECK(cJSON_GetObjectItem(d->state, "illuminance_raw") && cJSON_GetObjectItem(d->state, "illuminance_raw")->valuedouble == 26892);
    CHECK(!cJSON_GetObjectItem(d->state, "temperature_1") && !cJSON_GetObjectItem(d->state, "illuminance_3"));
    // the same cluster on two endpoints of a scalar-endpoint description: still the description's rule (no suffix)
    d->ep[1].in = (uint16_t *)c3; d->ep[1].n_in = 1;
    zb_handlers_rx(d, 2, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 1127", b), pi);
    CHECK(cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 10 && !cJSON_GetObjectItem(d->state, "illuminance_2"));
    // homed option raw (lumi): the device sends lx
    cJSON_Delete(d->options);
    d->options = cJSON_Parse("{\"illuminance\":{\"raw\":true}}");
    zb_handlers_rx(d, 3, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 0c69", b), pi);
    cJSON_DeleteItemFromObject(d->state, "illuminance_raw");
    CHECK(cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 26892 && !cJSON_GetObjectItem(d->state, "illuminance_raw"));
    cJSON_Delete(d->options);
    d->options = NULL;
    zb_handlers_rx(d, 3, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 ffff", b), pi);    // 0xFFFF = invalid: ignored
    CHECK(cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 26892 && !cJSON_GetObjectItem(d->state, "illuminance_raw"));
    zb_handlers_rx(d, 3, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 0000", b), pi);    // 0 = too low: 0 lx
    CHECK(cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 0 && cJSON_GetObjectItem(d->state, "illuminance_raw")->valuedouble == 0);
    freedev(d);
}

// issue #44 end to end: the repository override custom/efekta_egony_flower.json (HOMEd format, upstream record
// without its wrong illuminance "raw") through the HOMEd converter; frames of the user report (fw 2.1.3).
static void test_issue44_egony_custom(void)
{
    char path[512];
    snprintf(path, sizeof(path), "%s", __FILE__);
    char *sl = strrchr(path, '/');
    snprintf(sl ? sl + 1 : path, sizeof(path) - (size_t)(sl ? sl + 1 - path : 0), "../custom/efekta_egony_flower.json");
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    int err = -1;
    static const uint16_t c1[] = { 0x0000, 0x0003, 0x000A, 0x0402 }, c2[] = { 0x0001, 0x0408 }, c3[] = { 0x0400 };
    zb_device_t *d = mkdev(3, c1, 4);
    d->ep[0].ep = 3; d->ep[0].in = (uint16_t *)c3; d->ep[0].n_in = 1;
    d->ep[1].ep = 2; d->ep[1].in = (uint16_t *)c2; d->ep[1].n_in = 2;
    d->ep[2].ep = 1;
    d->desc = zb_homed_parse(buf, n, "EfektaLab_for_you", "Egony_Flower", "efekta", &err);
    CHECK(d->desc != NULL);
    if (!d->desc) { freedev(d); return; }
    CHECK(!zb_fmt_multi_ep(d->desc));
    uint8_t b[32];
    const char *pt[] = { "temperature", NULL }, *pm[] = { "batteryPercentage", "moisture", NULL }, *pi[] = { "illuminance", NULL };
    zb_handlers_rx(d, 1, 0x0402, b, (uint16_t)hex("18 01 0a 0000 29 5309", b), pt);
    zb_handlers_rx(d, 2, 0x0408, b, (uint16_t)hex("18 01 0a 0000 21 8813", b), pm);
    zb_handlers_rx(d, 2, 0x0001, b, (uint16_t)hex("18 01 0a 2100 20 c8", b), pm);
    zb_handlers_rx(d, 3, 0x0400, b, (uint16_t)hex("18 01 0a 0000 21 0c69", b), pi);
    const char *want[] = { "battery", "illuminance", "temperature", "moisture" };
    for (size_t i = 0; i < 4; i++) CHECK(cJSON_GetObjectItem(d->state, want[i]) != NULL);
    CHECK(cJSON_GetObjectItem(d->state, "illuminance")->valuedouble == 489);
    CHECK(cJSON_GetObjectItem(d->state, "illuminance_raw") && cJSON_GetObjectItem(d->state, "illuminance_raw")->valuedouble == 26892);
    freedev(d);
}

int main(void)
{
    zb_handlers_set_tx(mock_tx);
    for (int i = 0; i < 2; i++) // device options, then the same options in the binary description
    {
        s_opts_desc = i == 1;
        test_lumi_motion_golden();
        if (!i) test_issue44_egony();
        if (!i) test_issue44_egony_custom();
        test_generic_options();
        test_zcl();
        test_zcl_readrsp();
        test_props_common();
        test_props_tuya_lumi();
        test_tuya_ext();
        test_lumi_ext();
        test_ptvo();
        test_other_vendors();
        test_common_ext();
        test_lumi_hold();
        test_custom();
        test_lumi_multiple();
        test_actions();
        test_dispatch();
        test_generic_table();
    }
    s_opts_desc = false;
    test_mqtt();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

// Host tests of the HA discovery (mqtt/disc_ha.c), no IDF needed.
//   test_disc_ha [dir]         golden configs of real devices must match <dir>/<name>.ha.json
//   test_disc_ha --regen [dir] write the golden files (review the diff before committing)
// <dir> defaults to host_test/golden (relative to the repo root: host_test/run_disc.sh).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "zb_disc.h"
#include "zb_lib.h"
#include "zb_mqtt.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

typedef struct { char *topic, *data; int retain; } msg_t;
static msg_t s_msgs[256];
static int s_nmsg;
static bool s_on = true;
static int s_resends;
static const char *s_prefix = "homeassistant";
static const uint16_t s_in1[] = {0x0006};

static int fake_pub(const char *topic, const char *data, int len, int qos, int retain)
{
    (void)len;
    (void)qos;
    if (s_nmsg >= (int)(sizeof(s_msgs) / sizeof(s_msgs[0])))
        return -1;
    s_msgs[s_nmsg].topic = strdup(topic);
    s_msgs[s_nmsg].data = strdup(data);
    s_msgs[s_nmsg].retain = retain;
    s_nmsg++;
    return s_nmsg;
}
static const char *base(void) { return "XZG-80"; }
static const char *prefix(void) { return s_prefix; }
static const char *dev_id(void) { return "XZG-89F7"; }
static bool on(void) { return s_on; }
static const zb_device_t *s_cur; // what the glue does after (re)connect: zb_disc_publish() for every device
void zb_disc_resend_hook(void) { s_resends++; if (s_cur) zb_disc_publish(s_cur); }

static void msgs_clear(void)
{
    for (int i = 0; i < s_nmsg; i++) { free(s_msgs[i].topic); free(s_msgs[i].data); }
    s_nmsg = 0;
}
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) { free(s); s = NULL; }
    if (s)
        s[n] = 0;
    fclose(f);
    return s;
}

static void mkdev(zb_device_t *d, const char *ieee_s, const char *name, const char *manuf, const char *model)
{
    memset(d, 0, sizeof(*d));
    sscanf(ieee_s, "%llx", (unsigned long long *)&d->ieee);
    snprintf(d->name, sizeof(d->name), "%s", name);
    snprintf(d->manuf, sizeof(d->manuf), "%s", manuf);
    snprintf(d->model, sizeof(d->model), "%s", model);
    snprintf(d->fw, sizeof(d->fw), "%s", "1.0.2");
    d->interview = ZB_IV_DONE;
    d->lib_state = ZB_LIB_OK;
    d->logical_type = 2; // end device (0 = coordinator: not announced)
}

static void ep_add(zb_endpoint_t *e, uint8_t id, const uint16_t *in, int n)
{
    memset(e, 0, sizeof(*e));
    e->ep = id;
    e->profile = 0x0104;
    e->n_in = (uint8_t)n;
    e->in = malloc((size_t)n * sizeof(uint16_t));
    memcpy(e->in, in, (size_t)n * sizeof(uint16_t));
}

typedef struct { cJSON *o; char id[17]; } configs_t;
static void configs_cb(const zb_device_t *d, const zb_expose_t *x, void *arg) // x->opt is valid only in here
{
    configs_t *c = arg;
    for (int k = 0; ; k++)
    {
        char comp[16], obj[48], topic[160];
        char *j = zb_ha_build(&(zb_ha_ctx_t){"XZG-80", s_prefix, "XZG-89F7"}, d, x, k, comp, obj);
        if (!j)
            break;
        snprintf(topic, sizeof(topic), "%s/%s/%s/%s/config", s_prefix, comp, c->id, obj);
        cJSON *p = cJSON_Parse(j);
        free(j);
        CHECK(p != NULL);
        cJSON_AddItemToObject(c->o, topic, p);
    }
}
// every config of a device, as {topic: payload}
static cJSON *configs(const zb_device_t *d)
{
    configs_t c = {cJSON_CreateObject(), ""};
    zb_mqtt_ieee_str(d->ieee, c.id);
    zb_expose_list(d, configs_cb, &c);
    return c.o;
}

typedef struct { const char *file, *ieee, *name, *manuf, *model; } golden_t;
static const golden_t s_golden[] = {
    { "sonoff_s60zbtpf", "00124b0012a0b1c2", "Plug", "SONOFF", "S60ZBTPF" },
    { "aqara_rtcgq11lm", "00158d000a1b2c3d", "Motion sensor", "LUMI", "lumi.sensor_motion.aq2" },
    { "moes_trv_ts0601", "a4c1380123456789", "TRV", "_TZE200_moestrv", "TS0601" }, // xyzroe/XZG#273
};
#define N_GOLDEN ((int)(sizeof(s_golden) / sizeof(s_golden[0])))

static char s_dir[512];

static void load_desc(zb_device_t *d, const golden_t *g)
{
    char path[640];
    snprintf(path, sizeof(path), "%s/%s.desc.json", s_dir, g->file);
    char *js = slurp(path);
    mkdev(d, g->ieee, g->name, g->manuf, g->model);
    static const uint16_t in[] = {0x0006, 0x0702};
    d->n_ep = 1;
    d->ep = calloc(1, sizeof(zb_endpoint_t));
    ep_add(&d->ep[0], 1, in, 2);
    CHECK(js != NULL);
    if (!js)
        return;
    int err = 0;
    d->desc = zb_fmt_desc_parse(js, strlen(js), g->manuf, g->model, &err);
    free(js);
    CHECK(d->desc != NULL && err == ZB_FMT_OK);
}

static void test_golden(int regen)
{
    for (int i = 0; i < N_GOLDEN; i++)
    {
        zb_device_t d;
        load_desc(&d, &s_golden[i]);
        cJSON *got = configs(&d);
        char path[640];
        snprintf(path, sizeof(path), "%s/%s.ha.json", s_dir, s_golden[i].file);
        int n = cJSON_GetArraySize(got);
        printf("  %s: %d configs\n", s_golden[i].file, n);
        CHECK(n >= 3);
        if (regen)
        {
            char *s = cJSON_Print(got);
            FILE *f = fopen(path, "w");
            CHECK(f && s);
            if (f && s) { fputs(s, f); fputc('\n', f); }
            if (f) fclose(f);
            free(s);
        }
        else
        {
            char *js = slurp(path);
            cJSON *want = js ? cJSON_Parse(js) : NULL;
            CHECK(want != NULL);
            if (want)
            {
                char *a = cJSON_PrintUnformatted(want), *b = cJSON_PrintUnformatted(got);
                if (strcmp(a, b))
                    printf("  --- golden\n%s\n  --- got\n%s\n", a, b);
                CHECK(!strcmp(a, b));
                free(a);
                free(b);
            }
            cJSON_Delete(want);
            free(js);
        }
        cJSON_Delete(got);
    }
}

static void test_content(void)
{
    char t[160];
    for (int i = 0; i < N_GOLDEN; i++) // every config: both availability topics, gateway as via_device
    {
        zb_device_t d;
        load_desc(&d, &s_golden[i]);
        cJSON *o = configs(&d);
        for (const cJSON *cfg = o->child; cfg; cfg = cfg->next)
        {
            const cJSON *dev = cJSON_GetObjectItem(cfg, "dev"), *av = cJSON_GetObjectItem(cfg, "avty");
            CHECK(cJSON_GetArraySize(av) == 2);
            CHECK(!strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(av, 0), "t")->valuestring, "XZG-80/status"));
            snprintf(t, sizeof(t), "XZG-80/zigbee/%s/avail", s_golden[i].ieee);
            CHECK(!strcmp(cJSON_GetObjectItem(cJSON_GetArrayItem(av, 1), "t")->valuestring, t));
            CHECK(!strcmp(cJSON_GetObjectItem(dev, "via_device")->valuestring, "XZG-89F7"));
            snprintf(t, sizeof(t), "zb_%s", s_golden[i].ieee);
            CHECK(!strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(dev, "ids"), 0)->valuestring, t));
            CHECK(cJSON_GetObjectItem(cfg, "uniq_id") != NULL && cJSON_GetObjectItem(cfg, "name") != NULL);
            CHECK(strstr(cfg->string, "/XZG-80") == NULL); // node id = IEEE
        }
        cJSON_Delete(o);
    }
    // SONOFF plug: on/off switch, power in W, select with the 4 labels
    snprintf(t, sizeof(t), "%s/switch/%s/status/config", s_prefix, s_golden[0].ieee);
    cJSON *o = NULL, *c;
    zb_device_t d;
    load_desc(&d, &s_golden[0]);
    o = configs(&d);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && cJSON_GetObjectItem(c, "dev_cla") == NULL && !strcmp(cJSON_GetObjectItem(c, "name")->valuestring, "switch"));
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "val_tpl")->valuestring, "{{ 'on' if value_json.status in [true, 'on', 1] else 'off' }}"));
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "cmd_t")->valuestring, "XZG-80/zigbee/00124b0012a0b1c2/set/status"));
    snprintf(t, sizeof(t), "%s/sensor/%s/power/config", s_prefix, s_golden[0].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "power") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "W"));
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "stat_cla")->valuestring, "measurement"));
    snprintf(t, sizeof(t), "%s/sensor/%s/energy/config", s_prefix, s_golden[0].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "stat_cla")->valuestring, "total_increasing"));
    snprintf(t, sizeof(t), "%s/select/%s/powerOnStatus/config", s_prefix, s_golden[0].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && cJSON_GetArraySize(cJSON_GetObjectItem(c, "ops")) == 4 && !strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(c, "ops"), 3)->valuestring, "previous"));
    snprintf(t, sizeof(t), "%s/number/%s/currentLow/config", s_prefix, s_golden[0].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && cJSON_GetObjectItem(c, "min")->valuedouble == 0.1 && cJSON_GetObjectItem(c, "max")->valuedouble == 17 && cJSON_GetObjectItem(c, "step")->valuedouble == 0.1);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "mode")->valuestring, "box") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "A"));
    snprintf(t, sizeof(t), "%s/switch/%s/voltageProtectionLow/config", s_prefix, s_golden[0].ieee);
    CHECK(cJSON_GetObjectItem(o, t) != NULL); // toggle = switch
    CHECK(cJSON_GetArraySize(o) == 16);
    cJSON_Delete(o);
    // device option "switch": "outlet" (homed) -> HA outlet
    d.options = cJSON_Parse("{\"switch\":\"outlet\"}");
    o = configs(&d);
    snprintf(t, sizeof(t), "%s/switch/%s/status/config", s_prefix, s_golden[0].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && cJSON_GetObjectItem(c, "dev_cla") && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "outlet") && cJSON_GetArraySize(o) == 16);
    cJSON_Delete(o);
    cJSON_Delete(d.options);
    d.options = NULL;
    // Aqara motion: occupancy binary sensor with a device class, temperature diagnostic, battery in %
    load_desc(&d, &s_golden[1]);
    o = configs(&d);
    snprintf(t, sizeof(t), "%s/binary_sensor/%s/occupancy/config", s_prefix, s_golden[1].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "occupancy"));
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "val_tpl")->valuestring, "{{ 'ON' if value_json.occupancy in [true, 'on', 1] else 'OFF' }}"));
    snprintf(t, sizeof(t), "%s/sensor/%s/temperature/config", s_prefix, s_golden[1].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "ent_cat")->valuestring, "diagnostic") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "\xc2\xb0" "C"));
    snprintf(t, sizeof(t), "%s/sensor/%s/battery/config", s_prefix, s_golden[1].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "battery") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "%"));
    snprintf(t, sizeof(t), "%s/sensor/%s/illuminance/config", s_prefix, s_golden[1].ieee);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "illuminance") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "lx"));
    CHECK(cJSON_GetArraySize(o) == 4);
    cJSON_Delete(o);

    // Xiaomi RTCGQ01LM (S3 .80): the description gives no type/class/unit for battery and occupancy ->
    // homed expose.json defaults (g_meta) as in generic mode, not zero configs
    static const char rtcgq01[] = "{\"d\":\"Xiaomi Motion Sensor RTCGQ01LM\",\"v\":\"lumi\","
        "\"e\":[{\"ep\":1,\"x\":[\"battery\",\"occupancy\"]}],\"p\":[{\"ep\":1,\"n\":[\"occupancy\"]}],\"a\":[],"
        "\"o\":{\"occupancy\":{\"access\":\"r\"},\"occupancyResetTimeout\":60}}";
    zb_device_t m;
    mkdev(&m, "00158d000122a8e8", "lumi.sensor_motion", "LUMI", "lumi.sensor_motion");
    int err = 0;
    m.desc = zb_fmt_desc_parse(rtcgq01, strlen(rtcgq01), "LUMI", "lumi.sensor_motion", &err);
    CHECK(m.desc != NULL && err == ZB_FMT_OK);
    o = configs(&m);
    snprintf(t, sizeof(t), "%s/binary_sensor/00158d000122a8e8/occupancy/config", s_prefix);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "occupancy"));
    snprintf(t, sizeof(t), "%s/sensor/00158d000122a8e8/battery/config", s_prefix);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "battery") && !strcmp(cJSON_GetObjectItem(c, "unit_of_meas")->valuestring, "%"));
    CHECK(cJSON_GetArraySize(o) == 2);
    cJSON_Delete(o);
}

// Leleka AQ1 (7c2c67fffe5890b4, MindY, no description): endpoints as interviewed on S3 .80, DC powered.
// Each measurement on its own endpoint -> no suffix; units/classes as homed-common expose.json.
static void test_generic_leleka(void)
{
    static const uint16_t i1[] = {0x0000, 0x0003, 0x000A, 0x0006, 0x0008}, i2[] = {0x040D}, i3[] = {0x000C}, i4[] = {0x0400},
                          i5[] = {0x0402}, i6[] = {0x0405}, i7[] = {0x0403};
    zb_device_t d;
    mkdev(&d, "7c2c67fffe5890b4", "Leleka AQ1", "MindY", "Leleka AQ1");
    d.power_source = 4;
    d.lib_state = ZB_LIB_MISSING;
    d.n_ep = 7;
    d.ep = calloc(7, sizeof(zb_endpoint_t));
    ep_add(&d.ep[0], 1, i1, 5); ep_add(&d.ep[1], 2, i2, 1); ep_add(&d.ep[2], 3, i3, 1); ep_add(&d.ep[3], 4, i4, 1);
    ep_add(&d.ep[4], 5, i5, 1); ep_add(&d.ep[5], 6, i6, 1); ep_add(&d.ep[6], 7, i7, 1);
    static const struct { const char *key, *cls, *unit; } want[] = {
        { "temperature", "temperature", "°C" }, { "humidity", "humidity", "%" }, { "pressure", "pressure", "kPa" },
        { "illuminance", "illuminance", "lx" }, { "co2", "carbon_dioxide", "ppm" }, { "analogInput", NULL, NULL },
    };
    cJSON *o = configs(&d);
    char t[160];
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++)
    {
        snprintf(t, sizeof(t), "%s/sensor/7c2c67fffe5890b4/%s/config", s_prefix, want[i].key);
        cJSON *c = cJSON_GetObjectItem(o, t);
        const cJSON *dc = c ? cJSON_GetObjectItem(c, "dev_cla") : NULL, *u = c ? cJSON_GetObjectItem(c, "unit_of_meas") : NULL;
        bool ok = c && (want[i].cls ? dc && !strcmp(dc->valuestring, want[i].cls) && u && !strcmp(u->valuestring, want[i].unit) : !dc && !u);
        if (!ok) printf("  leleka %s: %s\n", want[i].key, c ? cJSON_PrintUnformatted(c) : "missing");
        CHECK(ok);
    }
    snprintf(t, sizeof(t), "%s/light/7c2c67fffe5890b4/light/config", s_prefix);
    CHECK(cJSON_GetObjectItem(o, t) != NULL); // on/off + level on ep 1 = light (on/off is out-cluster elsewhere: suffix by state)
    CHECK(cJSON_GetArraySize(o) == 7);
    cJSON_Delete(o);
    cJSON *ex = zb_expose_json(&d); // web/REST exposes = the same generic table
    CHECK(cJSON_GetArraySize(ex) == 7);
    bool co2 = false;
    cJSON *it;
    cJSON_ArrayForEach(it, ex)
        if (!strcmp(cJSON_GetObjectItem(it, "key")->valuestring, "co2"))
            co2 = cJSON_GetObjectItem(it, "ep")->valueint == 2 && !strcmp(cJSON_GetObjectItem(it, "unit")->valuestring, "ppm") &&
                  !strcmp(cJSON_GetObjectItem(it, "access")->valuestring, "r");
    CHECK(co2);
    cJSON_Delete(ex);
    for (int i = 0; i < 7; i++) free(d.ep[i].in);
    free(d.ep);
}

static void test_generic(void)
{
    // no description: on/off + level + metering on one endpoint = light (brightness) + energy sensor
    static const uint16_t in1[] = {0x0006, 0x0008, 0x0702}, in2[] = {0x0402, 0x0006};
    zb_device_t d;
    mkdev(&d, "a4c138abcdef0001", "Generic", "unknown", "unknown");
    d.power_source = 1; // mains (homed: on/off and level only for mains devices)
    d.n_ep = 2;
    d.ep = calloc(2, sizeof(zb_endpoint_t));
    ep_add(&d.ep[0], 1, in1, 3);
    ep_add(&d.ep[1], 2, in2, 2);
    d.lib_state = ZB_LIB_GENERIC;
    cJSON *o = configs(&d);
    char t[160];
    snprintf(t, sizeof(t), "%s/light/a4c138abcdef0001/light_1/config", s_prefix);
    cJSON *c = cJSON_GetObjectItem(o, t);
    CHECK(c && cJSON_GetArraySize(cJSON_GetObjectItem(c, "sup_clrm")) == 2);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "bri_cmd_t")->valuestring, "XZG-80/zigbee/a4c138abcdef0001/set/level_1"));
    // on/off is on two endpoints: keys carry the endpoint; homed recognizeLight is device-wide -> light_2 too
    snprintf(t, sizeof(t), "%s/light/a4c138abcdef0001/light_2/config", s_prefix);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "cmd_t")->valuestring, "XZG-80/zigbee/a4c138abcdef0001/set/status_2"));
    snprintf(t, sizeof(t), "%s/sensor/a4c138abcdef0001/energy/config", s_prefix);
    CHECK(cJSON_GetObjectItem(o, t) != NULL); // metering is on one endpoint only: no suffix
    snprintf(t, sizeof(t), "%s/sensor/a4c138abcdef0001/temperature/config", s_prefix);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "dev_cla")->valuestring, "temperature"));
    CHECK(cJSON_GetArraySize(o) == 4);
    cJSON_Delete(o);
    // the state has the last word about the key: the handler wrote "status" although the expose says status_2
    d.state = cJSON_Parse("{\"status\":\"off\"}");
    o = configs(&d);
    snprintf(t, sizeof(t), "%s/light/a4c138abcdef0001/light_1/config", s_prefix);
    c = cJSON_GetObjectItem(o, t);
    CHECK(c && !strcmp(cJSON_GetObjectItem(c, "cmd_t")->valuestring, "XZG-80/zigbee/a4c138abcdef0001/set/status"));
    cJSON_Delete(o);
    cJSON_Delete(d.state);
    free(d.ep[0].in);
    free(d.ep[1].in);
    free(d.ep);
}

// xyzroe/XZG#273: Tuya TS0601 TRV (MOES): the thermostat is decoded by tuyaDataPoints, no "thermostat" handler
static void test_climate_trv(void)
{
    zb_device_t d;
    load_desc(&d, &s_golden[2]);
    cJSON *o = configs(&d);
    char t[160];
    snprintf(t, sizeof(t), "%s/climate/a4c1380123456789/thermostat/config", s_prefix);
    const cJSON *c = cJSON_GetObjectItem(o, t);
    CHECK(c != NULL);
    if (c)
    {
        const char *st = "XZG-80/zigbee/a4c1380123456789/state";
#define STR(k) (cJSON_GetObjectItem(c, k) && cJSON_GetObjectItem(c, k)->valuestring ? cJSON_GetObjectItem(c, k)->valuestring : "")
#define NUM(k) (cJSON_GetObjectItem(c, k) ? cJSON_GetObjectItem(c, k)->valuedouble : -999)
        CHECK(!strcmp(STR("curr_temp_t"), st) && !strcmp(STR("curr_temp_tpl"), "{{ value_json.temperature | default('') }}"));
        CHECK(!strcmp(STR("temp_stat_t"), st) && !strcmp(STR("temp_stat_tpl"), "{{ value_json.targetTemperature | default('') }}"));
        CHECK(!strcmp(STR("temp_cmd_t"), "XZG-80/zigbee/a4c1380123456789/set/targetTemperature"));
        CHECK(cJSON_GetObjectItem(c, "temp_tpl") == NULL); // not an HA climate key
        const cJSON *m = cJSON_GetObjectItem(c, "modes");
        CHECK(cJSON_GetArraySize(m) == 1 && !strcmp(cJSON_GetArrayItem(m, 0)->valuestring, "heat"));
        CHECK(!strcmp(STR("mode_stat_tpl"), "{{ 'heat' }}"));
        CHECK(cJSON_GetObjectItem(c, "mode_cmd_t") == NULL); // no systemMode data point
        CHECK(NUM("min_temp") == 10 && NUM("max_temp") == 35 && NUM("temp_step") == 1); // dp 2 has no divider: whole degrees
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "pr_mode_ops")) == 4);
        CHECK(!strcmp(STR("pr_mode_cmd_t"), "XZG-80/zigbee/a4c1380123456789/set/operationMode"));
        CHECK(!strcmp(STR("act_tpl"), "{{ 'idle' if value_json.running in [false, 0, 'off'] else 'heating' }}"));
#undef STR
#undef NUM
    }
    cJSON_Delete(o);
}

// generic 0x0201 thermostat: ZCL modes, current vs target temperature on the right HA keys
static void test_climate_generic(void)
{
    static const uint16_t in[] = {0x0201};
    zb_device_t d;
    mkdev(&d, "a4c13800000000aa", "Thermostat", "unknown", "unknown");
    d.n_ep = 1;
    d.ep = calloc(1, sizeof(zb_endpoint_t));
    ep_add(&d.ep[0], 1, in, 1);
    d.lib_state = ZB_LIB_GENERIC;
    cJSON *o = configs(&d);
    char t[160];
    snprintf(t, sizeof(t), "%s/climate/a4c13800000000aa/thermostat/config", s_prefix);
    const cJSON *c = cJSON_GetObjectItem(o, t);
    CHECK(c != NULL);
    if (c)
    {
        const cJSON *cu = cJSON_GetObjectItem(c, "curr_temp_tpl"), *ta = cJSON_GetObjectItem(c, "temp_stat_tpl");
        CHECK(cJSON_IsString(cu) && !strcmp(cu->valuestring, "{{ value_json.temperature | default('') }}"));
        CHECK(cJSON_IsString(ta) && !strcmp(ta->valuestring, "{{ value_json.targetTemperature | default('') }}"));
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(c, "modes")) == 6);
        CHECK(cJSON_GetObjectItem(c, "mode_cmd_t") != NULL);
    }
    cJSON_Delete(o);
    free(d.ep[0].in);
    free(d.ep);
}

// every thermostat description of a device DB directory (ZB_DB_DIR, e.g. zigbee-db-local/v2/d): valid HA climate
static void test_climate_db(void)
{
    const char *dir = getenv("ZB_DB_DIR");
    if (!dir)
        return;
    static const char *const ha_modes[] = {"off", "heat", "cool", "auto", "dry", "fan_only", "heat_cool"};
    char cmd[700], path[600];
    snprintf(cmd, sizeof(cmd), "grep -l '\"thermostat\"' '%s'/*.json", dir);
    FILE *ls = popen(cmd, "r");
    int n = 0, bad0 = s_fail;
    while (ls && fgets(path, sizeof(path), ls))
    {
        path[strcspn(path, "\n")] = 0;
        char *js = slurp(path);
        if (!js) continue;
        zb_device_t d;
        mkdev(&d, "a4c13800000000bb", "T", "m", "x");
        static const uint16_t in[] = {0x0201, 0xef00};
        d.n_ep = 1;
        d.ep = calloc(1, sizeof(zb_endpoint_t));
        ep_add(&d.ep[0], 1, in, 2);
        int err = 0;
        d.desc = zb_fmt_desc_parse(js, strlen(js), "m", "x", &err);
        free(js);
        if (!d.desc) { printf("  skip %s (err %d)\n", path, err); free(d.ep[0].in); free(d.ep); continue; }
        cJSON *o = configs(&d);
        int found = 0, f0 = s_fail;
        for (const cJSON *c = o->child; c; c = c->next)
        {
            if (!strstr(c->string, "/climate/"))
                continue;
            found++;
            const cJSON *m = cJSON_GetObjectItem(c, "modes"), *it;
            CHECK(cJSON_GetArraySize(m) > 0);
            cJSON_ArrayForEach(it, m)
            {
                bool ok = false;
                for (size_t i = 0; i < sizeof(ha_modes) / sizeof(ha_modes[0]); i++) ok |= cJSON_IsString(it) && !strcmp(it->valuestring, ha_modes[i]);
                if (!ok) printf("  %s: mode %s\n", path, cJSON_IsString(it) ? it->valuestring : "?");
                CHECK(ok);
            }
            const cJSON *pm = cJSON_GetObjectItem(c, "pr_mode_ops");
            cJSON_ArrayForEach(it, pm)
                CHECK(cJSON_IsString(it) && strcmp(it->valuestring, "none")); // HA rejects the preset "none"
            const char *need[] = {"curr_temp_t", "curr_temp_tpl", "temp_stat_t", "temp_stat_tpl", "temp_cmd_t", "mode_stat_t", "mode_stat_tpl"};
            for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); i++) CHECK(cJSON_IsString(cJSON_GetObjectItem(c, need[i])));
            CHECK(!!cJSON_GetObjectItem(c, "mode_cmd_t") == !!cJSON_GetObjectItem(c, "mode_cmd_tpl"));
            if (pm) CHECK(cJSON_IsString(cJSON_GetObjectItem(c, "pr_mode_cmd_t")) && cJSON_IsString(cJSON_GetObjectItem(c, "pr_mode_val_tpl")));
            double mn = cJSON_GetObjectItem(c, "min_temp")->valuedouble, mx = cJSON_GetObjectItem(c, "max_temp")->valuedouble,
                   st = cJSON_GetObjectItem(c, "temp_step")->valuedouble;
            CHECK(mn < mx && st > 0 && st <= mx - mn);
            if (getenv("ZB_DB_VERBOSE"))
                printf("  %s: modes %d presets %d %.1f..%.1f/%.1f act %d\n", strrchr(path, '/') + 1, cJSON_GetArraySize(m),
                       cJSON_GetArraySize(pm), mn, mx, st, cJSON_GetObjectItem(c, "act_tpl") != NULL);
        }
        if (!found) printf("  %s: no climate\n", path);
        CHECK(found > 0);
        if (s_fail != f0) printf("  ^ %s\n", path);
        n++;
        cJSON_Delete(o);
        zb_fmt_desc_free((zb_desc_t *)d.desc);
        free(d.ep[0].in);
        free(d.ep);
    }
    if (ls) pclose(ls);
    printf("  climate db: %d thermostat descriptions, %d failures\n", n, s_fail - bad0);
}

static void ticks(int n)
{
    for (int i = 0; i < n; i++)
        zb_disc_tick();
}

static void test_queue(void)
{
    const zb_disc_io_t io = {.pub = fake_pub, .base = base, .ha_prefix = prefix, .device_id = dev_id, .enabled = on};
    zb_disc_set_io(&io);
    zb_disc_stats_t st;
    zb_device_t d;
    load_desc(&d, &s_golden[0]);
    char topic[160];
    s_resends = 0;
    s_cur = &d;
    zb_disc_publish(&d);
    CHECK(s_nmsg == 0);
    ticks(1);
    CHECK(s_nmsg == 0); // one item per 200 ms
    ticks(1);
    CHECK(s_nmsg == 1);
    CHECK(s_msgs[0].retain == 1 && strlen(s_msgs[0].data) > 100);
    CHECK(!strncmp(s_msgs[0].topic, "homeassistant/", 14) && !strcmp(strrchr(s_msgs[0].topic, '/'), "/config"));
    ticks(200);
    zb_disc_stats(&st);
    CHECK(st.published == 16 && s_nmsg == 16); // every config once
    // unchanged: nothing is sent again
    zb_disc_publish(&d);
    ticks(40);
    zb_disc_stats(&st);
    CHECK(st.published == 16 && s_nmsg == 16);
    // reconnect, and events of the device while its configs are being sent: each config once, no topic cleared
    msgs_clear();
    zb_disc_on_connect();
    ticks(12);
    CHECK(s_nmsg > 0 && s_nmsg < 16);
    zb_disc_publish(&d);
    ticks(60);
    CHECK(s_nmsg == 16);
    for (int i = 0; i < s_nmsg; i++)
        CHECK(s_msgs[i].data[0]);
    // no exposes any more: 16 topics cleared; back again before they are all sent: the rest is cleared, then 16 configs
    int n_ep = d.n_ep;
    struct zb_desc *desc = d.desc;
    msgs_clear();
    d.desc = NULL;
    d.n_ep = 0;
    zb_disc_publish(&d);
    ticks(8);
    CHECK(s_nmsg > 0 && s_nmsg < 16);
    d.desc = desc;
    d.n_ep = n_ep;
    zb_disc_publish(&d);
    ticks(80);
    CHECK(s_nmsg == 32 && !s_msgs[15].data[0] && s_msgs[16].data[0]);
    // the library changes (description gone -> generic): 16 old topics cleared (empty retained), then the generic one
    free(d.ep[0].in); // the device now has on/off only
    free(d.ep);
    d.desc = NULL;
    d.lib_state = ZB_LIB_GENERIC;
    d.power_source = 1; // a mains plug: homed gives on/off to mains devices only
    d.n_ep = 1;
    d.ep = calloc(1, sizeof(zb_endpoint_t));
    ep_add(&d.ep[0], 1, s_in1, 1);
    snprintf(topic, sizeof(topic), "%s/switch/%s/status/config", s_prefix, s_golden[0].ieee);
    char power[160];
    snprintf(power, sizeof(power), "%s/sensor/%s/power/config", s_prefix, s_golden[0].ieee);
    msgs_clear();
    zb_disc_publish(&d);
    ticks(100);
    int cleared = 0, pubs = 0, first_pub = -1;
    for (int i = 0; i < s_nmsg; i++)
    {
        CHECK(s_msgs[i].retain == 1);
        if (!s_msgs[i].data[0]) cleared++;
        else { if (first_pub < 0) first_pub = i; pubs++; }
    }
    // "switch"/"status" stays (the new config overwrites the retained one), the other 15 go first
    CHECK(cleared == 15 && pubs == 1 && first_pub == 15);
    int power_cleared = 0;
    for (int i = 0; i < s_nmsg; i++)
        if (!strcmp(s_msgs[i].topic, power))
            power_cleared += !s_msgs[i].data[0];
    CHECK(power_cleared == 1);
    CHECK(s_nmsg == 16 && !strcmp(s_msgs[15].topic, topic) && s_msgs[15].data[0]);
    // removal clears what is left
    msgs_clear();
    zb_disc_remove(d.ieee);
    ticks(20);
    CHECK(s_nmsg == 1 && !s_msgs[0].data[0] && !strcmp(s_msgs[0].topic, topic));
    // disabled: nothing is announced; enabled again: everything
    d.desc = NULL;
    msgs_clear();
    s_on = false;
    zb_disc_publish(&d);
    ticks(20);
    CHECK(s_nmsg == 0);
    s_on = true;
    ticks(30);
    CHECK(s_nmsg == 1 && s_resends == 2 && s_msgs[0].data[0] && !strcmp(s_msgs[0].topic, topic));
    // (re)connect: the broker may be new -> every config again
    msgs_clear();
    zb_disc_on_connect();
    ticks(10);
    CHECK(s_nmsg == 1 && s_msgs[0].data[0] && s_resends == 3 && !strcmp(s_msgs[0].topic, topic));
    // another prefix: the old topic is cleared, the config moves under the new prefix
    msgs_clear();
    s_prefix = "ha2";
    ticks(30);
    char topic2[160];
    snprintf(topic2, sizeof(topic2), "ha2/switch/%s/status/config", s_golden[0].ieee);
    CHECK(s_nmsg == 2);
    if (s_nmsg == 2)
    {
        CHECK(!strcmp(s_msgs[0].topic, topic) && !s_msgs[0].data[0]);
        CHECK(!strcmp(s_msgs[1].topic, topic2) && s_msgs[1].data[0]);
    }
    s_prefix = "homeassistant";
    zb_disc_remove(d.ieee); // clears the ha2 topic
    ticks(20);
    CHECK(s_nmsg == 3);
    if (s_nmsg == 3)
        CHECK(!strcmp(s_msgs[2].topic, topic2) && !s_msgs[2].data[0]);
    zb_disc_stats(&st);
    CHECK(st.published == 3 * 16 + 1 + 1 + 1 + 1);
    free(d.ep[0].in);
    free(d.ep);
    s_cur = NULL;
    msgs_clear();
}

int main(int argc, char **argv)
{
    int regen = argc > 1 && !strcmp(argv[1], "--regen");
    const char *dir = argc > 2 ? argv[2] : argc > 1 && !regen ? argv[1] : "host_test/golden";
    snprintf(s_dir, sizeof(s_dir), "%s", dir);
    test_golden(regen);
    if (!regen)
    {
        test_content();
        test_generic();
        test_climate_trv();
        test_climate_generic();
        test_climate_db();
        test_generic_leleka();
        test_queue();
    }
    if (s_fail)
        printf("disc_ha: %d FAILED\n", s_fail);
    else
        printf("disc_ha: OK (%s)\n", regen ? "golden written" : "golden match");
    return s_fail ? 1 : 0;
}

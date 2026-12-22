// Host test: HOMEd Custom device definitions (mqtt/disc_homed.c). Run with host_test/run_homed.sh
// Golden files in homed/: real library descriptions of the two test devices and the definitions we publish.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "disc_homed.h"
#include "zb_lib.h"
#include "zb_handlers.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

extern size_t zb_host_heap; // port_posix.c
// ---- device DB stand-in (zb core API) and MQTT transport log ---------------------------------------------
#define MAX_DEV 8
static zb_device_t *g_dev[MAX_DEV];
static int g_ndev;
static uint16_t g_in[MAX_DEV][6];
int zb_dev_count(void) { return g_ndev; }
zb_device_t *zb_dev_at(int i) { return i >= 0 && i < g_ndev ? g_dev[i] : NULL; }

#define MAX_PUB 64
static struct { char topic[96], data[32]; uint32_t t; int retain; } g_pub[MAX_PUB];
static int g_npub;
static uint32_t g_ms;
static const char *b_base(void) { return "XZG-80"; }
static uint32_t b_ms(void) { return g_ms; }
static int b_pub(const char *topic, const char *data, int len, int qos, int retain)
{
    (void)len; (void)qos;
    if (g_npub < MAX_PUB) { snprintf(g_pub[g_npub].topic, sizeof(g_pub[0].topic), "%s", topic); snprintf(g_pub[g_npub].data, sizeof(g_pub[0].data), "%s", data); g_pub[g_npub].t = g_ms; g_pub[g_npub].retain = retain; }
    return g_npub++ < MAX_PUB ? 1 : -1;
}
// streamed publish: the pieces must give the same text as zb_homed_definition()
static struct { char *p; size_t n; int pieces, fail_at; } g_st;
static int g_ngen;
static bool st_write(void *arg, const void *data, size_t len)
{
    (void)arg;
    if (++g_st.pieces == g_st.fail_at) return false;
    g_st.p = realloc(g_st.p, g_st.n + len + 1);
    memcpy(g_st.p + g_st.n, data, len);
    g_st.p[g_st.n += len] = 0;
    return true;
}
static int b_pub_gen(const char *topic, size_t len, int retain, zb_mqtt_gen_fn gen, void *ctx)
{
    free(g_st.p);
    g_st.p = NULL; g_st.n = 0; g_st.pieces = 0;
    g_ngen++;
    bool ok = gen(ctx, st_write, NULL);
    CHECK(ok == (g_st.fail_at == 0) && (!ok || g_st.n == len));
    return ok ? b_pub(topic, g_st.p, (int)len, 0, retain) : -1;
}
static bool g_cfg_en;
static const char *g_cfg_prefix = "homed";
static bool c_en(void) { return g_cfg_en; }
static const char *c_prefix(void) { return g_cfg_prefix; }
static const zb_mqtt_io_t IO = {.pub = b_pub, .sub = NULL, .base = b_base, .now_ms = b_ms};

static const char *sv(const cJSON *o, const char *k);
static const char *sv(const cJSON *o, const char *k)
{
    return cJSON_GetStringValue(cJSON_GetObjectItem(o, k));
}

static const char *sv2(const cJSON *o, const char *child, const char *k)
{
    return sv(cJSON_GetObjectItem(o, child), k);
}
static const char *sv3(const cJSON *o, const char *c1, const char *k1, const char *k2)
{
    return sv(cJSON_GetObjectItem(cJSON_GetObjectItem(o, c1), k1), k2);
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    s[fread(s, 1, (size_t)n, f)] = 0;
    fclose(f);
    return s;
}

static zb_device_t *mk(const char *ieee_s, const char *name, const char *manuf, const char *model, const char *desc_file, int n_in, const uint16_t *in)
{
    static const uint16_t one[] = {6, 0x402};
    if (!in) in = one;
    zb_device_t *d = calloc(1, sizeof(*d));
    zb_mqtt_parse_ieee(ieee_s, 16, &d->ieee);
    snprintf(d->name, sizeof(d->name), "%s", name);
    snprintf(d->manuf, sizeof(d->manuf), "%s", manuf);
    snprintf(d->model, sizeof(d->model), "%s", model);
    d->logical_type = 2; d->power_source = 1; d->active = true; d->interview = ZB_IV_DONE; d->lib_state = desc_file ? ZB_LIB_OK : ZB_LIB_GENERIC;
    d->n_ep = 1; d->ep = calloc(1, sizeof(*d->ep));
    d->ep[0].ep = 1; d->ep[0].n_in = (uint8_t)n_in; d->ep[0].in = g_in[g_ndev];
    for (int i = 0; i < n_in; i++) d->ep[0].in[i] = in[i];
    if (desc_file)
    {
        char path[256];
        snprintf(path, sizeof(path), "host_test/homed/%s", desc_file);
        char *js = slurp(path);
        d->desc = zb_fmt_desc_parse(js, strlen(js), manuf, model, &(int){0});
        free(js);
        d->lib_hash = ((zb_desc_t *)d->desc)->hash;
    }
    g_dev[g_ndev++] = d;
    return d;
}
static void reset(void)
{
    zb_disc_homed_configure(false, "homed");
    for (int i = 0; i < g_ndev; i++) { cJSON_Delete(g_dev[i]->options); free(g_dev[i]->ep); free(g_dev[i]); }
    g_ndev = 0; g_npub = 0; g_ms = 100000;
    zb_disc_homed_set_io(&IO);
}

static int pubs_to(const char *topic)
{
    int n = 0;
    for (int i = 0; i < g_npub; i++) if (!strcmp(g_pub[i].topic, topic)) n++;
    return n;
}

static char *def_str(const zb_device_t *d)
{
    char *raw = zb_homed_definition(d, "XZG-80");
    cJSON *o = cJSON_Parse(raw);
    char *s = cJSON_PrintUnformatted(o);
    CHECK(s && !strcmp(raw, s)); // valid JSON, written as cJSON does
    cJSON_Delete(o);
    free(raw);
    return s;
}
static cJSON *def_json(const zb_device_t *d)
{
    char *s = def_str(d);
    cJSON *o = cJSON_Parse(s);
    free(s);
    return o;
}

static void golden(const char *name, const zb_device_t *d)
{
    char path[256];
    snprintf(path, sizeof(path), "host_test/homed/golden_%s.json", name);
    char *want = slurp(path), *got = def_str(d);
    CHECK(got && want && !strcmp(got, want));
    free(want); free(got);
}

static void dump(const char *name, const zb_device_t *d)
{
    char path[256];
    snprintf(path, sizeof(path), "host_test/homed/golden_%s.json", name);
    char *got = def_str(d);
    FILE *f = fopen(path, "w");
    fputs(got, f); fclose(f);
    printf("wrote %s (%zu bytes)\n", path, strlen(got));
    free(got);
}

int main(int argc, char **argv)
{
    int dump_mode = argc > 1 && !strcmp(argv[1], "--dump");

    // ---- 1. golden definitions of the real test devices (library .91, SONOFF S60ZBTPF + Aqara RTCGQ01LM)
    reset();
    zb_device_t *plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 4, (uint16_t[]){6, 0x702, 0xB04, 0x2820});
    zb_device_t *motion = mk("00158d000122a8e8", "lumi.sensor_motion", "", "lumi.sensor_motion", "lumi_sensor_motion.json", 0, NULL);
    if (dump_mode) { dump("s60zgbtpf", plug); dump("lumi_sensor_motion", motion); return 0; }
    golden("s60zgbtpf", plug);
    golden("lumi_sensor_motion", motion);

    cJSON *o = def_json(plug);
    const cJSON *b = cJSON_GetObjectItem(o, "bindings");
    CHECK(!strcmp(sv2(b, "status", "outTopic"), "XZG-80/zigbee/a4c1382e4e29ffff/set/status"));
    CHECK(!strcmp(sv2(b, "power", "inTopic"), "XZG-80/zigbee/a4c1382e4e29ffff/state"));
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "power"), "outTopic") == NULL); // sensor: read-only
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "energy"), "outTopic") == NULL);
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "voltageLow"), "outTopic") != NULL); // number
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "energy"), "inPattern")), "{{ json.energy }}"));
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(o, "availabilityTopic")), "XZG-80/zigbee/a4c1382e4e29ffff/avail"));
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(o, "name")), "Plug S60"));
    const cJSON *ex = cJSON_GetObjectItem(o, "exposes");
    int n_link = 0, has_switch = 0;
    for (const cJSON *it = ex->child; it; it = it->next) { n_link += !strcmp(it->valuestring, "linkQuality"); has_switch += !strcmp(it->valuestring, "switch"); }
    CHECK(n_link == 1 && has_switch);
    char *js = cJSON_PrintUnformatted(o);
    CHECK(!strstr(js, "/fd/") && !strstr(js, "/td/") && !strstr(js, "/expose/")); // only OUR topics are described
    free(js); cJSON_Delete(o);
    o = def_json(motion);
    b = cJSON_GetObjectItem(o, "bindings");
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "occupancy"), "outTopic") == NULL); // access "r"
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(o, "name")), "lumi.sensor_motion"));
    cJSON_Delete(o);

    // ---- 2. topic / identifier
    char topic[ZB_HOMED_TOPIC_MAX], id[24];
    zb_homed_id(0x00158d000122a8e8ull, id);
    CHECK(!strcmp(id, "zb_00158d000122a8e8"));
    zb_homed_topic(0x00158d000122a8e8ull, topic, sizeof(topic));
    CHECK(!strcmp(topic, "homed/custom/zb_00158d000122a8e8"));

    // ---- 3. tick: scan, at most 5 definitions per second, unchanged devices are not re-sent
    static const char TP[] = "homed/custom/zb_a4c1382e4e29ffff", TM[] = "homed/custom/zb_00158d000122a8e8", TG[] = "homed/custom/zb_00124b0001020304";
    reset();
    plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    motion = mk("00158d000122a8e8", "lumi.sensor_motion", "", "lumi.sensor_motion", "lumi_sensor_motion.json", 0, NULL);
    zb_device_t *pend = mk("00124b0001020304", "pending", "x", "y", NULL, 1, NULL);
    pend->lib_state = ZB_LIB_PENDING; // interviewed, but the library answer is still pending
    for (int i = 3; i < MAX_DEV; i++)
    {
        char ieee[17];
        snprintf(ieee, sizeof(ieee), "00124b00000000%02x", i);
        mk(ieee, "generic", "", "", NULL, 1, NULL);
    }
    zb_disc_homed_tick();
    CHECK(g_npub == 0); // disabled
    zb_disc_homed_configure(true, "homed");
    for (int i = 0; i < 10; i++) { g_ms += 100; zb_disc_homed_tick(); } // 1 s
    CHECK(g_npub == 5); // 7 devices wait, 5 per second
    for (int i = 0; i < 10; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 7); // the rest, still rate limited
    for (int i = 1; i < 7; i++) CHECK(g_pub[i].t - g_pub[i - 1].t >= ZB_HOMED_RATE_MS);
    CHECK(pubs_to(TP) == 1 && pubs_to(TM) == 1 && pubs_to(TG) == 0);
    CHECK(g_pub[0].retain == 1 && g_pub[0].data[0] == '{');
    for (int i = 0; i < 80; i++) { g_ms += 100; zb_disc_homed_tick(); } // 8 s of scans: nothing changed
    CHECK(g_npub == 7);
    pend->lib_state = ZB_LIB_GENERIC; // library answered: one more definition
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 8 && pubs_to(TG) == 1);
    snprintf(plug->name, sizeof(plug->name), "Kitchen plug"); // rename -> re-sent
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 9 && pubs_to(TP) == 2);
    zb_disc_homed_connected(); // MQTT reconnect: everything again (the broker may be new)
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 17 && pubs_to(TP) == 3 && pubs_to(TM) == 2);

    // ---- 4. removal clears the retained definition; gone from the DB -> cleared; disabled -> all cleared, silent
    zb_disc_homed_remove(plug->ieee);
    CHECK(g_npub == 18 && !strcmp(g_pub[17].topic, TP) && g_pub[17].data[0] == 0 && g_pub[17].retain == 1);
    g_dev[0] = g_dev[7]; g_dev[1] = g_dev[2]; g_dev[2] = g_dev[3]; g_dev[3] = g_dev[4]; g_dev[4] = g_dev[5]; g_dev[5] = g_dev[6]; // plug + motion gone
    g_ndev = 6;
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); } // next scan (2 s)
    CHECK(g_npub == 19 && !strcmp(g_pub[18].topic, TM) && g_pub[18].data[0] == 0);
    zb_disc_homed_configure(false, "homed"); // 6 published devices left
    CHECK(g_npub == 25);
    for (int i = 19; i < 25; i++) CHECK(!strncmp(g_pub[i].topic, "homed/custom/zb_00124b", 22) && g_pub[i].data[0] == 0 && g_pub[i].retain == 1);
    for (int i = 0; i < 40; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 25);

    // ---- 5. publish failure (MQTT down) is retried, not spun
    reset();
    plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    zb_mqtt_io_t down = IO;
    down.pub = NULL;
    zb_disc_homed_set_io(&down);
    zb_disc_homed_configure(true, "homed");
    for (int i = 0; i < 10; i++) { g_ms += 100; zb_disc_homed_tick(); }
    zb_disc_homed_set_io(&IO);
    g_ms += 1000;
    zb_disc_homed_tick();
    CHECK(g_npub == 1 && !strcmp(g_pub[0].topic, TP) && g_pub[0].data[0] == '{');

    // ---- 6. generic mode (no description) = homed recognizeDevice: on/off + level = light (options light: ["level"])
    reset();
    static const uint16_t in2[] = {0x0006, 0x0008, 0x0405};
    zb_device_t *gen = mk("00124b00aabbccdd", "generic", "a", "b", NULL, 3, in2);
    char *gs = def_str(gen);
    CHECK(strstr(gs, "\"exposes\":[\"light\",\"humidity\",\"linkQuality\"]") && strstr(gs, "\"light\":[\"level\"]"));
    CHECK(strstr(gs, "\"status\":{\"inTopic\":\"XZG-80/zigbee/00124b00aabbccdd/state\""));
    CHECK(strstr(gs, "\"level\":{\"inTopic\":\"XZG-80/zigbee/00124b00aabbccdd/state\",\"inPattern\":\"{{ json.level }}\",\"outTopic\":\"XZG-80/zigbee/00124b00aabbccdd/set/level\""));
    free(gs);
    gen->n_ep = 2; gen->ep = realloc(gen->ep, 2 * sizeof(*gen->ep)); gen->ep[1] = gen->ep[0]; gen->ep[1].ep = 2;
    gs = def_str(gen);
    CHECK(strstr(gs, "\"light_1\"") && strstr(gs, "\"light_2\"") && strstr(gs, "/set/status_2\""));
    free(gs);
    // homed colorCapabilities (0x400A, kept as option colorCapabilities_<ep>): xy + temperature -> color, colorTemperature, colorMode
    reset();
    static const uint16_t in3[] = {0x0006, 0x0008, 0x0300};
    gen = mk("00124b00aabbccde", "bulb", "a", "b", NULL, 3, in3);
    gs = def_str(gen);
    CHECK(strstr(gs, "\"light\":[\"level\"]") != NULL);                                         // capabilities not read yet
    free(gs);
    gen->options = cJSON_Parse("{\"colorCapabilities_1\":25}");
    CHECK(zb_generic_color_caps(gen, 1) == 25 && zb_generic_color_caps(gen, 2) == 0);
    gs = def_str(gen);
    CHECK(strstr(gs, "\"light\":[\"level\",\"color\",\"colorTemperature\",\"colorMode\"]") != NULL);
    free(gs);
    cJSON_Delete(gen->options);
    gen->options = cJSON_Parse("{\"colorCapabilities_1\":16}");
    gs = def_str(gen);
    CHECK(strstr(gs, "\"light\":[\"level\",\"colorTemperature\"]") != NULL);
    free(gs);
    cJSON_Delete(gen->options);
    gen->options = cJSON_Parse("{\"colorCapabilities_1\":255}");                                // invalid: ignored (homed)
    CHECK(zb_generic_color_caps(gen, 1) == 0);

    // ---- 7. device options win over the description; multi-endpoint library description (light on ep 1 + 2)
    reset();
    plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    plug->options = cJSON_Parse("{\"voltageLow\":{\"type\":\"sensor\",\"access\":\"r\"}}");
    o = def_json(plug);
    b = cJSON_GetObjectItem(o, "bindings");
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(b, "voltageLow"), "outTopic") == NULL);
    CHECK(!strcmp(sv3(o, "options", "power", "unit"), "W"));
    cJSON_Delete(o);
    static const char TWO[] = "{\"e\":[{\"ep\":1,\"x\":[\"light\",\"power\"]},{\"ep\":2,\"x\":[\"light\"]}],"
        "\"a\":[{\"ep\":1,\"n\":[\"status\"]}],\"o\":{\"light\":{\"type\":\"light\"},\"power\":{\"type\":\"sensor\",\"unit\":\"W\"}}}";
    zb_device_t *bulb = mk("00124b0001020304", "bulb", "x", "bulb", NULL, 1, NULL);
    bulb->lib_state = ZB_LIB_OK; bulb->desc = zb_fmt_desc_parse(TWO, strlen(TWO), "", "bulb", &(int){0}); // any manufacturer
    gs = def_str(bulb);
    CHECK(strstr(gs, "\"exposes\":[\"light_1\",\"power_1\",\"light_2\",\"linkQuality\"]"));

    CHECK(strstr(gs, "\"status_1\":{\"inTopic\":\"XZG-80/zigbee/00124b0001020304/state\",\"inPattern\":\"{{ json.status_1 }}\",\"outTopic\":\"XZG-80/zigbee/00124b0001020304/set/status_1\",\"outPattern\":\"{{ value }}\"}"));
    CHECK(strstr(gs, "\"color_2\":{\"inTopic\":\"XZG-80/zigbee/00124b0001020304/state\",\"inPattern\":\"{{ json.color_2 }}\",\"outTopic\":\"XZG-80/zigbee/00124b0001020304/set/color_2\",\"outPattern\":\"[{{ value[0] }}, {{ value[1] }}, {{ value[2] }}]\"}"));
    free(gs);
    zb_disc_homed_configure(true, "home/garden"); // prefix is one level
    zb_homed_topic(1, topic, sizeof(topic));
    CHECK(!strcmp(topic, "home/custom/zb_0000000000000001"));

    // ---- 7. live settings (getters polled by tick): enable, prefix move, disable
    reset();
    plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    g_cfg_en = false; g_cfg_prefix = "homed";
    zb_disc_homed_set_cfg(c_en, c_prefix);
    zb_disc_homed_tick();
    CHECK(g_npub == 0); // still off
    g_cfg_en = true;
    zb_disc_homed_tick();
    CHECK(g_npub == 1 && !strcmp(g_pub[0].topic, TP) && g_pub[0].data[0] == '{');
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 1);
    g_cfg_prefix = "home/garden"; // one level: clear the old retained definition, publish under the new prefix
    zb_disc_homed_tick();
    CHECK(g_npub == 3 && !strcmp(g_pub[1].topic, TP) && g_pub[1].data[0] == 0 && g_pub[1].retain == 1);
    CHECK(!strcmp(g_pub[2].topic, "home/custom/zb_a4c1382e4e29ffff") && g_pub[2].data[0] == '{');
    g_cfg_en = false;
    zb_disc_homed_tick();
    CHECK(g_npub == 4 && !strcmp(g_pub[3].topic, "home/custom/zb_a4c1382e4e29ffff") && g_pub[3].data[0] == 0);
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 4); // off: silent
    zb_disc_homed_set_cfg(NULL, NULL);

    // ---- 7b. not enough memory for one definition: skipped, tried again after a minute
    reset();
    mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    zb_disc_homed_configure(true, "homed");
    size_t heap = zb_host_heap;
    zb_host_heap = 100;
    for (int i = 0; i < 300; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 0);
    zb_host_heap = heap;
    for (int i = 0; i < 250; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 0); // 55 s
    for (int i = 0; i < 100; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 1 && !strcmp(g_pub[0].topic, TP) && g_pub[0].data[0] == '{');

    // ---- 7c. large definitions are streamed: same bytes, no buffer of their size, a broken transfer is repeated
    {
        static zb_mqtt_io_t gio;
        reset();
        gio = IO;
        gio.pub_gen = b_pub_gen;
        zb_disc_homed_set_io(&gio);
        plug = mk("a4c1382e4e29ffff", "Pad", "Slacky-DIY", "Pad", NULL, 1, NULL);
        cJSON *dj = cJSON_CreateObject(), *xs = cJSON_AddArrayToObject(dj, "e"), *os = cJSON_AddObjectToObject(dj, "o");
        for (int i = 0; i < 140; i++)
        {
            char k[24];
            snprintf(k, sizeof(k), "buttonMode_%d", i);
            cJSON_AddItemToArray(xs, cJSON_CreateString(k));
            cJSON_AddItemToObject(os, k, cJSON_Parse("{\"type\":\"select\",\"enum\":[\"a\",\"b\\\"c\",\"\u00e9\"],\"icon\":\"mdi:x\"}"));
        }
        plug->desc = zb_fmt_desc_build(dj, 1, "Slacky-DIY", "Pad", NULL);
        cJSON_Delete(dj);
        CHECK(plug->desc != NULL);
        char *whole = zb_homed_definition(plug, "XZG-80");
        CHECK(whole && strlen(whole) > 30000);
        zb_host_heap = 30000; // less than the definition
        g_st.fail_at = 7;
        zb_disc_homed_configure(true, "homed");
        zb_disc_homed_tick();
        CHECK(g_ngen == 1 && g_npub == 0);
        g_st.fail_at = 0;
        for (int i = 0; i < 15; i++) { g_ms += 100; zb_disc_homed_tick(); }
        zb_host_heap = heap;
        CHECK(g_ngen == 2 && g_npub == 1 && g_st.pieces > 30 && whole && g_st.p && !strcmp(whole, g_st.p));
        free(whole);
        zb_fmt_desc_free((zb_desc_t *)plug->desc);
        plug->desc = NULL;
        free(g_st.p);
        g_st.p = NULL;
    }

    // ---- 8. generic mode follows the state handlers (Leleka AQ1: on/off is an in-cluster on ep 1 and an out-cluster on ep 2..N)
    reset();
    static uint16_t aq_in1[] = {0x0006, 0x0008}, aq_out1[] = {0x000A}, aq_in2[] = {0x0400}, aq_out2[] = {0x0006};
    zb_endpoint_t aq_eps[2] = {{.ep = 1, .n_in = 2, .in = aq_in1, .n_out = 1, .out = aq_out1}, {.ep = 2, .n_in = 1, .in = aq_in2, .n_out = 1, .out = aq_out2}};
    plug = mk("00124b00aabbcc02", "Leleka AQ1", "MindY", "Leleka AQ1", NULL, 2, aq_in1);
    free(plug->ep); plug->n_ep = 2; // reset() frees it again: heap copy of the endpoints
    plug->ep = calloc(2, sizeof(*plug->ep)); memcpy(plug->ep, aq_eps, 2 * sizeof(*plug->ep));
    plug->state = cJSON_Parse("{\"status_1\":\"on\",\"level\":25}");
    gs = def_str(plug);
    CHECK(strstr(gs, "\"status_1\":{\"inTopic\"")); // in + out endpoints -> the handlers suffix "_1"
    CHECK(!strstr(gs, "\"status\":{\"inTopic\""));
    CHECK(strstr(gs, "/set/status_1\"") && strstr(gs, "\"level\":{\"inTopic\"")); // level: one endpoint, no suffix
    cJSON_Delete(plug->state);
    plug->state = cJSON_Parse("{\"status\":\"on\",\"level\":25}"); // the device reports the key without the suffix
    free(gs); gs = def_str(plug);
    CHECK(strstr(gs, "\"status\":{\"inTopic\":\"XZG-80/zigbee/00124b00aabbcc02/state\"") && !strstr(gs, "\"status_1\"")); // the state wins
    free(gs);

    // ---- 9. a new state key re-sends the definition (it may need another binding), a changed value does not
    reset();
    plug = mk("a4c1382e4e29ffff", "Plug S60", "SONOFF", "S60ZBTPF", "s60zgbtpf.json", 1, NULL);
    plug->state = cJSON_Parse("{\"status\":\"off\"}");
    zb_disc_homed_configure(true, "homed");
    zb_disc_homed_tick();
    CHECK(g_npub == 1);
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 1);
    cJSON_ReplaceItemInObjectCaseSensitive(plug->state, "status", cJSON_CreateString("on"));
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 1); // same keys
    cJSON_AddNumberToObject(plug->state, "energy", 5);
    for (int i = 0; i < 25; i++) { g_ms += 100; zb_disc_homed_tick(); }
    CHECK(g_npub == 2 && !strcmp(g_pub[1].topic, TP)); // new key

    // ---- thermostatProgram (homed special expose: the program keys of the state) and irCode (set by tuyaIRCode)
    reset();
    {
        static const char js[] = "{\"d\":\"t\",\"v\":\"t\",\"e\":[{\"ep\":1,\"x\":[\"thermostat\",\"thermostatProgram\",\"irCode\"]}],"
            "\"p\":[{\"ep\":1,\"n\":[\"thermostatProgram\",\"tuyaIRCode\"]}],\"a\":[{\"ep\":1,\"n\":[\"thermostatProgram\",\"tuyaIRCode\"]}]}";
        zb_device_t *t = mk("00124b0000000077", "Thermo", "M", "T", NULL, 0, NULL);
        int err = 0;
        t->desc = zb_fmt_desc_parse(js, strlen(js), "M", "T", &err);
        CHECK(t->desc != NULL);
        t->lib_state = ZB_LIB_OK;
        t->state = cJSON_Parse("{\"mondayP1Hour\":6,\"mondayP1Temperature\":21,\"scheduleP2Minute\":0,\"monday\":1,\"irCode\":\"x\"}");
        cJSON *def = t->desc ? def_json(t) : NULL;
        const cJSON *bb = cJSON_GetObjectItem(def, "bindings"), *ex = cJSON_GetObjectItem(def, "exposes");
        bool has_tp = false;
        for (const cJSON *it = ex ? ex->child : NULL; it; it = it->next) has_tp |= !strcmp(it->valuestring, "thermostatProgram");
        CHECK(has_tp);
        CHECK(cJSON_GetObjectItem(bb, "thermostatProgram") == NULL);
        CHECK(sv2(bb, "mondayP1Hour", "outTopic") && !strcmp(sv2(bb, "mondayP1Hour", "outTopic"), "XZG-80/zigbee/00124b0000000077/set/mondayP1Hour"));
        CHECK(sv2(bb, "mondayP1Temperature", "outTopic") != NULL);
        CHECK(sv2(bb, "scheduleP2Minute", "inTopic") && !sv2(bb, "scheduleP2Minute", "outTopic")); // no action of this device sets it
        CHECK(cJSON_GetObjectItem(bb, "monday") == NULL);
        CHECK(sv2(bb, "irCode", "outTopic") && !strcmp(sv2(bb, "irCode", "outTopic"), "XZG-80/zigbee/00124b0000000077/set/irCode"));
        CHECK(sv2(bb, "programType", "outTopic") && sv2(bb, "running", "inTopic") && !sv2(bb, "running", "outTopic"));
        cJSON_Delete(def);
        cJSON_Delete(t->state);
        t->state = NULL;
        zb_fmt_desc_free(t->desc);
        t->desc = NULL;
    }

    printf("test_disc_homed: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

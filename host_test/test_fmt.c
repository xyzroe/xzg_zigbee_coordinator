// Host test: hash, root/manufacturer/description parser (library/zb_fmt.c), HOMEd converter (library/zb_homed.c).
// Run with host_test/run.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_lib.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static const cJSON *opt(const zb_desc_t *d, const char *key) // copy, never freed
{
    zb_val_t v;
    return zb_desc_opt(d, key, &v) ? zb_val_json(&v) : NULL;
}

static bool known_zzz(void *ctx, int kind, const char *name)
{
    (void)ctx;
    return kind != 1 || strcmp(name, "zzz") != 0;
}

// a description (d/<hash>.json): identity comes from the chain
static const char EX[] = "{\"d\":\"Tuya smart plug\",\"v\":\"Tuya\","
    "\"e\":[{\"ep\":1,\"x\":[\"switch\",\"power\",\"energy\"]},{\"ep\":2,\"x\":[\"switch\"]}],"
    "\"p\":[{\"ep\":1,\"n\":[\"status\",\"zzz\",\"powerOnStatus\"]},{\"ep\":2,\"n\":[\"zzz\",\"status\",\"zzz\"]}],"
    "\"a\":[{\"ep\":1,\"n\":[\"status\",\"powerOnStatus\"]}],"
    "\"b\":[{\"ep\":1,\"c\":[6,2820]},{\"ep\":2,\"c\":6}],"
    "\"r\":[{\"ep\":1,\"c\":2820,\"a\":1291,\"t\":33,\"min\":10,\"max\":300,\"ch\":5},{\"ep\":1,\"c\":6,\"a\":0,\"t\":16}],"
    "\"q\":[{\"ep\":1,\"c\":2820,\"a\":1291},{\"c\":1794,\"a\":0},{\"ep\":0,\"c\":1,\"a\":1},{\"c\":1}],"
    "\"o\":{\"power\":{\"type\":\"sensor\",\"unit\":\"W\",\"class\":\"power\"},\"powerOnStatus\":{\"type\":\"select\",\"enum\":[\"off\",\"on\",\"previous\"]}}}";

// external converter: a HOMEd library file (docs/custom-device.example.json style) -> the description dbgen would write
static void test_homed(void)
{
    const char *key, *mdl;
    zb_homed_identity("_TZ3000_kqvb5akv", "TS0001", &key, &mdl);
    CHECK(!strcmp(key, "TUYA") && !strcmp(mdl, "_TZ3000_kqvb5akv"));
    zb_homed_identity("XIAOMI", "lumi.x", &key, &mdl);
    CHECK(!strcmp(key, "LUMI") && !strcmp(mdl, "lumi.x"));
    zb_homed_identity("", "aqara.y", &key, &mdl);
    CHECK(!strcmp(key, "LUMI"));
    zb_homed_identity("EFEKTA_x", "m", &key, &mdl);
    CHECK(!strcmp(key, "EFEKTA"));
    zb_homed_identity("SONOFF", "TS0601x", &key, &mdl);
    CHECK(!strcmp(key, "SONOFF") && !strcmp(mdl, "TS0601x"));
    zb_homed_identity("SONOFF", "TS011F", &key, &mdl);                                         // Tuya model id: swapped
    CHECK(!strcmp(key, "TUYA") && !strcmp(mdl, "SONOFF"));

    const char *f = "{\"MyVendor\":[{\"description\":\"MyVendor 2-gang relay R2\",\"modelNames\":[\"R2\",\"R2-EU\"],"
                    "\"properties\":[\"status\"],\"actions\":[\"status\"],\"bindings\":[\"status\",1026],\"reportings\":[\"status\"],\"polls\":[\"status\",\"power\",\"nope\"],"
                    "\"exposes\":[\"switch\",\"temperature\"],\"options\":{\"switch\":\"relay\",\"customAttributes\":{\"x\":{\"clusterId\":64512,"
                    "\"attributeId\":1,\"dataType\":32,\"reporting\":{\"minInterval\":5}}}},\"endpointId\":[1,2]},"
                    "{\"modelNames\":[\"R2\"],\"properties\":[\"temperature\"]},{\"modelNames\":[\"TH\"],\"exposes\":[\"humidity\"]}],"
                    "\"TUYA\":[{\"description\":\"Tuya plug\",\"modelNames\":[\"_TZ3000_abc\"],\"exposes\":[\"switch\"]},"
                    "{\"description\":\"Tuya fallback\",\"modelNames\":[\"TS011F\"],\"exposes\":[\"switch\"]}]}";
    int err = -1;
    zb_desc_t *d = zb_homed_parse(f, strlen(f), "MyVendor", "R2", "my", &err);
    CHECK(d && err == ZB_FMT_OK && d->hash == zb_lib_hash("MyVendor", "R2") && !strcmp(d->text, "MyVendor 2-gang relay R2") && !strcmp(d->vendor, "my"));
    if (d) {
        CHECK(d->multi && d->n_exp == 4 && zb_desc_ref(d, ZB_EXP, 2).ep == 2 && d->n_act == 2);
        CHECK(d->n_prop == 3 && zb_desc_has(d, ZB_PROP, 1, "temperature"));              // second record merged (ep 1)
        CHECK(d->n_bind == 4 && zb_desc_bind(d, 0).c == 6 && zb_desc_bind(d, 2).c == 1026);                        // "status" -> On/Off from the table
        CHECK(d->n_rep >= 4 && zb_desc_rep(d, 0).c == 6 && zb_desc_rep(d, 0).a == 0);
        CHECK(d->n_poll == 4 && zb_desc_poll(d, 0).ep == 1 && zb_desc_poll(d, 0).c == 6 && zb_desc_poll(d, 0).a == 0 && zb_desc_poll(d, 3).ep == 2 && zb_desc_poll(d, 3).c == 0x0B04 && zb_desc_poll(d, 3).a == 0x050B); // homed polls, unknown name dropped
        bool ca = false;
        for (int i = 0; i < d->n_rep; i++)
            ca |= zb_desc_rep(d, i).c == 64512 && zb_desc_rep(d, i).a == 1 && zb_desc_rep(d, i).min == 5 && zb_desc_rep(d, i).max == 3600;
        CHECK(ca);
        const cJSON *sw = opt(d, "switch_2");
        CHECK(cJSON_IsObject(sw) && !strcmp(cJSON_GetObjectItemCaseSensitive(sw, "type")->valuestring, "switch") &&
              !strcmp(cJSON_GetObjectItemCaseSensitive(sw, "access")->valuestring, "rw"));
        const cJSON *t = opt(d, "temperature_1");
        CHECK(cJSON_IsObject(t) && cJSON_GetObjectItemCaseSensitive(t, "unit"));                    // expose.json metadata
        zb_fmt_desc_free(d);
    }
    d = zb_homed_parse(f, strlen(f), "MyVendor", "TH", NULL, &err);
    CHECK(d && !d->multi && d->n_exp == 1 && !d->vendor[0]);
    zb_fmt_desc_free(d);
    CHECK(zb_homed_parse(f, strlen(f), "MyVendor", "R3", "my", &err) == NULL && err == ZB_FMT_E_MISMATCH);
    CHECK(zb_homed_parse(f, strlen(f), "OtherVendor", "R2", "my", &err) == NULL && err == ZB_FMT_E_MISMATCH);
    d = zb_homed_parse(f, strlen(f), "_TZ3000_abc", "TS011F", "my", &err);                     // Tuya: manufacturer name first
    CHECK(d && !strcmp(d->text, "Tuya plug"));
    zb_fmt_desc_free(d);
    d = zb_homed_parse(f, strlen(f), "_TZ3000_zzz", "TS011F", "my", &err);                     // then the model id
    CHECK(d && !strcmp(d->text, "Tuya fallback"));
    zb_fmt_desc_free(d);
    CHECK(zb_homed_parse("[1]", 3, "MyVendor", "R2", "my", &err) == NULL && err == ZB_FMT_E_JSON);
    CHECK(zb_homed_parse("{", 1, "MyVendor", "R2", "my", &err) == NULL && err == ZB_FMT_E_JSON);
}

int main(void)
{
    // hash: vectors from an independent FNV-1a implementation (Python)
    CHECK(zb_lib_hash("_TZ3000_abc", "TS011F") == 0x2730ea08u);
    CHECK(zb_lib_hash("LUMI", "lumi.sensor_ht") == 0xc305fb0du);
    CHECK(zb_lib_hash("_TZ3000_abc", "") == 0x5ca6c3bdu);
    CHECK(zb_lib_hash("", "TS0601") == 0xcb05dbaeu);
    CHECK(zb_lib_hash("IKEA of Sweden", "TRADFRI bulb E27 WS opal 1000lm") == 0x969e23eeu);
    CHECK(zb_lib_hash("_TZ3000_ABC", "TS011F") == 0x2730ea08u);     // manufacturer is lowercased
    CHECK(zb_lib_hash("_TZ3000_abc", "ts011f") != 0x2730ea08u);     // model is not
    CHECK(zb_lib_hash(NULL, NULL) == zb_lib_hash("", ""));

    char hs[9];
    uint32_t back = 1;
    zb_lib_hash_str(0x2730ea08u, hs);
    CHECK(strcmp(hs, "2730ea08") == 0);
    zb_lib_hash_str(0xffffffffu, hs);
    CHECK(strcmp(hs, "ffffffff") == 0);
    CHECK(zb_fmt_hash_parse("2730EA08", &back) == ZB_FMT_OK && back == 0x2730ea08u);
    CHECK(zb_fmt_hash_parse("2730ea0", &back) == ZB_FMT_E_ARG);
    CHECK(zb_fmt_hash_parse("2730ea0g", &back) == ZB_FMT_E_ARG);
    CHECK(zb_fmt_hash_parse(NULL, &back) == ZB_FMT_E_ARG);

    // description
    int err = -1;
    zb_desc_t *d = zb_fmt_desc_parse(EX, strlen(EX), "_TZ3000_abc", "TS011F", &err);
    CHECK(d != NULL && err == ZB_FMT_OK);
    if (d)
    {
        CHECK(d->refs == 1 && d->hash == 0x2730ea08u);
        CHECK(strcmp(d->manuf, "_TZ3000_abc") == 0 && strcmp(d->model, "TS011F") == 0);
        CHECK(strcmp(d->text, "Tuya smart plug") == 0 && strcmp(d->vendor, "Tuya") == 0);
        CHECK(d->n_exp == 4 && zb_desc_ref(d, ZB_EXP, 0).ep == 1 && strcmp(zb_desc_ref(d, ZB_EXP, 0).name, "switch") == 0 && zb_desc_ref(d, ZB_EXP, 3).ep == 2 && strcmp(zb_desc_ref(d, ZB_EXP, 3).name, "switch") == 0);
        CHECK(d->n_prop == 6 && d->n_act == 2 && d->bad == 32);
        CHECK(zb_desc_has(d, ZB_PROP, 2, "status"));
        CHECK(zb_desc_has(d, ZB_PROP, 1, "status") && !zb_desc_has(d, ZB_PROP, 2, "powerOnStatus"));
        CHECK(zb_desc_has(d, ZB_ACT, 1, "powerOnStatus"));
        CHECK(d->n_bind == 3 && zb_desc_bind(d, 0).ep == 1 && zb_desc_bind(d, 0).c == 6 && zb_desc_bind(d, 1).c == 2820 && zb_desc_bind(d, 2).ep == 2 && zb_desc_bind(d, 2).c == 6);
        CHECK(d->n_rep == 2 && zb_desc_rep(d, 0).c == 2820 && zb_desc_rep(d, 0).a == 1291 && zb_desc_rep(d, 0).t == 33 && zb_desc_rep(d, 0).min == 10 && zb_desc_rep(d, 0).max == 300 && zb_desc_rep(d, 0).ch == 5);
        CHECK(zb_desc_rep(d, 1).min == 0 && zb_desc_rep(d, 1).max == 0xffff && zb_desc_rep(d, 1).ch == 0);
        CHECK(d->n_poll == 2 && zb_desc_poll(d, 0).c == 2820 && zb_desc_poll(d, 0).a == 1291 && zb_desc_poll(d, 1).ep == 1 && zb_desc_poll(d, 1).c == 1794 && (d->bad & 32)); // bad items dropped
        CHECK(d->n_opt == 2);
        {
            const cJSON *pw = opt(d, "power");
            CHECK(cJSON_IsObject(pw) && strcmp(cJSON_GetObjectItemCaseSensitive(pw, "type")->valuestring, "sensor") == 0);
            CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(opt(d, "powerOnStatus"), "enum")) == 3);
        }
        CHECK(zb_fmt_multi_ep(d));
        char key[48];
        CHECK(strcmp(zb_fmt_key(key, sizeof(key), "status", 2, true), "status_2") == 0);
        CHECK(strcmp(zb_fmt_key(key, sizeof(key), "status", 1, false), "status") == 0);
        char warn[64];
        CHECK(zb_fmt_unknown(d, 1, known_zzz, NULL, warn, sizeof(warn)) == 1 && strcmp(warn, "zzz") == 0);
        CHECK(zb_fmt_unknown(d, 0, known_zzz, NULL, warn, sizeof(warn)) == 0 && warn[0] == 0);
        CHECK(zb_fmt_unknown(d, 1, known_zzz, NULL, warn, 4) == 1);          // too small buffer: no overflow
        zb_fmt_desc_free(d);
    }

    // issue #44, EFEKTA Egony_Flower: scalar endpoint record, exposes on ep 1, properties spread over eps 1/2/3: no "_<ep>"
    {
        const char *eg = "{\"e\":[{\"ep\":1,\"x\":[\"battery\",\"illuminance\",\"temperature\",\"moisture\"]}],"
                         "\"p\":[{\"ep\":1,\"n\":[\"temperature\"]},{\"ep\":2,\"n\":[\"batteryPercentage\",\"moisture\"]},{\"ep\":3,\"n\":[\"illuminance\"]}]}";
        zb_desc_t *g = zb_fmt_desc_parse(eg, strlen(eg), "EfektaLab_for_you", "Egony_Flower", &err);
        CHECK(g && err == ZB_FMT_OK && !g->multi && g->n_prop == 4);
        CHECK(g && !zb_fmt_multi_ep(g));
        zb_fmt_desc_free(g);
    }

    // identity: wildcard parts, none at all; files of the dropped per-model layout ("s"/"m"/"n") are rejected
    const char *many = "{\"p\":\"status\"}";
    d = zb_fmt_desc_parse(many, strlen(many), "_TZ3000_abc", "", &err);
    CHECK(d && err == ZB_FMT_OK && d->model[0] == 0 && d->hash == 0x5ca6c3bdu);
    CHECK(d && d->n_prop == 1 && strcmp(zb_desc_ref(d, ZB_PROP, 0).name, "status") == 0 && zb_desc_ref(d, ZB_PROP, 0).ep == 1 && !d->multi);   // string instead of a list
    zb_fmt_desc_free(d);
    d = zb_fmt_desc_parse(many, strlen(many), "", "TS0601", &err);
    CHECK(d && d->manuf[0] == 0 && d->hash == 0xcb05dbaeu);
    zb_fmt_desc_free(d);
    CHECK(zb_fmt_desc_parse(many, strlen(many), "", "", &err) == NULL && err == ZB_FMT_E_ARG);
    CHECK(zb_fmt_desc_parse(many, strlen(many), NULL, NULL, &err) == NULL && err == ZB_FMT_E_ARG);
    CHECK(zb_fmt_desc_parse("{\"s\":1,\"m\":\"a\",\"n\":\"b\"}", strlen("{\"s\":1,\"m\":\"a\",\"n\":\"b\"}"), "a", "b", &err) == NULL && err == ZB_FMT_E_SCHEMA);
    CHECK(zb_fmt_desc_parse("{\"m\":", 5, "a", "b", &err) == NULL && err == ZB_FMT_E_JSON);
    CHECK(zb_fmt_desc_parse(NULL, 0, "a", "b", &err) == NULL);
    CHECK(zb_fmt_desc_parse("", 0, "a", "b", &err) == NULL);

    // limits
    char big[8192] = "{\"e\":[";
    for (int i = 0; i < 70; i++) { char one[16]; snprintf(one, sizeof(one), "%s\"x%d\"", i ? "," : "", i); strcat(big, one); }
    strcat(big, "],\"p\":[\"ok\",\"\",\"thisNameIsMuchLongerThanTheLimitOf30CharsX\",123],\"r\":[{\"c\":1,\"a\":2,\"t\":3},{\"a\":2,\"t\":3}],\"b\":[6,\"bad\",70000]}");
    d = zb_fmt_desc_parse(big, strlen(big), "a", "b", &err);
    CHECK(d && err == ZB_FMT_OK && d->n_exp == 70 && !strcmp(zb_desc_ref(d, ZB_EXP, 69).name, "x69"));      // no limit
    CHECK(d && d->n_prop == 1 && d->bad == (2 | 8 | 16));                                   // empty and over-long names are dropped
    CHECK(d && d->n_rep == 1 && zb_desc_rep(d, 0).c == 1 && (d->bad & 16));
    CHECK(d && d->n_bind == 1 && zb_desc_bind(d, 0).c == 6 && (d->bad & 8));
    zb_fmt_desc_free(d);

    int schema = 0;
    bool hit = false;
    // chain: root prefixes, manufacturer file, description
    CHECK(zb_lib_manuf_hash("") == 0x811c9dc5u && zb_lib_manuf_hash("SONOFF") == zb_lib_manuf_hash("sonoff"));
    CHECK(zb_lib_manuf_hash("sonoff") == 0xad838318u && zb_lib_text_hash("", 0) == 0x811c9dc5u);
    const char *rt = "{\"s\":2,\"u\":\"x\",\"g\":\"2026-12-12T08:43:47Z\",\"f\":\"20261212\",\"c\":3,\"n\":2,\"m\":\"ad8383811c9d\"}";
    CHECK(zb_fmt_root_find(rt, strlen(rt), zb_lib_manuf_hash("SONOFF"), &schema, &hit, NULL) == 2 && schema == 2 && hit);
    CHECK(zb_fmt_root_find(rt, strlen(rt), zb_lib_manuf_hash(""), NULL, &hit, NULL) == 2 && hit);
    CHECK(zb_fmt_root_find(rt, strlen(rt), zb_lib_manuf_hash("MindY"), &schema, &hit, NULL) == 2 && !hit);
    CHECK(zb_fmt_root_find("{\"s\":3,\"m\":\"ad8383\"}", 21, 0xad838300u, &schema, &hit, NULL) == 0 && schema == 3 && !hit);
    CHECK(zb_fmt_root_find("{\"s\":2,\"m\":\"ad838\"}", 20, 0, &schema, &hit, NULL) == 0); // not a multiple of 6
    int blob = 9;
    CHECK(zb_fmt_root_find(rt, strlen(rt), 0, &schema, &hit, &blob) == 2 && blob == 0); // no "b": JSON only
    static const char rb[] = "{\"s\":2,\"b\":1,\"m\":\"ad8383\"}";
    CHECK(zb_fmt_root_find(rb, strlen(rb), 0, &schema, NULL, &blob) == 1 && schema == 2 && blob == 1);
    CHECK(zb_fmt_root_find(NULL, 0, 0, &schema, &hit, NULL) == 0 && schema == 0);
    for (size_t i = 0; i < strlen(rt); i++) CHECK(zb_fmt_root_find(rt, i, 0, &schema, &hit, NULL) == 0); // cut anywhere: unusable
    const char *mf = "{\"n\":\"SONOFF\",\"l\":{\"\":\"0000000a\",\"S60ZBTPF\":\"2b9de1ec\"}}";
    uint32_t ch = 0;
    CHECK(zb_fmt_manuf_find(mf, strlen(mf), "sonoff", "S60ZBTPF", &ch) == ZB_FMT_OK && ch == 0x2b9de1ecu);
    CHECK(zb_fmt_manuf_find(mf, strlen(mf), "SONOFF", "", &ch) == ZB_FMT_OK && ch == 10);
    CHECK(zb_fmt_manuf_find(mf, strlen(mf), "SONOFF", "s60zbtpf", &ch) == ZB_FMT_E_MISMATCH);   // model is case sensitive
    CHECK(zb_fmt_manuf_find(mf, strlen(mf), "IKEA", "S60ZBTPF", &ch) == ZB_FMT_E_MISMATCH);     // hash collision guard
    CHECK(zb_fmt_manuf_find("{", 1, "SONOFF", "", &ch) == ZB_FMT_E_JSON);
    for (size_t i = 0; i < strlen(mf); i++) CHECK(zb_fmt_manuf_find(mf, i, "SONOFF", "", &ch) == ZB_FMT_E_JSON); // cut file
    const char *me = " { \"x\" : [1,{\"l\":\"]\"}] , \"n\" : \"A\\u00e4\\\"b\", \"l\" : { \"m\\u00d6\" : \"0000000b\" , \"q\":7, \"bad\":\"123\" } } ";
    CHECK(zb_fmt_manuf_find(me, strlen(me), "a\xc3\xa4\"B", "m\xc3\x96", &ch) == ZB_FMT_OK && ch == 11); // escapes, white space, other members
    CHECK(zb_fmt_manuf_find(me, strlen(me), "A\xc3\xa4\"b", "q", &ch) == ZB_FMT_E_MISMATCH && zb_fmt_manuf_find(me, strlen(me), "A\xc3\xa4\"b", "bad", &ch) == ZB_FMT_E_MISMATCH);
    CHECK(zb_fmt_tree_size("{\"a\":[1,true,\"xy\"]}", 19) == 6u * 44 - 44 + 16 + 16); // 5 items, key "a", string "xy"
    CHECK(zb_fmt_tree_size("", 0) == 0 && zb_fmt_tree_size("\"abc", 4) > 0);
    const char *d2 = "{\"d\":\"Plug\",\"v\":\"sonoff\",\"e\":[{\"ep\":1,\"x\":[\"switch\"]}]}";
    int e2 = 0;
    d = zb_fmt_desc_parse(d2, strlen(d2), "SONOFF", "S60ZBTPF", &e2);
    CHECK(d && !strcmp(d->manuf, "SONOFF") && !strcmp(d->model, "S60ZBTPF") && d->hash == zb_lib_hash("SONOFF", "S60ZBTPF") && d->n_exp == 1);
    if (d) zb_fmt_desc_free(d);
    CHECK(zb_fmt_desc_parse(d2, strlen(d2), "", "", &e2) == NULL);                              // needs the identity

    test_homed();

    CHECK(zb_fmt_backoff_s(0) == 60 && zb_fmt_backoff_s(1) == 60 && zb_fmt_backoff_s(2) == 300 && zb_fmt_backoff_s(3) == 1800 && zb_fmt_backoff_s(99) == 1800);

    printf("test_fmt: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

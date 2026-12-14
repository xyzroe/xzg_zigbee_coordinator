// HOMEd library file -> description (external converters, docs/CUSTOM_DEVICES.md).
// A file in the HOMEd format ({"<manufacturerName>": [{"modelNames": [...], "properties": [...], ...}]}, the same
// JSON as homed-service-zigbee/deploy/data/usr/share/homed-zigbee/*.json) is converted the way tools/dbgen.py
// convert()/merge() do it, then parsed by zb_fmt_desc_parse(): a device sees the same description from an external
// file as from ddb. Record lookup = homed DeviceList::identityHandler + setupDevice (every matching record applies).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "zb_lib.h"
#include "zb_homed_tab.h"

static const char *const LUMI[] = {"aqara", "Aqara", "XIAOMI"};
static const char *const ORVIBO[] = {"131c854783bc45c9b2ac58088d09571c", "585fdfb8c2304119a2432e9845cf2623", "52debf035a1b4a66af56415474646c02",
                                     "700ae5aab3414ec09c1872efe7b8755a", "75a4bfe8ef9c4350830a25d13e3ab068", "895a2d80097f4ae2b2d40500d5e03dcc",
                                     "b2e57a0f606546cd879a1a54790827d6", "b7e305eb329f497384e966fe3fb0ac69", "c670e231d1374dbc9e3c6a9fffbd0ae6",
                                     "da2edf1ded0d44e1815d06f45ce02029", "e70f96b3773a4c9283c6862dbafb6a99", "fdd76effa0e146b4bdafa0c203a37192"};
static const char *const SPECIAL[] = {"switch", "lock", "light", "media", "cover", "thermostat", "thermostatProgram"}; // dbgen SPECIAL: "rw"

static bool in(const char *s, const char *const *list, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!strcmp(s, list[i]))
            return true;
    return false;
}

static bool has_ci(const char *s, const char *sub)
{
    for (size_t n = strlen(sub); *s; s++)
        if (!strncasecmp(s, sub, n))
            return true;
    return false;
}

// ^TS\d{3}[0-9EF][AB]?$ / ^_TZ[23E]\d{3}_\S+$ (homed identityHandler; dbgen TS_MODEL / TUYA_MANUF)
static bool tuya_model(const char *m)
{
    if (strncmp(m, "TS", 2) || !isdigit((unsigned char)m[2]) || !isdigit((unsigned char)m[3]) || !isdigit((unsigned char)m[4]))
        return false;
    if (!isdigit((unsigned char)m[5]) && m[5] != 'E' && m[5] != 'F')
        return false;
    return !m[6] || ((m[6] == 'A' || m[6] == 'B') && !m[7]);
}

static bool tuya_manuf(const char *m)
{
    if (!strncmp(m, "_TYZB01_", 8) || !strncmp(m, "TUYA", 4))
        return true;
    if (strncmp(m, "_TZ", 3) || (m[3] != '2' && m[3] != '3' && m[3] != 'E') || !isdigit((unsigned char)m[4]) || !isdigit((unsigned char)m[5]) ||
        !isdigit((unsigned char)m[6]) || m[7] != '_' || !m[8])
        return false;
    for (const char *p = m + 8; *p; p++)
        if (isspace((unsigned char)*p))
            return false;
    return true;
}

void zb_homed_identity(const char *manuf, const char *model, const char **key, const char **mdl)
{
    *key = manuf;
    *mdl = model;
    if ((!manuf[0] && !strncmp(model, "aqara", 5)) || in(manuf, LUMI, sizeof(LUMI) / sizeof(*LUMI)))
        *key = "LUMI";
    else if (!strcmp(manuf, "\002KE"))
        *key = "IKEA of Sweden";
    else if (in(model, ORVIBO, sizeof(ORVIBO) / sizeof(*ORVIBO)))
        *key = "ORVIBO";
    else if (has_ci(manuf, "efekta"))
        *key = "EFEKTA";
    else if (tuya_model(model) || tuya_manuf(manuf)) {
        *key = "TUYA";
        *mdl = manuf;
    }
}

static bool list_has(const cJSON *arr, const char *s)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) if (cJSON_IsString(it) && !strcmp(it->valuestring, s)) return true;
    return false;
}

static cJSON *arr_of(cJSON *out, const char *key)
{
    cJSON *a = cJSON_GetObjectItemCaseSensitive(out, key);
    return a ? a : cJSON_AddArrayToObject(out, key);
}

// {"ep":e,"<k>":[names...]} for every endpoint; names longer than ZB_LIB_NAME_MAX dropped (dbgen refs())
static void refs(cJSON *out, const char *key, const char *k, const cJSON *names, const int *eps, int neps)
{
    cJSON *tmp = cJSON_CreateArray();
    const cJSON *it;
    cJSON_ArrayForEach(it, names) if (cJSON_IsString(it) && it->valuestring[0] && strlen(it->valuestring) <= ZB_LIB_NAME_MAX)
        cJSON_AddItemToArray(tmp, cJSON_CreateString(it->valuestring));
    if (cJSON_GetArraySize(tmp))
        for (int i = 0; i < neps; i++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "ep", eps[i]);
            cJSON_AddItemToObject(o, k, cJSON_Duplicate(tmp, true));
            cJSON_AddItemToArray(arr_of(out, key), o);
        }
    cJSON_Delete(tmp);
}

static void rep_add(cJSON *out, int ep, int c, int a, int t, int min, int max, int ch)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ep", ep);
    cJSON_AddNumberToObject(o, "c", c);
    cJSON_AddNumberToObject(o, "a", a);
    cJSON_AddNumberToObject(o, "t", t);
    cJSON_AddNumberToObject(o, "min", min);
    cJSON_AddNumberToObject(o, "max", max);
    cJSON_AddNumberToObject(o, "ch", ch);
    cJSON_AddItemToArray(arr_of(out, "r"), o);
}

static const char *expose_meta(const char *name)
{
    size_t lo = 0, hi = zb_homed_expose_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(zb_homed_expose[mid].name, name);
        if (!c)
            return zb_homed_expose[mid].meta;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

// one record into out (dbgen convert() + merge())
static void convert(cJSON *out, const cJSON *rec, const char *vendor)
{
    int eps[16], neps = 0;
    const cJSON *ep = cJSON_GetObjectItemCaseSensitive(rec, "endpointId"), *it;
    bool multi = cJSON_IsArray(ep);
    if (multi) {
        cJSON_ArrayForEach(it, ep) if (cJSON_IsNumber(it) && it->valueint >= 1 && it->valueint <= 254 && neps < 16) eps[neps++] = it->valueint;
    } else
        eps[neps++] = cJSON_IsNumber(ep) && ep->valueint >= 1 && ep->valueint <= 254 ? ep->valueint : 1;
    const cJSON *desc = cJSON_GetObjectItemCaseSensitive(rec, "description");
    if (cJSON_IsString(desc) && desc->valuestring[0] && !cJSON_GetObjectItemCaseSensitive(out, "d")) {
        char d[ZB_LIB_TEXT_MAX + 1];
        snprintf(d, sizeof(d), "%s", desc->valuestring);
        cJSON_AddStringToObject(out, "d", d);
    }
    if (vendor && vendor[0] && !cJSON_GetObjectItemCaseSensitive(out, "v")) {
        char v[ZB_LIB_NAME_MAX + 1];
        snprintf(v, sizeof(v), "%s", vendor);
        cJSON_AddStringToObject(out, "v", v);
    }
    if (multi && !cJSON_GetObjectItemCaseSensitive(out, "multi"))
        cJSON_AddNumberToObject(out, "multi", 1);
    const cJSON *props = cJSON_GetObjectItemCaseSensitive(rec, "properties"), *acts = cJSON_GetObjectItemCaseSensitive(rec, "actions");
    const cJSON *exps = cJSON_GetObjectItemCaseSensitive(rec, "exposes");
    refs(out, "e", "x", exps, eps, neps);
    refs(out, "p", "n", props, eps, neps);
    refs(out, "a", "n", acts, eps, neps);
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(rec, "bindings")) {
        int c = -1;
        if (cJSON_IsNumber(it) && it->valueint >= 0 && it->valueint <= 0xffff)
            c = it->valueint;
        else if (cJSON_IsString(it))
            for (unsigned i = 0; i < zb_homed_bind_n && c < 0; i++)
                if (!strcmp(zb_homed_bind[i].name, it->valuestring))
                    c = zb_homed_bind[i].c;
        for (int e = 0; c >= 0 && e < neps; e++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "ep", eps[e]);
            cJSON_AddItemToObject(o, "c", cJSON_CreateIntArray(&c, 1));
            cJSON_AddItemToArray(arr_of(out, "b"), o);
        }
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(rec, "reportings")) {
        for (int e = 0; cJSON_IsString(it) && e < neps; e++)
            for (unsigned i = 0; i < zb_homed_rep_n; i++)
                if (!strcmp(zb_homed_rep[i].name, it->valuestring)) {
                    const zb_homed_rep_t *r = &zb_homed_rep[i];
                    rep_add(out, eps[e], r->c, r->a, r->t, r->min, r->max, (int)r->ch);
                }
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(rec, "polls")) { // homed "<name>Poll" -> "q"
        for (int e = 0; cJSON_IsString(it) && e < neps; e++)
            for (unsigned i = 0; i < zb_homed_poll_n; i++)
                if (!strcmp(zb_homed_poll[i].name, it->valuestring)) {
                    cJSON *q = cJSON_CreateObject();
                    cJSON_AddNumberToObject(q, "ep", eps[e]);
                    cJSON_AddNumberToObject(q, "c", zb_homed_poll[i].c);
                    cJSON_AddNumberToObject(q, "a", zb_homed_poll[i].a);
                    cJSON_AddItemToArray(arr_of(out, "q"), q);
                }
    }
    // options verbatim ("_<ep>" suffix for endpoint arrays, as homed) + expose metadata
    const cJSON *opts = cJSON_GetObjectItemCaseSensitive(rec, "options");
    cJSON *o = cJSON_GetObjectItemCaseSensitive(out, "o");
    if (!o)
        o = cJSON_AddObjectToObject(out, "o");
    char key[ZB_LIB_NAME_MAX + 48];
    cJSON_ArrayForEach(it, (cJSON_IsObject(opts) ? opts : NULL)) {
        for (int e = 0; e < (multi ? neps : 1); e++) {
            if (multi)
                snprintf(key, sizeof(key), "%s_%d", it->string, eps[e]);
            else
                snprintf(key, sizeof(key), "%s", it->string);
            cJSON_DeleteItemFromObjectCaseSensitive(o, key);
            cJSON_AddItemToObject(o, key, cJSON_Duplicate(it, true));
        }
    }
    for (int e = 0; e < neps; e++) {
        cJSON_ArrayForEach(it, exps) {
            if (!cJSON_IsString(it) || !it->valuestring[0] || strlen(it->valuestring) > ZB_LIB_NAME_MAX)
                continue;
            char base[ZB_LIB_NAME_MAX + 1];
            snprintf(base, sizeof(base), "%s", it->valuestring);
            char *us = strchr(base, '_');
            if (us)
                *us = 0;
            if (multi)
                snprintf(key, sizeof(key), "%s_%d", base, eps[e]);
            else
                snprintf(key, sizeof(key), "%s", it->valuestring);
            bool special = in(base, SPECIAL, sizeof(SPECIAL) / sizeof(*SPECIAL));
            const char *mt = special ? NULL : expose_meta(base);
            cJSON *meta = mt ? cJSON_Parse(mt) : cJSON_CreateObject();
            if (special)
                cJSON_AddStringToObject(meta, "type", base);
            const cJSON *own = cJSON_GetObjectItemCaseSensitive(o, key), *x;
            cJSON_ArrayForEach(x, (cJSON_IsObject(own) ? own : NULL)) {
                cJSON_DeleteItemFromObjectCaseSensitive(meta, x->string);
                cJSON_AddItemToObject(meta, x->string, cJSON_Duplicate(x, true));
            }
            bool p = list_has(props, base), a = list_has(acts, base);
            const char *access = special ? "rw" : p && a ? "rw" : p ? "r" : a ? "w" : NULL;
            if (!meta->child && !access) {
                cJSON_Delete(meta);
                continue;
            }
            if (access) {
                cJSON_DeleteItemFromObjectCaseSensitive(meta, "access");
                cJSON_AddStringToObject(meta, "access", access);
            }
            cJSON_DeleteItemFromObjectCaseSensitive(o, key);
            cJSON_AddItemToObject(o, key, meta);
        }
        // customAttributes with a "reporting" object: reportings (dbgen: every endpoint, plain + "_<ep>" variants)
        for (int k = -1; k < neps; k++) {
            if (k < 0)
                snprintf(key, sizeof(key), "customAttributes");
            else
                snprintf(key, sizeof(key), "customAttributes_%d", eps[k]);
            const cJSON *ca = cJSON_IsObject(opts) ? cJSON_GetObjectItemCaseSensitive(opts, key) : NULL, *x;
            cJSON_ArrayForEach(x, (cJSON_IsObject(ca) ? ca : NULL)) {
                const cJSON *c = cJSON_GetObjectItemCaseSensitive(x, "clusterId"), *a = cJSON_GetObjectItemCaseSensitive(x, "attributeId");
                const cJSON *t = cJSON_GetObjectItemCaseSensitive(x, "dataType"), *rr = cJSON_GetObjectItemCaseSensitive(x, "reporting");
                if (!cJSON_IsObject(rr) || !cJSON_IsNumber(c) || !cJSON_IsNumber(a) || !cJSON_IsNumber(t))
                    continue;
                const cJSON *mi = cJSON_GetObjectItemCaseSensitive(rr, "minInterval"), *ma = cJSON_GetObjectItemCaseSensitive(rr, "maxInterval");
                const cJSON *vc = cJSON_GetObjectItemCaseSensitive(rr, "valueChange");
                rep_add(out, eps[e], c->valueint, a->valueint, t->valueint, cJSON_IsNumber(mi) ? mi->valueint : 0,
                        cJSON_IsNumber(ma) ? ma->valueint : 3600, cJSON_IsNumber(vc) ? vc->valueint : 1);
            }
        }
    }
    if (!o->child)
        cJSON_DeleteItemFromObjectCaseSensitive(out, "o");
}

zb_desc_t *zb_homed_parse(const char *json, size_t len, const char *manuf, const char *model, const char *vendor, int *err)
{
    if (err)
        *err = ZB_FMT_E_JSON;
    if (!json || !len || !manuf || !model || (!manuf[0] && !model[0]))
        return NULL;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    const char *key, *mdl;
    zb_homed_identity(manuf, model, &key, &mdl);
    const cJSON *recs = cJSON_GetObjectItemCaseSensitive(root, key), *rec;
    cJSON *out = cJSON_CreateObject();
    int found = 0;
    // exact model first; Tuya: records listing the device's own model id when no record lists its manufacturer name
    for (int pass = 0; pass < 2 && !found; pass++) {
        const char *want = pass ? model : mdl;
        if (pass && strcmp(key, "TUYA"))
            break;
        cJSON_ArrayForEach(rec, (cJSON_IsArray(recs) ? recs : NULL)) if (cJSON_IsObject(rec) && list_has(cJSON_GetObjectItemCaseSensitive(rec, "modelNames"), want)) {
            convert(out, rec, vendor);
            found++;
        }
    }
    cJSON_Delete(root);
    if (!found) {
        cJSON_Delete(out);
        if (err)
            *err = ZB_FMT_E_MISMATCH;
        return NULL;
    }
    char *text = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    zb_desc_t *d = text ? zb_fmt_desc_parse(text, strlen(text), manuf, model, err) : NULL;
    if (!text && err)
        *err = ZB_FMT_E_NOMEM;
    cJSON_free(text);
    return d;
}

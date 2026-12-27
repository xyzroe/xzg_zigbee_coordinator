// IDF-free part of the library client: hash, root/manufacturer/description parser, warnings.
// Format: docs/ZIGBEE_INTERFACES.md §3.1/§3.2, docs/ZIGBEE_LIBRARY.md. Host-tested in host_test.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_lib.h"

// ---- allocator ----
static void *(*am)(size_t) = malloc;
static void (*af)(void *) = free;

void zb_fmt_set_alloc(void *(*malloc_fn)(size_t), void (*free_fn)(void *))
{
    am = malloc_fn ? malloc_fn : malloc;
    af = free_fn ? free_fn : free;
}

void *zb_fmt_alloc(size_t n)
{
    return am((n + 3u) & ~(size_t)3u);
}

void zb_fmt_free(void *p)
{
    af(p);
}

// ---- hash (D4) ----
uint32_t zb_lib_hash(const char *manuf, const char *model)
{
    uint32_t h = 2166136261u;
    for (const char *p = manuf; p && *p; p++) h = (h ^ (uint8_t)tolower((unsigned char)*p)) * 16777619u;
    h = (h ^ 0x1f) * 16777619u;
    for (const char *p = model; p && *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return h;
}

uint32_t zb_lib_manuf_hash(const char *manuf)
{
    uint32_t h = 2166136261u;
    for (const char *p = manuf; p && *p; p++) h = (h ^ (uint8_t)tolower((unsigned char)*p)) * 16777619u;
    return h;
}

uint32_t zb_lib_text_hash(const char *text, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) h = (h ^ (uint8_t)text[i]) * 16777619u;
    return h;
}

void zb_lib_hash_str(uint32_t hash, char out[9])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) out[i] = hex[(hash >> (28 - 4 * i)) & 15];
    out[8] = 0;
}

int zb_fmt_hash_parse(const char *s, uint32_t *out)
{
    if (!s || !out || strlen(s) != 8) return ZB_FMT_E_ARG;
    uint32_t h = 0;
    for (int i = 0; i < 8; i++)
    {
        char c = s[i];
        uint8_t v;
        if (c >= '0' && c <= '9') v = (uint8_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (uint8_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (uint8_t)(c - 'A' + 10);
        else return ZB_FMT_E_ARG;
        h = (h << 4) | v;
    }
    *out = h;
    return ZB_FMT_OK;
}

// ---- text scanner ----
// index.json and m/<hash>.json are read where they are: a cJSON tree of a 7 KB manufacturer file takes 18 KB.
typedef struct { const char *p, *e; } js_t; // unread text
typedef struct { const char *p; size_t n; bool esc; } js_str_t; // characters between the quotes, esc = has a backslash

static char js_peek(js_t *s) // next character that is not white space, 0 = end of the text
{
    while (s->p < s->e && (*s->p == ' ' || *s->p == '\n' || *s->p == '\r' || *s->p == '\t')) s->p++;
    return s->p < s->e ? *s->p : 0;
}
static bool js_ch(js_t *s, char c)
{
    if (js_peek(s) != c || !c) return false;
    s->p++;
    return true;
}
static bool js_str(js_t *s, js_str_t *out)
{
    if (!js_ch(s, '"')) return false;
    out->p = s->p;
    out->esc = false;
    for (; s->p < s->e && *s->p != '"'; s->p++)
        if (*s->p == '\\') { out->esc = true; if (++s->p >= s->e) return false; }
    out->n = (size_t)(s->p - out->p);
    return s->p < s->e && *s->p++ == '"';
}
static bool js_skip(js_t *s) // any value; brackets are counted, not matched by kind
{
    int depth = 0;
    js_str_t x;
    do
    {
        char c = js_peek(s);
        if (!c) return false;
        if (c == '"') { if (!js_str(s, &x)) return false; }
        else if (c == '{' || c == '[') { depth++; s->p++; }
        else if (c == '}' || c == ']') { if (--depth < 0) return false; s->p++; }
        else if (c == ',' || c == ':') { if (!depth) return false; s->p++; }
        else while (s->p < s->e && !strchr(",:]} \n\r\t", *s->p)) s->p++; // number or literal
    } while (depth);
    return true;
}
static bool js_eq(const js_str_t *x, const char *want, bool ci)
{
    char *own = NULL;
    const char *p = x->p;
    size_t n = x->n;
    if (x->esc) // rare: let cJSON decode this one string
    {
        cJSON *j = cJSON_ParseWithLength(x->p - 1, x->n + 2);
        own = cJSON_IsString(j) ? j->valuestring : NULL;
        if (own) j->valuestring = NULL;
        cJSON_Delete(j);
        if (!own) return false;
        p = own;
        n = strlen(own);
    }
    bool eq = strlen(want) == n;
    for (size_t i = 0; eq && i < n; i++)
        eq = ci ? tolower((unsigned char)p[i]) == tolower((unsigned char)want[i]) : p[i] == want[i];
    cJSON_free(own);
    return eq;
}
// opens the object and calls cb(key, value) for each member; cb must consume the value. false = malformed
static bool js_members(js_t *s, bool (*cb)(void *ctx, const js_str_t *key, js_t *val), void *ctx)
{
    js_str_t k;
    if (!js_ch(s, '{')) return false;
    if (js_ch(s, '}')) return true;
    do
        if (!js_str(s, &k) || !js_ch(s, ':') || !cb(ctx, &k, s)) return false;
    while (js_ch(s, ','));
    return js_ch(s, '}');
}

// ---- root / manufacturer file ----
typedef struct { int schema, blob; js_str_t m; bool has_m; } root_ctx_t;
static int js_uint(js_t *v) // value not consumed; 0 when it is not a number
{
    int n = 0;
    js_peek(v);
    for (const char *p = v->p; p < v->e && *p >= '0' && *p <= '9' && n < 100000; p++) n = n * 10 + (*p - '0');
    return n;
}
static bool root_cb(void *ctx, const js_str_t *k, js_t *v)
{
    root_ctx_t *c = ctx;
    if (js_eq(k, "m", false) && js_peek(v) == '"') return (c->has_m = js_str(v, &c->m));
    if (js_eq(k, "s", false)) c->schema = js_uint(v);
    else if (js_eq(k, "b", false)) c->blob = js_uint(v);
    return js_skip(v);
}

int zb_fmt_root_find(const char *json, size_t len, uint32_t manuf_hash, int *schema, bool *found, int *blob)
{
    js_t s = { json, json ? json + len : json };
    root_ctx_t c = { 0 };
    bool ok = json && len && js_members(&s, root_cb, &c);
    if (schema) *schema = ok ? c.schema : 0;
    if (found) *found = false;
    if (blob) *blob = ok ? c.blob : 0;
    if (!ok || c.schema != ZB_LIB_SCHEMA || !c.has_m || !c.m.n || c.m.n % ZB_LIB_ROOT_HEX) return 0;
    char hs[9];
    zb_lib_hash_str(manuf_hash, hs);
    for (size_t i = 0; found && !*found && i < c.m.n; i += ZB_LIB_ROOT_HEX) *found = !memcmp(c.m.p + i, hs, ZB_LIB_ROOT_HEX);
    return (int)(c.m.n / ZB_LIB_ROOT_HEX);
}

typedef struct { const char *manuf, *model; bool has_n, has_l, same, hit; uint32_t hash; } manuf_ctx_t;
static bool model_cb(void *ctx, const js_str_t *k, js_t *v)
{
    manuf_ctx_t *c = ctx;
    js_str_t x;
    if (c->hit || !js_eq(k, c->model, false) || js_peek(v) != '"') return js_skip(v);
    if (!js_str(v, &x)) return false;
    char hs[9] = "";
    if (x.n == 8) memcpy(hs, x.p, 8);
    c->hit = zb_fmt_hash_parse(hs, &c->hash) == ZB_FMT_OK;
    return true;
}
static bool manuf_cb(void *ctx, const js_str_t *k, js_t *v)
{
    manuf_ctx_t *c = ctx;
    js_str_t x;
    if (js_eq(k, "n", false) && js_peek(v) == '"')
    {
        if (!js_str(v, &x)) return false;
        c->has_n = true;
        c->same = js_eq(&x, c->manuf, true);
        return true;
    }
    if (js_eq(k, "l", false) && js_peek(v) == '{') return (c->has_l = js_members(v, model_cb, c));
    return js_skip(v);
}

int zb_fmt_manuf_find(const char *json, size_t len, const char *manuf, const char *model, uint32_t *desc)
{
    js_t s = { json, json ? json + len : json };
    manuf_ctx_t c = { .manuf = manuf ? manuf : "", .model = model ? model : "" };
    if (!json || !len || !js_members(&s, manuf_cb, &c) || !c.has_n || !c.has_l) return ZB_FMT_E_JSON;
    if (!c.same || !c.hit) return ZB_FMT_E_MISMATCH; // not the same name: manufacturer hash collision
    *desc = c.hash;
    return ZB_FMT_OK;
}

// ---- memory of a cJSON tree ----
// 32-bit target: 40 bytes per item + its strings, 4 bytes of heap overhead per block, blocks of 4 bytes, at least 12
#define JS_BLOCK(n) ((((n) + 3u) & ~(size_t)3u) < 12 ? 16u : (((n) + 3u) & ~(size_t)3u) + 4u)
size_t zb_fmt_tree_size(const char *json, size_t len)
{
    size_t sum = 0;
    for (size_t i = 0; json && i < len; i++)
    {
        char c = json[i];
        if (c == '"')
        {
            size_t a = ++i;
            for (; i < len && json[i] != '"'; i++) if (json[i] == '\\') i++;
            sum += JS_BLOCK((i < len ? i : len) - a + 1);
            for (a = i + 1; a < len && (json[a] == ' ' || json[a] == '\n' || json[a] == '\r' || json[a] == '\t'); a++) {}
            if (a >= len || json[a] != ':') sum += JS_BLOCK(40); // a value, not a key
        }
        else if (c == '{' || c == '[') sum += JS_BLOCK(40);
        else if (c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))
        {
            sum += JS_BLOCK(40);
            while (i + 1 < len && !strchr(",:]}[{\" \n\r\t", json[i + 1])) i++;
        }
    }
    return sum;
}

// ---- description ----
zb_desc_t *zb_fmt_desc_parse(const char *json, size_t len, const char *manuf, const char *model, int *err)
{
    int e = ZB_FMT_E_JSON;
    zb_desc_t *d = NULL;
    cJSON *root = json && len ? cJSON_ParseWithLength(json, len) : NULL;
    if (cJSON_GetObjectItemCaseSensitive(root, "s")) e = ZB_FMT_E_SCHEMA; // file of the dropped per-model layout (old cache)
    else if (root) d = zb_fmt_desc_build(root, zb_lib_text_hash(json, len), manuf, model, &e);
    cJSON_Delete(root);
    if (err) *err = e;
    return d;
}

bool zb_fmt_multi_ep(const zb_desc_t *d)
{
    if (!d) return false;
    if (d->multi) return true;
    // Only the exposes decide, as in homed: a record with a scalar endpointId publishes unsuffixed keys even when its
    // properties sit on several endpoints (EFEKTA Egony_Flower: temperature ep 1, moisture ep 2, illuminance ep 3).
    // The state handlers use the same rule for a device with a description (issue #44).
    uint8_t first = 0;
    for (uint16_t i = 0; i < zb_desc_n(d, ZB_EXP); i++)
    {
        uint8_t ep = zb_desc_ref(d, ZB_EXP, i).ep;
        if (!first) first = ep;
        else if (ep != first) return true;
    }
    return false;
}

char *zb_fmt_key(char *out, size_t outlen, const char *name, uint8_t ep, bool multi)
{
    if (!out || !outlen) return out;
    if (multi) snprintf(out, outlen, "%s_%u", name ? name : "", (unsigned)ep);
    else snprintf(out, outlen, "%s", name ? name : "");
    return out;
}

int zb_fmt_unknown(const zb_desc_t *d, int kind, zb_lib_known_fn known, void *ctx, char *out, size_t outlen)
{
    if (out && outlen) out[0] = 0;
    if (!d || !known || kind < 0 || kind > 2) return 0;
    uint16_t n = zb_desc_n(d, kind);
    int count = 0, used = 0;
    for (uint16_t i = 0; i < n; i++)
    {
        const char *name = zb_desc_ref(d, kind, i).name;
        bool dup = false;
        for (uint16_t j = 0; j < i && !dup; j++) dup = zb_desc_ref(d, kind, j).name == name; // each string once
        if (dup || known(ctx, kind, name)) continue;
        int w = -1;
        if (out && outlen && used + 1 < (int)outlen)
        {
            w = snprintf(out + used, outlen - (size_t)used, "%s%s", used ? "," : "", name);
            if (w > 0) used += w;
        }
        if (w >= 0 || !out || !outlen) count++;
    }
    return count;
}

uint32_t zb_fmt_backoff_s(uint32_t fails)
{
    return fails <= 1 ? 60u : (fails == 2 ? 300u : 1800u);
}

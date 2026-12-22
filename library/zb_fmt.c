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
typedef struct { int schema; js_str_t m; bool has_m; } root_ctx_t;
static bool root_cb(void *ctx, const js_str_t *k, js_t *v)
{
    root_ctx_t *c = ctx;
    if (js_eq(k, "m", false) && js_peek(v) == '"') return (c->has_m = js_str(v, &c->m));
    if (js_eq(k, "s", false))
    {
        js_peek(v);
        for (const char *p = v->p; p < v->e && *p >= '0' && *p <= '9' && c->schema < 100000; p++) c->schema = c->schema * 10 + (*p - '0');
    }
    return js_skip(v);
}

int zb_fmt_root_find(const char *json, size_t len, uint32_t manuf_hash, int *schema, bool *found)
{
    js_t s = { json, json ? json + len : json };
    root_ctx_t c = { 0 };
    bool ok = json && len && js_members(&s, root_cb, &c);
    if (schema) *schema = ok ? c.schema : 0;
    if (found) *found = false;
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
static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

// 1-item pseudo array around one scalar (no allocation, never deleted)
static const cJSON *wrap1(const cJSON *item, cJSON *tmp)
{
    memset(tmp, 0, sizeof(*tmp));
    tmp->child = (cJSON *)item;
    return tmp;
}

// "e"/"p"/"a": [{"ep":1,"n":["a","b"]}, ...] or ["name", ...]. out == NULL: count only.
// Returns the number of valid (ep, name) pairs; pairs beyond ZB_LIB_MAX_REF set *trunc.
static int parse_refs(const cJSON *arr, uint8_t def_ep, zb_lib_ref_t *out, uint16_t *bad, bool *trunc)
{
    int total = 0;
    const cJSON *it = arr ? arr->child : NULL;         // a bare string counts as a 1-item list
    if (cJSON_IsString(arr)) it = arr;
    for (; it; it = it->next)
    {
        uint8_t ep = def_ep;
        const cJSON *names = it;
        if (cJSON_IsObject(it))
        {
            const cJSON *e = cJSON_GetObjectItemCaseSensitive(it, "ep");
            if (cJSON_IsNumber(e) && e->valuedouble >= 1 && e->valuedouble <= 254) ep = (uint8_t)e->valueint;
            else if (e && !cJSON_IsNull(e)) { if (bad) *bad |= 1; continue; }
            names = cJSON_GetObjectItemCaseSensitive(it, "n");
            if (!names) names = cJSON_GetObjectItemCaseSensitive(it, "x");   // §3.1: exposes use "x"
        }
        if (cJSON_IsString(names))
        {
            if (!names->valuestring || !names->valuestring[0] || strlen(names->valuestring) > ZB_LIB_NAME_MAX)
            {
                if (bad) *bad |= 1;
                continue;
            }
            if (total >= ZB_LIB_MAX_REF) { if (trunc) *trunc = true; total++; continue; }
            if (out)
            {
                out[total].ep = ep;
                copy_str(out[total].name, sizeof(out[total].name), names->valuestring);
            }
            total++;
            continue;
        }
        if (!cJSON_IsArray(names)) { if (bad) *bad |= 1; continue; }
        for (const cJSON *nm = names->child; nm; nm = nm->next)
        {
            if (!cJSON_IsString(nm) || !nm->valuestring || !nm->valuestring[0] || strlen(nm->valuestring) > ZB_LIB_NAME_MAX)
            {
                if (bad) *bad |= 1;
                continue;
            }
            if (total >= ZB_LIB_MAX_REF) { if (trunc) *trunc = true; total++; continue; }
            if (out)
            {
                out[total].ep = ep;
                copy_str(out[total].name, sizeof(out[total].name), nm->valuestring);
            }
            total++;
        }
    }
    return total > ZB_LIB_MAX_REF ? ZB_LIB_MAX_REF : total;
}

// "b": [{"ep":1,"c":[6,2820]}, {"ep":2,"c":6}, 6, ...]. Returns the number of valid entries.
static int parse_binds(const cJSON *arr, uint8_t def_ep, zb_lib_bind_t *out, uint16_t *bad, bool *trunc)
{
    int total = 0;
    cJSON tmp;
    const cJSON *it = arr ? arr->child : NULL;         // "b":6 counts as a 1-item list
    if (cJSON_IsNumber(arr)) it = arr;
    for (; it; it = it->next)
    {
        uint8_t ep = def_ep;
        const cJSON *cs = it;
        if (cJSON_IsObject(it))
        {
            const cJSON *e = cJSON_GetObjectItemCaseSensitive(it, "ep");
            if (cJSON_IsNumber(e) && e->valuedouble >= 1 && e->valuedouble <= 254) ep = (uint8_t)e->valueint;
            else if (e && !cJSON_IsNull(e)) { if (bad) *bad |= 8; continue; }
            cs = cJSON_GetObjectItemCaseSensitive(it, "c");
        }
        if (!cJSON_IsArray(cs))                        // single value instead of a list
        {
            if (cJSON_IsNumber(cs)) cs = wrap1(cs, &tmp);
            else { if (bad) *bad |= 8; continue; }
        }
        for (const cJSON *c = cs->child; c; c = c->next)
        {
            double v = cJSON_IsNumber(c) ? c->valuedouble : -1;
            if (v < 0 || v > 0xffff || v != (double)(uint16_t)v) { if (bad) *bad |= 8; continue; }
            if (total >= ZB_LIB_MAX_BIND) { if (trunc) *trunc = true; total++; continue; }
            if (out) { out[total].ep = ep; out[total].c = (uint16_t)v; }
            total++;
        }
    }
    return total > ZB_LIB_MAX_BIND ? ZB_LIB_MAX_BIND : total;
}

// "r": [{"ep":1,"c":2820,"a":1291,"t":33,"min":10,"max":300,"ch":5}, ...]
static int parse_reps(const cJSON *arr, uint8_t def_ep, zb_lib_rep_t *out, uint16_t *bad, bool *trunc)
{
    int total = 0, skipped = 0;
    for (const cJSON *it = arr ? arr->child : NULL; it; it = it->next)
    {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(it, "c"), *a = cJSON_GetObjectItemCaseSensitive(it, "a");
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(it, "t"), *mn = cJSON_GetObjectItemCaseSensitive(it, "min");
        const cJSON *mx = cJSON_GetObjectItemCaseSensitive(it, "max"), *ch = cJSON_GetObjectItemCaseSensitive(it, "ch");
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(it, "ep");
        uint8_t ep = def_ep;
        if (cJSON_IsNumber(e) && e->valuedouble >= 1 && e->valuedouble <= 254) ep = (uint8_t)e->valueint;
        else if (e && !cJSON_IsNull(e)) { if (bad) *bad |= 16; continue; }
        if (!cJSON_IsNumber(c) || !cJSON_IsNumber(a) || !cJSON_IsNumber(t) || c->valuedouble < 0 || c->valuedouble > 0xffff
            || a->valuedouble < 0 || a->valuedouble > 0xffff || t->valuedouble < 0 || t->valuedouble > 255)
        {
            if (bad) *bad |= 16;
            continue;
        }
        if (total + skipped >= ZB_LIB_MAX_REP) { if (trunc) *trunc = true; skipped++; continue; }
        if (out)
        {
            zb_lib_rep_t *r = &out[total++];
            r->ep = ep;
            r->c = (uint16_t)c->valuedouble;
            r->a = (uint16_t)a->valuedouble;
            r->t = (uint8_t)t->valuedouble;
            r->min = cJSON_IsNumber(mn) ? (uint16_t)mn->valueint : 0;
            r->max = cJSON_IsNumber(mx) ? (uint16_t)mx->valueint : 0xffff;
            r->ch = cJSON_IsNumber(ch) ? (int32_t)ch->valuedouble : 0;
        }
        else total++;
    }
    return total > ZB_LIB_MAX_REP ? ZB_LIB_MAX_REP : total;
}

// "q": [{"ep":1,"c":6,"a":0}, ...] (homed polls)
static int parse_polls(const cJSON *arr, uint8_t def_ep, zb_lib_poll_t *out, uint16_t *bad, bool *trunc)
{
    int total = 0, skipped = 0;
    for (const cJSON *it = arr ? arr->child : NULL; it; it = it->next)
    {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(it, "c"), *a = cJSON_GetObjectItemCaseSensitive(it, "a");
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(it, "ep");
        uint8_t ep = def_ep;
        if (cJSON_IsNumber(e) && e->valuedouble >= 1 && e->valuedouble <= 254) ep = (uint8_t)e->valueint;
        else if (e && !cJSON_IsNull(e)) { if (bad) *bad |= 32; continue; }
        if (!cJSON_IsNumber(c) || !cJSON_IsNumber(a) || c->valuedouble < 0 || c->valuedouble > 0xffff || a->valuedouble < 0 || a->valuedouble > 0xffff)
        {
            if (bad) *bad |= 32;
            continue;
        }
        if (total + skipped >= ZB_LIB_MAX_POLL) { if (trunc) *trunc = true; skipped++; continue; }
        if (out)
        {
            zb_lib_poll_t *q = &out[total];
            q->ep = ep;
            q->c = (uint16_t)c->valuedouble;
            q->a = (uint16_t)a->valuedouble;
        }
        total++;
    }
    return total > ZB_LIB_MAX_POLL ? ZB_LIB_MAX_POLL : total;
}

zb_desc_t *zb_fmt_desc_parse(const char *json, size_t len, const char *manuf, const char *model, int *err_)
{
    if (err_) *err_ = ZB_FMT_E_JSON;
    if (!json || !len) return NULL;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return NULL;
    if (cJSON_GetObjectItemCaseSensitive(root, "s")) // per-model file of the dropped layout (old cache): not a description
    {
        cJSON_Delete(root);
        if (err_) *err_ = ZB_FMT_E_SCHEMA;
        return NULL;
    }
    const char *em = manuf ? manuf : "", *en = model ? model : "";
    if (!em[0] && !en[0]) { cJSON_Delete(root); if (err_) *err_ = ZB_FMT_E_ARG; return NULL; } // matches everything: not allowed
    const cJSON *e = cJSON_GetObjectItemCaseSensitive(root, "e"), *p = cJSON_GetObjectItemCaseSensitive(root, "p");
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(root, "a"), *b = cJSON_GetObjectItemCaseSensitive(root, "b");
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(root, "r"), *q = cJSON_GetObjectItemCaseSensitive(root, "q");
    int ne = parse_refs(e, 1, NULL, NULL, NULL), np = parse_refs(p, 1, NULL, NULL, NULL), na = parse_refs(a, 1, NULL, NULL, NULL);
    int nb = parse_binds(b, 1, NULL, NULL, NULL), nr = parse_reps(r, 1, NULL, NULL, NULL), nq = parse_polls(q, 1, NULL, NULL, NULL);
    size_t size = sizeof(zb_desc_t) + (size_t)(ne + np + na) * sizeof(zb_lib_ref_t) + (size_t)nb * sizeof(zb_lib_bind_t)
                + (size_t)nr * sizeof(zb_lib_rep_t) + (size_t)nq * sizeof(zb_lib_poll_t);
    zb_desc_t *d = zb_fmt_alloc(size);
    if (!d) { cJSON_Delete(root); if (err_) *err_ = ZB_FMT_E_NOMEM; return NULL; }
    memset(d, 0, size);
    d->refs = 1;
    copy_str(d->manuf, sizeof(d->manuf), em);
    copy_str(d->model, sizeof(d->model), en);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "v"), *tx = cJSON_GetObjectItemCaseSensitive(root, "d");
    const cJSON *mu = cJSON_GetObjectItemCaseSensitive(root, "multi");
    copy_str(d->vendor, sizeof(d->vendor), cJSON_IsString(v) ? v->valuestring : "");
    copy_str(d->text, sizeof(d->text), cJSON_IsString(tx) ? tx->valuestring : "");
    d->multi = cJSON_IsNumber(mu) && mu->valueint != 0;
    d->hash = zb_lib_hash(em, en);
    char *ptr = (char *)(d + 1);
    d->exp = (zb_lib_ref_t *)ptr; ptr += (size_t)ne * sizeof(zb_lib_ref_t);
    d->prop = (zb_lib_ref_t *)ptr; ptr += (size_t)np * sizeof(zb_lib_ref_t);
    d->act = (zb_lib_ref_t *)ptr; ptr += (size_t)na * sizeof(zb_lib_ref_t);
    d->bind = (zb_lib_bind_t *)ptr; ptr += (size_t)nb * sizeof(zb_lib_bind_t);
    d->rep = (zb_lib_rep_t *)ptr; ptr += (size_t)nr * sizeof(zb_lib_rep_t);
    d->poll = (zb_lib_poll_t *)ptr;
    bool t1 = false;
    uint16_t bad = 0;
    d->n_exp = (uint16_t)parse_refs(e, 1, d->exp, &bad, &t1);  d->trunc |= t1 ? 1 : 0;
    t1 = false; d->n_prop = (uint16_t)parse_refs(p, 1, d->prop, &bad, &t1); d->trunc |= t1 ? 2 : 0;
    t1 = false; d->n_act = (uint16_t)parse_refs(a, 1, d->act, &bad, &t1);  d->trunc |= t1 ? 4 : 0;
    t1 = false; d->n_bind = (uint16_t)parse_binds(b, 1, d->bind, &bad, &t1); d->trunc |= t1 ? 8 : 0;
    t1 = false; d->n_rep = (uint16_t)parse_reps(r, 1, d->rep, &bad, &t1);  d->trunc |= t1 ? 16 : 0;
    t1 = false; d->n_poll = (uint16_t)parse_polls(q, 1, d->poll, &bad, &t1); d->trunc |= t1 ? 32 : 0;
    d->bad = bad;
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, "o");
    if (cJSON_IsObject(o)) d->options = cJSON_DetachItemFromObjectCaseSensitive(root, "o");
    cJSON_Delete(root);
    if (err_) *err_ = ZB_FMT_OK;
    return d;
}

void zb_fmt_desc_free(zb_desc_t *d)
{
    if (!d) return;
    if (d->refs > 1) { d->refs--; return; }
    if (d->options) cJSON_Delete(d->options);
    zb_fmt_free(d);
}

const zb_lib_ref_t *zb_fmt_ref_find(const zb_lib_ref_t *list, uint16_t n, uint8_t ep, const char *name)
{
    if (!list || !name) return NULL;
    for (uint16_t i = 0; i < n; i++)
        if (list[i].ep == ep && strcmp(list[i].name, name) == 0) return &list[i];
    return NULL;
}

bool zb_fmt_multi_ep(const zb_desc_t *d)
{
    if (!d) return false;
    if (d->multi) return true;
    uint8_t first = 0;
    for (uint16_t i = 0; i < d->n_exp + d->n_prop + d->n_act; i++)
    {
        const zb_lib_ref_t *x = i < d->n_exp ? &d->exp[i] : (i < d->n_exp + d->n_prop ? &d->prop[i - d->n_exp] : &d->act[i - d->n_exp - d->n_prop]);
        if (!first) first = x->ep;
        else if (x->ep != first) return true;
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
    const zb_lib_ref_t *list = kind == 0 ? d->exp : (kind == 1 ? d->prop : d->act);
    uint16_t n = kind == 0 ? d->n_exp : (kind == 1 ? d->n_prop : d->n_act);
    int count = 0, used = 0;
    for (uint16_t i = 0; i < n; i++)
    {
        bool dup = false;
        for (uint16_t j = 0; j < i && !dup; j++) dup = strcmp(list[j].name, list[i].name) == 0;
        if (dup || known(ctx, kind, list[i].name)) continue;
        int w = -1;
        if (out && outlen && used + 1 < (int)outlen)
        {
            w = snprintf(out + used, outlen - (size_t)used, "%s%s", used ? "," : "", list[i].name);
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

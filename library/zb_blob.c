// Binary device description "XZD1": the only form of a description in RAM (docs/ZIGBEE_LIBRARY.md "Binary format").
// One block, little endian, no pointers:
//   header 36 B: magic, hash of the source text, string count, string section size, vendor, text (string ids),
//                counts of exposes/properties/actions/bindings/reportings/polls/options, flags, CRC32 of the rest
//   option index: (key string id u16, value offset u16) * options
//   strings: offset u16 * count, then the strings with NUL; each string once
//   lists: refs (ep u8, string id u16), bindings (ep, cluster), reportings (14 B), polls (ep, cluster, attribute)
//   values: tagged; equal values are stored once and referenced backwards
// zb_blob_open() walks everything once, so the accessors below need no checks.
// tools/xzd.py is the same encoder for the library build; both give the same bytes (host_test/run_blob.sh).
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_lib.h"

#define HDR 36
#define MAX_DEPTH 12     // nested containers; the library has 4
#define MAX_NODES 40000u // values after expanding the references (the largest description has about 3000)
enum { T_NULL, T_TRUE, T_FALSE, T_INT, T_DOUBLE, T_STR, T_ARR, T_OBJ, T_REF };

static uint32_t u16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }

#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n) { return esp_rom_crc32_le(c, p, (uint32_t)n); }
#else
static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n)
{
    for (c = ~c; n--;)
    {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
#endif

// ---------------------------------------------------------------- sections
static const uint8_t *sec_opt(const zb_desc_t *d) { return d->blob + HDR; }
static const uint8_t *sec_str(const zb_desc_t *d) { return sec_opt(d) + 4u * d->n_opt; }
static const uint8_t *sec_refs(const zb_desc_t *d) { return sec_str(d) + u16(d->blob + 10); }
static const uint8_t *sec_bind(const zb_desc_t *d) { return sec_refs(d) + 3u * ((uint32_t)d->n_exp + d->n_prop + d->n_act); }
static const uint8_t *sec_rep(const zb_desc_t *d) { return sec_bind(d) + 3u * d->n_bind; }
static const uint8_t *sec_poll(const zb_desc_t *d) { return sec_rep(d) + 14u * d->n_rep; }
static const uint8_t *sec_val(const zb_desc_t *d) { return sec_poll(d) + 5u * d->n_poll; }
static const char *str_at(const zb_desc_t *d, uint32_t id)
{
    const uint8_t *s = sec_str(d);
    return (const char *)s + 2u * u16(d->blob + 8) + u16(s + 2u * id);
}
static uint32_t vint(const uint8_t **p)
{
    uint32_t v = 0;
    int s = 0;
    uint8_t c;
    do { c = *(*p)++; v |= (uint32_t)(c & 127) << s; s += 7; } while (c & 128);
    return v;
}

// ---------------------------------------------------------------- open: every offset and id is checked here
typedef struct { const uint8_t *base, *end; uint32_t nstr, nodes; } chk_t;
static bool chk_vint(chk_t *c, const uint8_t **p, uint32_t *v)
{
    *v = 0;
    for (int s = 0; s < 35; s += 7)
    {
        if (*p >= c->end) return false;
        uint8_t b = *(*p)++;
        if (s == 28 && b > 15) return false;
        *v |= (uint32_t)(b & 127) << s;
        if (!(b & 128)) return true;
    }
    return false;
}
static bool chk_val(chk_t *c, const uint8_t **p, int depth)
{
    const uint8_t *at = *p;
    uint32_t n, id;
    if (at >= c->end || depth > MAX_DEPTH || ++c->nodes > MAX_NODES) return false;
    int t = *(*p)++;
    switch (t)
    {
    case T_NULL: case T_TRUE: case T_FALSE: return true;
    case T_INT: return chk_vint(c, p, &n);
    case T_DOUBLE:
        if (c->end - *p < 8) return false;
        *p += 8;
        return true;
    case T_STR: return chk_vint(c, p, &id) && id < c->nstr;
    case T_ARR: case T_OBJ:
        if (!chk_vint(c, p, &n)) return false;
        while (n--)
            if ((t == T_OBJ && (!chk_vint(c, p, &id) || id >= c->nstr)) || !chk_val(c, p, depth + 1)) return false;
        return true;
    case T_REF:
    {
        if (c->end - *p < 2) return false;
        const uint8_t *q = c->base + u16(*p);
        *p += 2;
        return q < at && *q != T_REF && chk_val(c, &q, depth); // backwards only: no loops
    }
    }
    return false;
}

static bool open_check(zb_desc_t *d)
{
    const uint8_t *b = d->blob;
    uint32_t len = d->blob_len;
    if (len < HDR || memcmp(b, "XZD1", 4) || crc32(crc32(0, b, HDR - 4), b + HDR, len - HDR) != u32(b + 32)) return false;
    uint32_t nstr = u16(b + 8), slen = u16(b + 10), v = u16(b + 12), t = u16(b + 14);
    d->n_exp = (uint16_t)u16(b + 16);
    d->n_prop = (uint16_t)u16(b + 18);
    d->n_act = (uint16_t)u16(b + 20);
    d->n_bind = (uint16_t)u16(b + 22);
    d->n_rep = (uint16_t)u16(b + 24);
    d->n_poll = (uint16_t)u16(b + 26);
    d->n_opt = (uint16_t)u16(b + 28);
    d->multi = u16(b + 30) & 1;
    uint32_t refs = (uint32_t)d->n_exp + d->n_prop + d->n_act;
    uint32_t fixed = HDR + 4u * d->n_opt + slen + 3u * (refs + d->n_bind) + 14u * d->n_rep + 5u * d->n_poll;
    if (fixed > len || slen <= 2 * nstr || v >= nstr || t >= nstr) return false;
    const uint8_t *s = sec_str(d);
    if (s[slen - 1]) return false; // the last string ends inside the section, so all do
    for (uint32_t i = 0; i < nstr; i++)
        if (2 * nstr + u16(s + 2 * i) >= slen) return false;
    for (uint32_t i = 0; i < refs; i++)
        if (u16(sec_refs(d) + 3 * i + 1) >= nstr) return false;
    chk_t c = { sec_val(d), b + len, nstr, 0 };
    for (uint32_t i = 0; i < d->n_opt; i++)
    {
        const uint8_t *q = c.base + u16(sec_opt(d) + 4 * i + 2);
        if (u16(sec_opt(d) + 4 * i) >= nstr || q >= c.end || *q == T_REF || !chk_val(&c, &q, 0)) return false;
    }
    d->vendor = str_at(d, v);
    d->text = str_at(d, t);
    return true;
}

zb_desc_t *zb_blob_open(void *blob, size_t len, const uint32_t *src, const char *manuf, const char *model, int *err)
{
    if (!manuf) manuf = "";
    if (!model) model = "";
    size_t ml = strnlen(manuf, ZB_LIB_MANUF_MAX), nl = strnlen(model, ZB_LIB_MODEL_MAX);
    int e = !blob || (!ml && !nl) ? ZB_FMT_E_ARG : ZB_FMT_OK;
    zb_desc_t *d = e ? NULL : zb_fmt_alloc(sizeof(*d) + ml + nl + 2);
    if (!d && !e) e = ZB_FMT_E_NOMEM;
    if (d)
    {
        memset(d, 0, sizeof(*d));
        d->blob = blob;
        d->blob_len = (uint32_t)len;
        if (len > 0x40000 || !open_check(d) || (src && u32(d->blob + 4) != *src))
        {
            zb_fmt_free(d);
            d = NULL;
            e = ZB_FMT_E_FORMAT;
        }
    }
    if (d)
    {
        char *n = (char *)(d + 1);
        memcpy(n, manuf, ml);
        n[ml] = 0;
        d->manuf = n;
        memcpy(n += ml + 1, model, nl);
        n[nl] = 0;
        d->model = n;
        d->refs = 1;
        d->hash = zb_lib_hash(d->manuf, d->model);
    }
    else zb_fmt_free(blob);
    if (err) *err = e;
    return d;
}

void zb_fmt_desc_free(zb_desc_t *d)
{
    if (!d) return;
    if (d->refs > 1) { d->refs--; return; }
    zb_fmt_free((void *)d->blob);
    zb_fmt_free(d);
}

// ---------------------------------------------------------------- lists
uint32_t zb_desc_crc(const zb_desc_t *d) { return u32(d->blob + 32); }
uint16_t zb_desc_n(const zb_desc_t *d, int kind) { return !d ? 0 : kind == ZB_EXP ? d->n_exp : kind == ZB_PROP ? d->n_prop : d->n_act; }
zb_lib_ref_t zb_desc_ref(const zb_desc_t *d, int kind, uint16_t i)
{
    const uint8_t *p = sec_refs(d) + 3u * ((kind > ZB_EXP ? d->n_exp : 0u) + (kind > ZB_PROP ? d->n_prop : 0u) + i);
    return (zb_lib_ref_t){ p[0], str_at(d, u16(p + 1)) };
}
bool zb_desc_has(const zb_desc_t *d, int kind, uint8_t ep, const char *name)
{
    for (uint16_t i = 0; name && i < zb_desc_n(d, kind); i++)
    {
        zb_lib_ref_t r = zb_desc_ref(d, kind, i);
        if (r.ep == ep && !strcmp(r.name, name)) return true;
    }
    return false;
}
zb_lib_bind_t zb_desc_bind(const zb_desc_t *d, uint16_t i)
{
    const uint8_t *p = sec_bind(d) + 3u * i;
    return (zb_lib_bind_t){ p[0], (uint16_t)u16(p + 1) };
}
zb_lib_rep_t zb_desc_rep(const zb_desc_t *d, uint16_t i)
{
    const uint8_t *p = sec_rep(d) + 14u * i;
    return (zb_lib_rep_t){ .ep = p[0], .c = (uint16_t)u16(p + 1), .a = (uint16_t)u16(p + 3), .t = p[5], .min = (uint16_t)u16(p + 6),
                           .max = (uint16_t)u16(p + 8), .ch = (int32_t)u32(p + 10) };
}
zb_lib_poll_t zb_desc_poll(const zb_desc_t *d, uint16_t i)
{
    const uint8_t *p = sec_poll(d) + 5u * i;
    return (zb_lib_poll_t){ p[0], (uint16_t)u16(p + 1), (uint16_t)u16(p + 3) };
}

// ---------------------------------------------------------------- option values
static zb_val_t val(const zb_desc_t *d, const uint8_t *p)
{
    if (*p == T_REF) p = sec_val(d) + u16(p + 1);
    return (zb_val_t){ d, p };
}
static void skip(const uint8_t **p) // one member: a scalar, an empty container or a reference (encoder: at most 3 bytes inline)
{
    uint32_t n;
    int t = *(*p)++;
    switch (t)
    {
    case T_INT: case T_STR: vint(p); break;
    case T_DOUBLE: *p += 8; break;
    case T_REF: *p += 2; break;
    case T_ARR: case T_OBJ:
        for (n = vint(p); n--;)
        {
            if (t == T_OBJ) vint(p);
            skip(p);
        }
        break;
    default: break;
    }
}
const char *zb_desc_opt_at(const zb_desc_t *d, uint16_t i, zb_val_t *v)
{
    if (!d || i >= d->n_opt) return NULL;
    const uint8_t *p = sec_opt(d) + 4u * i;
    if (v) *v = val(d, sec_val(d) + u16(p + 2));
    return str_at(d, u16(p));
}
bool zb_desc_opt(const zb_desc_t *d, const char *key, zb_val_t *v)
{
    for (uint16_t i = 0; d && key && i < d->n_opt; i++)
        if (!strcmp(str_at(d, u16(sec_opt(d) + 4u * i)), key))
        {
            zb_desc_opt_at(d, i, v);
            return true;
        }
    return false;
}
int zb_val_type(const zb_val_t *v)
{
    static const int types[] = { cJSON_NULL, cJSON_True, cJSON_False, cJSON_Number, cJSON_Number, cJSON_String, cJSON_Array, cJSON_Object };
    return types[*v->p];
}
int zb_val_count(const zb_val_t *v)
{
    const uint8_t *p = v->p + 1;
    return *v->p == T_ARR || *v->p == T_OBJ ? (int)vint(&p) : 0;
}
bool zb_val_at(const zb_val_t *v, int i, zb_val_t *out, const char **key)
{
    const uint8_t *p = v->p + 1;
    bool obj = *v->p == T_OBJ;
    if (i < 0 || i >= zb_val_count(v)) return false;
    for (vint(&p);; i--)
    {
        uint32_t id = obj ? vint(&p) : 0;
        if (!i)
        {
            if (key) *key = obj ? str_at(v->d, id) : NULL;
            *out = val(v->d, p);
            return true;
        }
        skip(&p);
    }
}
bool zb_val_get(const zb_val_t *v, const char *key, zb_val_t *out)
{
    const uint8_t *p = v->p + 1;
    if (*v->p != T_OBJ) return false;
    for (uint32_t n = vint(&p); n--; skip(&p))
        if (!strcmp(str_at(v->d, vint(&p)), key))
        {
            *out = val(v->d, p);
            return true;
        }
    return false;
}
const char *zb_val_str(const zb_val_t *v)
{
    const uint8_t *p = v->p + 1;
    return *v->p == T_STR ? str_at(v->d, vint(&p)) : NULL;
}
double zb_val_number(const zb_val_t *v)
{
    const uint8_t *p = v->p + 1;
    double x = 0;
    if (*v->p == T_DOUBLE) memcpy(&x, p, 8);
    else if (*v->p == T_INT)
    {
        uint32_t z = vint(&p);
        x = (int32_t)(z >> 1 ^ (0u - (z & 1)));
    }
    return x;
}

cJSON *zb_val_json(const zb_val_t *v)
{
    int t = zb_val_type(v);
    switch (t)
    {
    case cJSON_NULL: return cJSON_CreateNull();
    case cJSON_True: case cJSON_False: return cJSON_CreateBool(t == cJSON_True);
    case cJSON_Number: return cJSON_CreateNumber(zb_val_number(v));
    case cJSON_String: return cJSON_CreateStringReference(zb_val_str(v)); // cJSON_Duplicate() copies it
    }
    cJSON *o = t == cJSON_Array ? cJSON_CreateArray() : cJSON_CreateObject();
    zb_val_t m;
    const uint8_t *p = v->p + 1;
    for (uint32_t n = vint(&p); o && n--; skip(&p))
    {
        const char *k = t == cJSON_Object ? str_at(v->d, vint(&p)) : NULL;
        m = val(v->d, p);
        cJSON *j = zb_val_json(&m);
        if (!j || !(k ? cJSON_AddItemToObject(o, k, j) : cJSON_AddItemToArray(o, j)))
        {
            cJSON_Delete(j);
            cJSON_Delete(o);
            return NULL;
        }
    }
    return o;
}

// ---------------------------------------------------------------- JSON text without a tree
void zb_out(zb_out_t *o, const char *s, size_t n)
{
    while (o->buf && n && !o->fail)
    {
        size_t k = o->cap - o->len < n ? o->cap - o->len : n;
        memcpy(o->buf + o->len, s, k);
        o->len += k;
        o->total += k;
        s += k;
        n -= k;
        if (o->len == o->cap && (!o->flush || !o->flush(o))) o->fail = n || o->flush; // no flush: exactly full is fine
    }
    o->total += n;
}
void zb_out_raw(zb_out_t *o, const char *s) { zb_out(o, s, strlen(s)); }
void zb_out_str(zb_out_t *o, const char *s) // quoted and escaped as cJSON prints it
{
    static const char from[] = "\"\\\b\f\n\r\t", to[] = "\"\\bfnrt";
    zb_out(o, "\"", 1);
    for (const char *a = s;; s++)
    {
        if ((unsigned char)*s >= 32 && *s != '"' && *s != '\\') continue;
        zb_out(o, a, (size_t)(s - a));
        a = s + 1;
        if (!*s) break;
        const char *f = strchr(from, *s);
        char e[8];
        int n = f ? snprintf(e, sizeof(e), "\\%c", to[f - from]) : snprintf(e, sizeof(e), "\\u%04x", (unsigned char)*s);
        zb_out(o, e, (size_t)n);
    }
    zb_out(o, "\"", 1);
}
void zb_val_print(zb_out_t *o, const zb_val_t *v)
{
    int t = zb_val_type(v);
    if (t == cJSON_NULL) zb_out_raw(o, "null");
    else if (t == cJSON_True) zb_out_raw(o, "true");
    else if (t == cJSON_False) zb_out_raw(o, "false");
    else if (t == cJSON_String) zb_out_str(o, zb_val_str(v));
    else if (t == cJSON_Number)
    {
        char b[32];
        double x = zb_val_number(v);
        int n = *v->p == T_INT || x == 0 ? snprintf(b, sizeof(b), "%d", (int)x) : snprintf(b, sizeof(b), "%1.15g", x); // -0.0 as cJSON: 0
        if (*v->p == T_DOUBLE && fabs(strtod(b, NULL) - x) > fabs(x) * DBL_EPSILON) n = snprintf(b, sizeof(b), "%1.17g", x);
        zb_out(o, b, (size_t)n);
    }
    else
    {
        const uint8_t *p = v->p + 1;
        zb_out(o, t == cJSON_Array ? "[" : "{", 1);
        for (uint32_t n = vint(&p), i = 0; i < n; i++, skip(&p))
        {
            if (i) zb_out(o, ",", 1);
            if (t == cJSON_Object)
            {
                zb_out_str(o, str_at(v->d, vint(&p)));
                zb_out(o, ":", 1);
            }
            zb_val_t m = val(v->d, p);
            zb_val_print(o, &m);
        }
        zb_out(o, t == cJSON_Array ? "]" : "}", 1);
    }
}

// ---------------------------------------------------------------- encoder (JSON description -> blob)
typedef struct { uint8_t *p; uint32_t n, cap; } wb_t;
typedef struct { wb_t str, off, val, node; uint16_t n[7], bad; bool nomem, big; } enc_t; // node: (offset, size) u32 of every stored value

static void wb_add(enc_t *e, wb_t *w, const void *p, uint32_t n)
{
    if (e->nomem || !n) return;
    if (w->n + n > w->cap)
    {
        uint32_t cap = w->n + n + (w->cap / 2 > 64 ? w->cap / 2 : 64);
        uint8_t *q = zb_fmt_alloc(cap);
        if (!q) { e->nomem = true; return; }
        if (w->n) memcpy(q, w->p, w->n);
        zb_fmt_free(w->p);
        w->p = q;
        w->cap = cap;
    }
    memcpy(w->p + w->n, p, n);
    w->n += n;
}
static void w8(enc_t *e, wb_t *w, uint32_t v) { uint8_t b = (uint8_t)v; wb_add(e, w, &b, 1); }
static void w16(enc_t *e, wb_t *w, uint32_t v) { w8(e, w, v); w8(e, w, v >> 8); }
static void w32(enc_t *e, wb_t *w, uint32_t v) { w16(e, w, v); w16(e, w, v >> 16); }
static void wv(enc_t *e, wb_t *w, uint32_t v) { for (; v > 127; v >>= 7) w8(e, w, v | 128); w8(e, w, v); }

static uint32_t sid(enc_t *e, const char *s)
{
    uint32_t n = e->off.n / 2;
    if (e->nomem) return 0;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp((const char *)e->str.p + u16(e->off.p + 2 * i), s)) return i;
    if (e->str.n > 0xffff || n >= 0xffff) { e->big = true; return 0; }
    w16(e, &e->off, e->str.n);
    wb_add(e, &e->str, s, (uint32_t)strlen(s) + 1);
    return n;
}
static uint32_t put_node(enc_t *e, const wb_t *w) // offset of the value, equal values once
{
    if (e->nomem) return 0;
    for (uint32_t i = 0; i < e->node.n; i += 8)
        if (u32(e->node.p + i + 4) == w->n && !memcmp(e->val.p + u32(e->node.p + i), w->p, w->n)) return u32(e->node.p + i);
    uint32_t at = e->val.n;
    if (at > 0xffff) { e->big = true; return 0; }
    w32(e, &e->node, at);
    w32(e, &e->node, w->n);
    wb_add(e, &e->val, w->p, w->n);
    return at;
}
static void enc_val(enc_t *e, const cJSON *v, wb_t *w, int depth)
{
    if (depth > MAX_DEPTH) { e->big = true; return; }
    if (cJSON_IsTrue(v)) w8(e, w, T_TRUE);
    else if (cJSON_IsFalse(v)) w8(e, w, T_FALSE);
    else if (cJSON_IsNumber(v))
    {
        double x = v->valuedouble;
        uint8_t b[8];
        memcpy(b, &x, 8);
        if (x >= -2147483648.0 && x <= 2147483647.0 && x == (int32_t)x && !(x == 0 && b[7])) // -0.0 stays a double
        {
            int32_t i = (int32_t)x;
            w8(e, w, T_INT);
            wv(e, w, (uint32_t)i << 1 ^ (i < 0 ? 0xffffffffu : 0));
        }
        else { w8(e, w, T_DOUBLE); wb_add(e, w, b, 8); }
    }
    else if (cJSON_IsString(v)) { w8(e, w, T_STR); wv(e, w, sid(e, v->valuestring)); }
    else if (cJSON_IsArray(v) || cJSON_IsObject(v))
    {
        bool obj = cJSON_IsObject(v);
        w8(e, w, obj ? T_OBJ : T_ARR);
        wv(e, w, (uint32_t)cJSON_GetArraySize(v));
        for (const cJSON *it = v->child; it && !e->nomem && !e->big; it = it->next)
        {
            wb_t c = { 0 };
            if (obj) wv(e, w, sid(e, it->string ? it->string : ""));
            enc_val(e, it, &c, depth + 1);
            if (c.n <= 3) wb_add(e, w, c.p, c.n);
            else { w8(e, w, T_REF); w16(e, w, put_node(e, &c)); }
            zb_fmt_free(c.p);
        }
    }
    else w8(e, w, T_NULL);
}

static bool u16_of(const cJSON *v, uint16_t *out) // integer 0..65535
{
    if (!cJSON_IsNumber(v) || v->valuedouble < 0 || v->valuedouble > 0xffff || v->valuedouble != (uint16_t)v->valuedouble) return false;
    *out = (uint16_t)v->valuedouble;
    return true;
}
// endpoint of a list item: "ep" 1..254, absent or null = 1; false = bad
static bool ep_of(const cJSON *it, uint8_t *ep)
{
    const cJSON *e = cJSON_GetObjectItemCaseSensitive(it, "ep");
    *ep = 1;
    if (cJSON_IsNumber(e) && e->valuedouble >= 1 && e->valuedouble <= 254) *ep = (uint8_t)e->valueint;
    else if (e && !cJSON_IsNull(e)) return false;
    return true;
}
static void enc_ref(enc_t *e, wb_t *w, int kind, uint8_t ep, const cJSON *nm)
{
    if (!cJSON_IsString(nm) || !nm->valuestring[0] || strlen(nm->valuestring) > ZB_LIB_NAME_MAX) { e->bad |= (uint16_t)(1 << kind); return; }
    if (e->n[kind] == 0xffff) { e->big = true; return; }
    w8(e, w, ep);
    w16(e, w, sid(e, nm->valuestring));
    e->n[kind]++;
}
// "e"/"p"/"a": [{"ep":1,"n":["a","b"]}, ...] ("x" in "e"), ["name", ...] or "name"
static void enc_refs(enc_t *e, wb_t *w, int kind, const cJSON *arr)
{
    for (const cJSON *it = cJSON_IsString(arr) ? arr : arr ? arr->child : NULL; it; it = it->next)
    {
        uint8_t ep = 1;
        const cJSON *names = it;
        if (cJSON_IsObject(it))
        {
            if (!ep_of(it, &ep)) { e->bad |= (uint16_t)(1 << kind); continue; }
            names = cJSON_GetObjectItemCaseSensitive(it, "n");
            if (!names) names = cJSON_GetObjectItemCaseSensitive(it, "x");
        }
        if (!cJSON_IsArray(names)) enc_ref(e, w, kind, ep, names);
        else for (const cJSON *nm = names->child; nm; nm = nm->next) enc_ref(e, w, kind, ep, nm);
        if (it == arr) break;
    }
}
static void enc_bind(enc_t *e, wb_t *w, uint8_t ep, const cJSON *c)
{
    uint16_t v;
    if (!u16_of(c, &v)) { e->bad |= 8; return; }
    w8(e, w, ep);
    w16(e, w, v);
    e->n[3]++;
}
// "b": [{"ep":1,"c":[6,2820]}, {"ep":2,"c":6}, 6, ...] or 6
static void enc_binds(enc_t *e, wb_t *w, const cJSON *arr)
{
    for (const cJSON *it = cJSON_IsNumber(arr) ? arr : arr ? arr->child : NULL; it; it = it->next)
    {
        uint8_t ep = 1;
        const cJSON *cs = it;
        if (cJSON_IsObject(it))
        {
            if (!ep_of(it, &ep)) { e->bad |= 8; continue; }
            cs = cJSON_GetObjectItemCaseSensitive(it, "c");
        }
        if (!cJSON_IsArray(cs)) enc_bind(e, w, ep, cs);
        else for (const cJSON *c = cs->child; c; c = c->next) enc_bind(e, w, ep, c);
        if (it == arr) break;
    }
}
// "r": [{"ep":1,"c":2820,"a":1291,"t":33,"min":10,"max":300,"ch":5}, ...]
static void enc_reps(enc_t *e, wb_t *w, const cJSON *arr)
{
    for (const cJSON *it = arr ? arr->child : NULL; it; it = it->next)
    {
        const cJSON *mn = cJSON_GetObjectItemCaseSensitive(it, "min"), *mx = cJSON_GetObjectItemCaseSensitive(it, "max");
        const cJSON *ch = cJSON_GetObjectItemCaseSensitive(it, "ch");
        uint8_t ep;
        uint16_t c, a, t;
        if (!ep_of(it, &ep) || !u16_of(cJSON_GetObjectItemCaseSensitive(it, "c"), &c) || !u16_of(cJSON_GetObjectItemCaseSensitive(it, "a"), &a) ||
            !u16_of(cJSON_GetObjectItemCaseSensitive(it, "t"), &t) || t > 255) { e->bad |= 16; continue; }
        w8(e, w, ep);
        w16(e, w, c);
        w16(e, w, a);
        w8(e, w, t);
        w16(e, w, cJSON_IsNumber(mn) ? (uint32_t)mn->valueint : 0);
        w16(e, w, cJSON_IsNumber(mx) ? (uint32_t)mx->valueint : 0xffff);
        w32(e, w, cJSON_IsNumber(ch) ? (uint32_t)ch->valueint : 0);
        e->n[4]++;
    }
}
// "q": [{"ep":1,"c":6,"a":0}, ...] (homed polls)
static void enc_polls(enc_t *e, wb_t *w, const cJSON *arr)
{
    for (const cJSON *it = arr ? arr->child : NULL; it; it = it->next)
    {
        uint8_t ep;
        uint16_t c, a;
        if (!ep_of(it, &ep) || !u16_of(cJSON_GetObjectItemCaseSensitive(it, "c"), &c) || !u16_of(cJSON_GetObjectItemCaseSensitive(it, "a"), &a)) { e->bad |= 32; continue; }
        w8(e, w, ep);
        w16(e, w, c);
        w16(e, w, a);
        e->n[5]++;
    }
}

uint8_t *zb_blob_encode(const cJSON *root, uint32_t src, size_t *len, uint16_t *bad, int *err)
{
    enc_t e = { 0 };
    wb_t l = { 0 }, ix = { 0 }, out = { 0 };
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "v"), *t = cJSON_GetObjectItemCaseSensitive(root, "d");
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, "o"), *mu = cJSON_GetObjectItemCaseSensitive(root, "multi");
    uint32_t vid = sid(&e, cJSON_IsString(v) ? v->valuestring : ""), tid = sid(&e, cJSON_IsString(t) ? t->valuestring : "");
    enc_refs(&e, &l, ZB_EXP, cJSON_GetObjectItemCaseSensitive(root, "e"));
    enc_refs(&e, &l, ZB_PROP, cJSON_GetObjectItemCaseSensitive(root, "p"));
    enc_refs(&e, &l, ZB_ACT, cJSON_GetObjectItemCaseSensitive(root, "a"));
    enc_binds(&e, &l, cJSON_GetObjectItemCaseSensitive(root, "b"));
    enc_reps(&e, &l, cJSON_GetObjectItemCaseSensitive(root, "r"));
    enc_polls(&e, &l, cJSON_GetObjectItemCaseSensitive(root, "q"));
    for (const cJSON *it = cJSON_IsObject(o) ? o->child : NULL; it && !e.nomem && !e.big; it = it->next)
    {
        wb_t c = { 0 };
        w16(&e, &ix, sid(&e, it->string ? it->string : ""));
        enc_val(&e, it, &c, 0);
        w16(&e, &ix, put_node(&e, &c));
        zb_fmt_free(c.p);
        e.n[6]++;
    }
    if (e.off.n + e.str.n > 0xffff) e.big = true;
    if (!e.nomem && !e.big)
    {
        out.p = zb_fmt_alloc(out.cap = HDR + ix.n + e.off.n + e.str.n + l.n + e.val.n); // exact: this block stays in RAM
        if (!out.p) e.nomem = true;
        wb_add(&e, &out, "XZD1", 4);
        w32(&e, &out, src);
        w16(&e, &out, e.off.n / 2);
        w16(&e, &out, e.off.n + e.str.n);
        w16(&e, &out, vid);
        w16(&e, &out, tid);
        for (int i = 0; i < 7; i++) w16(&e, &out, e.n[i]);
        w16(&e, &out, cJSON_IsNumber(mu) && mu->valueint ? 1 : 0);
        w32(&e, &out, 0);
        const wb_t *part[] = { &ix, &e.off, &e.str, &l, &e.val };
        for (int i = 0; i < 5; i++) if (part[i]->n) wb_add(&e, &out, part[i]->p, part[i]->n);
        if (!e.nomem)
        {
            uint32_t c = crc32(crc32(0, out.p, HDR - 4), out.p + HDR, out.n - HDR);
            for (int i = 0; i < 4; i++) out.p[HDR - 4 + i] = (uint8_t)(c >> (8 * i));
        }
    }
    zb_fmt_free(e.str.p);
    zb_fmt_free(e.off.p);
    zb_fmt_free(e.val.p);
    zb_fmt_free(e.node.p);
    zb_fmt_free(l.p);
    zb_fmt_free(ix.p);
    if (e.nomem || e.big)
    {
        zb_fmt_free(out.p);
        out.p = NULL;
    }
    if (len) *len = out.n;
    if (bad) *bad = e.bad;
    if (err) *err = e.nomem ? ZB_FMT_E_NOMEM : e.big ? ZB_FMT_E_FORMAT : ZB_FMT_OK;
    return out.p;
}

zb_desc_t *zb_fmt_desc_build(const cJSON *root, uint32_t src, const char *manuf, const char *model, int *err)
{
    size_t len;
    uint16_t bad;
    int e;
    uint8_t *b = zb_blob_encode(root, src, &len, &bad, &e);
    zb_desc_t *d = b ? zb_blob_open(b, len, NULL, manuf, model, &e) : NULL; // takes b
    if (d) d->bad = bad;
    if (err) *err = e;
    return d;
}

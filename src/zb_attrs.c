#include <string.h>
#include <stdio.h>
#include "zb_attrs.h"
#include "zb_zclf.h"
#include "../core/zb_port.h"

typedef struct { uint16_t c; uint8_t n; uint16_t a[12]; } known_t;
static const known_t KNOWN[] = {
    {0x0000, 8, {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0007, 0x4000}},
    {0x0001, 3, {0x0020, 0x0021, 0x0033}},
    {0x0002, 1, {0x0000}},
    {0x0006, 3, {0x0000, 0x4003, 0x8002}},
    {0x0008, 1, {0x0000}},
    {0x000C, 1, {0x0055}},
    {0x0012, 1, {0x0055}},
    {0x0102, 2, {0x0008, 0x0009}},
    {0x0201, 4, {0x0000, 0x0012, 0x001C, 0x0010}},
    {0x0300, 5, {0x0000, 0x0001, 0x0003, 0x0004, 0x0007}},
    {0x0400, 1, {0x0000}},
    {0x0402, 1, {0x0000}},
    {0x0403, 1, {0x0000}},
    {0x0405, 1, {0x0000}},
    {0x0406, 1, {0x0000}},
    {0x0408, 1, {0x0000}},
    {0x040D, 1, {0x0000}},
    {0x042A, 1, {0x0000}},
    {0x042E, 1, {0x0000}},
    {0x0500, 3, {0x0000, 0x0001, 0x0002}},
    {0x0702, 4, {0x0000, 0x0300, 0x0301, 0x0302}},
    {0x0B04, 9, {0x0505, 0x0508, 0x050B, 0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605}},
};

int zb_attrs_known(uint16_t cluster, uint16_t *out, int max)
{
    for (size_t i = 0; i < sizeof(KNOWN) / sizeof(KNOWN[0]); i++)
        if (KNOWN[i].c == cluster) {
            int n = KNOWN[i].n < max ? KNOWN[i].n : max;
            memcpy(out, KNOWN[i].a, n * sizeof(uint16_t));
            return n;
        }
    return 0;
}

enum { ST_NOT_READ, ST_PENDING, ST_OK, ST_UNSUPPORTED, ST_ERROR, ST_TIMEOUT };
static const char *const ST[] = {"notRead", "pending", "ok", "unsupported", "error", "timeout"};
enum { V_NONE, V_NUM, V_STR };

static void drop_value(zb_attr_ent_t *e)
{
    if (e->vk == V_STR)
        zb_free(e->v.str);
    e->vk = V_NONE;
}

void zb_attrs_free(zb_attrs_t *l)
{
    for (int i = 0; i < l->n; i++)
        drop_value(&l->e[i]);
    zb_free(l->e);
    memset(l, 0, sizeof(*l));
}

zb_attr_ent_t *zb_attrs_entry(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint16_t attr)
{
    for (int i = 0; i < l->n; i++)
        if (l->e[i].ep == ep && l->e[i].cluster == cluster && l->e[i].attr == attr)
            return &l->e[i];
    if (l->n >= ZB_ATTRS_MAX)
        return NULL;
    if (l->n == l->cap) {
        zb_attr_ent_t *n = zb_malloc((l->cap + 8u) * sizeof(*n));
        if (!n)
            return NULL;
        if (l->n)
            memcpy(n, l->e, l->n * sizeof(*n));
        zb_free(l->e);
        l->e = n;
        l->cap += 8;
    }
    zb_attr_ent_t *e = &l->e[l->n++];
    memset(e, 0, sizeof(*e));
    e->ep = ep;
    e->cluster = cluster;
    e->attr = attr;
    return e;
}

void zb_attrs_pending(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint16_t attr, uint32_t now_ms)
{
    zb_attr_ent_t *e = zb_attrs_entry(l, ep, cluster, attr);
    if (!e)
        return;
    e->st = ST_PENDING;
    e->sent = now_ms;
}

typedef struct { zb_attrs_t *l; uint8_t ep; uint16_t c; uint32_t ts; } ctx_t;

static void on_attr(const zcl_attr_t *a, void *arg)
{
    ctx_t *x = arg;
    zb_attr_ent_t *e = zb_attrs_entry(x->l, x->ep, x->c, a->id);
    if (!e)
        return;
    e->ts = x->ts;
    if (a->status) {
        drop_value(e);
        e->st = a->status == 0x86 ? ST_UNSUPPORTED : ST_ERROR;
        e->status = a->status;
        return;
    }
    e->st = ST_OK;
    e->status = 0;
    e->type = a->type;
    int64_t iv;
    double dv;
    char s[64];
    bool text = (a->type == 0x41 || a->type == 0x42) && zcl_attr_str(a, s, sizeof(s)) < sizeof(s);
    if (!text && (zcl_attr_int(a, &iv) ? (dv = (double)iv, true) : zcl_attr_float(a, &dv))) {
        drop_value(e);
        e->vk = V_NUM;
        e->v.num = dv;
        return;
    }
    if (!text) {
        size_t o = 0;
        for (uint16_t i = 0; i < a->len && o + 3 < sizeof(s); i++)
            o += snprintf(s + o, sizeof(s) - o, "%02x", a->val[i]);
        s[o] = 0;
    }
    if (e->vk == V_STR && !strcmp(e->v.str, s))
        return;
    drop_value(e);
    if ((e->v.str = zb_malloc(strlen(s) + 1))) {
        strcpy(e->v.str, s);
        e->vk = V_STR;
    }
}

int zb_attrs_apply(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint8_t kind, const uint8_t *p, size_t n, uint32_t ts)
{
    ctx_t x = {l, ep, cluster, ts};
    return zcl_parse_attrs(kind, p, n, on_attr, &x);
}

int zb_attrs_expire(zb_attrs_t *l, uint32_t now_ms, uint32_t timeout_ms)
{
    int n = 0;
    for (int i = 0; i < l->n; i++)
        if (l->e[i].st == ST_PENDING && (int32_t)(now_ms - l->e[i].sent) >= (int32_t)timeout_ms) {
            l->e[i].st = ST_TIMEOUT;
            n++;
        }
    return n;
}

cJSON *zb_attrs_json(const zb_attrs_t *l)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; l && i < l->n; i++) {
        const zb_attr_ent_t *e = &l->e[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ep", e->ep);
        cJSON_AddNumberToObject(o, "cluster", e->cluster);
        cJSON_AddNumberToObject(o, "attr", e->attr);
        cJSON_AddStringToObject(o, "st", ST[e->st]);
        if (e->st == ST_PENDING || e->st == ST_TIMEOUT)
            cJSON_AddNumberToObject(o, "sent", e->sent);
        if (e->ts)
            cJSON_AddNumberToObject(o, "ts", e->ts);
        if (e->status)
            cJSON_AddNumberToObject(o, "status", e->status);
        if (e->vk) {
            cJSON_AddNumberToObject(o, "type", e->type);
            if (e->vk == V_STR)
                cJSON_AddStringToObject(o, "value", e->v.str);
            else
                cJSON_AddNumberToObject(o, "value", e->v.num);
        }
        cJSON_AddItemToArray(a, o);
    }
    return a;
}

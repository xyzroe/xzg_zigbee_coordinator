// Application change hook: a fixed ring filled under the core lock, emptied by the core task after the lock is released.
#include <stdio.h>
#include <string.h>
#include "zb_change.h"
#include "zb_core.h"
#include "zb_groups.h"
#include "zb_port.h"

typedef struct {
    uint64_t ieee;
    int status;
    uint8_t kind, ep;
    bool has_key, has_val, has_old;
    char id[20]; // "0x" + 16 hex, or group_<id>
    char name[48];
    char key[32];
    char val[48];
    char old[48];
} rec_t;

static void (*s_cb)(const zb_change_t *c);
static rec_t *s_ring;
static unsigned s_head, s_n; // oldest record, records in the ring
static uint32_t s_drops;
static zb_mutex_t *s_mx; // the ring only (producers under the core lock, but the flush runs without it)

bool zb_change_init(void (*cb)(const zb_change_t *c))
{
    if (!cb || s_ring)
        return !cb || s_ring;
    s_mx = zb_mutex_new();
    s_ring = s_mx ? zb_malloc(sizeof(rec_t) * ZB_CHANGE_RING) : NULL;
    if (!s_ring)
        return false;
    s_cb = cb;
    return true;
}
bool zb_change_on(void) { return s_cb != NULL; }
uint32_t zb_change_drops(void) { return s_drops; }
size_t zb_change_heap(void) { return s_ring ? sizeof(rec_t) * ZB_CHANGE_RING : 0; }

// JSON literal text of v, cut to n-1; a cut string is closed with a quote so it stays a JSON string
static bool lit(const cJSON *v, char *out, size_t n)
{
    if (!v)
        return false;
    if (cJSON_IsString(v)) {
        size_t l = strlen(v->valuestring), m = n - 3; // quotes + NUL
        if (l > m)
            l = m;
        out[0] = '"';
        memcpy(out + 1, v->valuestring, l);
        out[l + 1] = '"';
        out[l + 2] = 0;
        return true;
    }
    if (cJSON_IsNumber(v)) {
        double d = v->valuedouble;
        if (d == (double)(long long)d && d < 1e15 && d > -1e15)
            snprintf(out, n, "%lld", (long long)d);
        else
            snprintf(out, n, "%.15g", d);
        return true;
    }
    if (cJSON_IsBool(v)) {
        snprintf(out, n, "%s", cJSON_IsTrue(v) ? "true" : "false");
        return true;
    }
    if (cJSON_IsNull(v)) {
        snprintf(out, n, "null");
        return true;
    }
    char *p = cJSON_PrintUnformatted(v); // object / array: whole when it fits, else null
    bool ok = p && strlen(p) < n;
    snprintf(out, n, "%s", ok ? p : "null");
    cJSON_free(p);
    return true;
}

void zb_change_add(zb_change_kind_t kind, const zb_device_t *d, uint64_t ieee, uint8_t ep, const char *key, const cJSON *val,
                   const cJSON *old, int status)
{
    if (!s_cb)
        return;
    zb_mutex_lock(s_mx);
    if (s_n == ZB_CHANGE_RING) { // full: drop the oldest, never block
        s_head = (s_head + 1) % ZB_CHANGE_RING;
        s_n--;
        s_drops++;
    }
    rec_t *r = &s_ring[(s_head + s_n++) % ZB_CHANGE_RING];
    memset(r, 0, sizeof(*r));
    r->kind = (uint8_t)kind;
    r->ieee = d ? d->ieee : ieee;
    r->ep = ep;
    r->status = status;
    if (r->ieee && zb_is_group(r->ieee))
        zb_group_id_str(r->ieee, r->id);
    else if (r->ieee) {
        char h[17];
        zb_ieee_str(r->ieee, h);
        snprintf(r->id, sizeof(r->id), "0x%s", h);
    }
    if (d)
        snprintf(r->name, sizeof(r->name), "%s", d->name);
    if (key) {
        r->has_key = true;
        snprintf(r->key, sizeof(r->key), "%s", key);
    }
    r->has_val = lit(val, r->val, sizeof(r->val));
    r->has_old = lit(old, r->old, sizeof(r->old));
    zb_mutex_unlock(s_mx);
}

void zb_change_flush(void)
{
    if (!s_cb)
        return;
    for (;;) {
        rec_t r;
        zb_mutex_lock(s_mx);
        bool any = s_n > 0;
        if (any) {
            r = s_ring[s_head];
            s_head = (s_head + 1) % ZB_CHANGE_RING;
            s_n--;
        }
        zb_mutex_unlock(s_mx);
        if (!any)
            return;
        zb_change_t c = {.kind = (zb_change_kind_t)r.kind, .ieee = r.ieee, .id = r.id, .name = r.name, .ep = r.ep,
                         .key = r.has_key ? r.key : NULL, .val = r.has_val ? r.val : NULL, .old = r.has_old ? r.old : NULL,
                         .status = r.status};
        s_cb(&c);
    }
}

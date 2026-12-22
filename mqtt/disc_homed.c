// HOMEd discovery for the local coordinator: retained device definitions for homed-custom >= 2.2.0.
// See disc_homed.h. IDF-free (host tests: host_test/test_disc_homed.c).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "disc_homed.h"
#include "zb_handlers.h" // in include/: used by zb_mqtt.c and main/zigbee_glue.c
#include "zb_lib.h"
#include "../core/zb_port.h"

static const char *TAG = "zb_homed";

// zb core API (zb_core.h): used from the zb core task only (zb_mqtt_tick <- zb_glue_tick, D6)
extern int zb_dev_count(void);
extern zb_device_t *zb_dev_at(int i);

static char s_prefix[ZB_HOMED_PREFIX_MAX + 1] = "homed";
static const zb_mqtt_io_t *s_io;
static const char *base(void) { return s_io && s_io->base ? s_io->base() : "xzg"; }
void zb_disc_homed_id(uint64_t ieee, char id[24]) // "zb_<ieee>", or "zb_group_<id>" for a group
{
    char s[ZB_GROUP_ID_STR_MAX];
    snprintf(id, 24, "zb_%s", zb_group_id_str(ieee, s));
}
void zb_homed_id(uint64_t ieee, char id[24]) { zb_disc_homed_id(ieee, id); }
void zb_homed_topic(uint64_t ieee, char *topic, size_t n)
{
    char id[24];
    zb_disc_homed_id(ieee, id);
    snprintf(topic, n, "%s/custom/%s", s_prefix, id);
}

// ---- definition ----------------------------------------------------------------------------------------
// Special exposes of homed-common (ExposeObject::special()): one expose, several state keys.
typedef struct { const char *name, *rw, *ro; } special_t;
static const special_t SPECIAL[] = {
    {"switch", "status", ""}, {"lock", "status", ""},
    {"light", "status level color colorTemperature", ""},
    {"cover", "position", ""}, {"media", "status input volume mute pause", ""},
    {"thermostat", "targetTemperature systemMode operationMode fanMode swingMode heatMode programType programTransitions", "temperature runningStatus running"},
};

// Generic mode (no library description): exposes of the shared generic table (zb_generic_find = homed recognizeDevice).

#define KEY_MAX (ZB_LIB_NAME_MAX + 5)
// The definition is written section by section directly as text: as a cJSON tree that of a 20-button keypad takes over
// 150 KB. seen = names already written in the current section (NUL separated).
enum { SEC_EXPOSES, SEC_BINDINGS };
typedef struct { zb_out_t *o; int sec; char *seen; size_t n_seen, cap; bool nomem; char state[128], dev[128]; bool multi; const zb_device_t *d; const zb_desc_t *ds; } bctx_t;
typedef struct { char key[KEY_MAX], base[KEY_MAX]; } zb_ukey_t; // key = as published in our state (maybe "_<ep>")

static const special_t *special_find(const char *name)
{
    for (size_t i = 0; i < sizeof(SPECIAL) / sizeof(SPECIAL[0]); i++)
        if (!strcmp(SPECIAL[i].name, name)) return &SPECIAL[i];
    return NULL;
}

// homed-common ExposeObject::special(): a "special" expose with its state keys (return = rw list, *ro = ro list);
// NULL when the name is not special. Used by the groups (core/groups.c) for the state of a group.
const char *zb_homed_special(const char *name, const char **ro)
{
    const special_t *sp = name ? special_find(name) : NULL;
    if (!sp)
        return NULL;
    *ro = sp->ro;
    return sp->rw;
}

static void sec_begin(bctx_t *c, int sec, const char *text)
{
    c->sec = sec;
    c->n_seen = 0;
    zb_out_raw(c->o, text);
}
static bool first_time(bctx_t *c, const char *key) // remembers key; false = already written
{
    size_t l = strlen(key) + 1;
    for (size_t i = 0; i < c->n_seen; i += strlen(c->seen + i) + 1)
        if (!strcmp(c->seen + i, key)) return false;
    if (c->n_seen + l > c->cap)
    {
        char *n = realloc(c->seen, c->cap + l + 256);
        if (!n) { c->nomem = true; return false; }
        c->seen = n;
        c->cap += l + 256;
    }
    memcpy(c->seen + c->n_seen, key, l);
    if (c->n_seen) zb_out_raw(c->o, ",");
    c->n_seen += l;
    return true;
}
static void member(zb_out_t *o, const char *key, const char *value) // "key":"value"
{
    zb_out_str(o, key);
    zb_out_raw(o, ":");
    zb_out_str(o, value);
}

static void add_expose(bctx_t *c, const char *key)
{
    if (c->sec == SEC_EXPOSES && first_time(c, key)) zb_out_str(c->o, key);
}

// string `field` of the option object of an expose: by full key, then by the base name (before "_<ep>"), as homed-custom
// does; a device option replaces the one of the description
static const char *opt_str(const bctx_t *c, const zb_ukey_t *k, const char *field)
{
    for (int i = 0; i < 2; i++)
    {
        const char *name = i ? k->base : k->key;
        const cJSON *j = cJSON_GetObjectItemCaseSensitive(c->d->options, name);
        zb_val_t v, f;
        if (cJSON_IsObject(j)) return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, field));
        if (!j && zb_desc_opt(c->ds, name, &v) && zb_val_type(&v) == cJSON_Object) return zb_val_get(&v, field, &f) ? zb_val_str(&f) : NULL;
    }
    return NULL;
}
static bool is(const char *s, const char *value) { return s && !strcmp(s, value); }

// The device state has the last word: the state handlers suffix a key "_<ep>" when the cluster sits on several
// endpoints (as in- or out-cluster) or the device option multiEp is set. If the computed form is not in the state but
// the other form is, bind the one that is really published.
static void state_key(const zb_device_t *d, char *key, size_t n, uint8_t ep)
{
    if (!d || !d->state || cJSON_GetObjectItemCaseSensitive(d->state, key)) return;
    char alt[KEY_MAX], *us = strrchr(key, '_');
    if (us && us[1] && strspn(us + 1, "0123456789") == strlen(us + 1) && strtoul(us + 1, NULL, 10) == ep && us > key)
        snprintf(alt, sizeof(alt), "%.*s", (int)(us - key), key);
    else
        snprintf(alt, sizeof(alt), "%s_%u", key, (unsigned)ep);
    if (strcmp(alt, key) && cJSON_GetObjectItemCaseSensitive(d->state, alt)) snprintf(key, n, "%s", alt);
}

static bool ep_has(const zb_endpoint_t *e, uint16_t c)
{
    for (int j = 0; e->in && j < e->n_in; j++) if (e->in[j] == c) return true;
    for (int j = 0; e->out && j < e->n_out; j++) if (e->out[j] == c) return true;
    return false;
}

// binding of one state key: reads T/zigbee/<ieee>/state; "out" adds T/zigbee/<ieee>/set/<key> (raw value)
static void add_binding(bctx_t *c, const char *key, bool out, const char *out_pattern)
{
    if (c->sec != SEC_BINDINGS || !first_time(c, key)) return;
    char pat[64], topic[176];
    snprintf(pat, sizeof(pat), "{{ json.%s }}", key);
    zb_out_str(c->o, key);
    zb_out_raw(c->o, ":{");
    member(c->o, "inTopic", c->state);
    zb_out_raw(c->o, ",");
    member(c->o, "inPattern", pat);
    if (out)
    {
        snprintf(topic, sizeof(topic), "%s/set/%s", c->dev, key);
        zb_out_raw(c->o, ",");
        member(c->o, "outTopic", topic);
        zb_out_raw(c->o, ",");
        member(c->o, "outPattern", out_pattern ? out_pattern : "{{ value }}");
    }
    zb_out_raw(c->o, "}");
}

static bool action_serves(const zb_desc_t *ds, uint8_t ep, const char *key) // an action of the endpoint sets this state key
{
    for (uint16_t i = 0; i < zb_desc_n(ds, ZB_ACT); i++)
    {
        zb_lib_ref_t r = zb_desc_ref(ds, ZB_ACT, i);
        if (r.ep == ep && zb_action_serves(r.name, key)) return true;
    }
    return false;
}
static bool writable(const bctx_t *c, uint8_t ep, const zb_ukey_t *k)
{
    const char *t = opt_str(c, k, "type");
    // an action of the same name makes any expose writable; an action that sets the key under another handler name
    // (tuyaIRCode -> irCode, as homed matches action->actions()) does unless the option says read-only
    if (zb_desc_has(c->ds, ZB_ACT, ep, k->base)) return true;
    if (is(opt_str(c, k, "access"), "r") || is(t, "sensor") || is(t, "binary") || is(t, "binary_sensor")) return false;
    return action_serves(c->ds, ep, k->base) || t;
}

// homed "thermostatProgram": one expose, state keys "<day|type>P<n>Hour|Minute|Temperature" (zigbee.cpp
// ^[a-z]+P[0-9]+(Hour|Minute|Temperature)$). Their number depends on the device/options, so bind the keys the state has
// (the definition signature covers the state key names, so it is republished when the first program report arrives).
static bool program_key(const char *s)
{
    size_t l = strspn(s, "abcdefghijklmnopqrstuvwxyz");
    if (!l || s[l] != 'P') return false;
    s += l + 1;
    l = strspn(s, "0123456789");
    return l && (!strcmp(s + l, "Hour") || !strcmp(s + l, "Minute") || !strcmp(s + l, "Temperature"));
}
static void add_program(bctx_t *c, uint8_t ep)
{
    for (const cJSON *it = c->d->state ? c->d->state->child : NULL; it; it = it->next)
        if (it->string && program_key(it->string)) add_binding(c, it->string, action_serves(c->ds, ep, it->string), NULL);
}

static void add_one(bctx_t *c, const char *name, uint8_t ep)
{
    zb_ukey_t k;
    snprintf(k.key, sizeof(k.key), "%s", name);
    snprintf(k.base, sizeof(k.base), "%s", name);
    char *us = strchr(k.base, '_'); // homed naming: the base name is before the first "_<ep>"
    if (us) *us = 0;
    zb_fmt_key(k.key, sizeof(k.key), name, ep, c->multi);
    state_key(c->d, k.key, sizeof(k.key), ep);
    add_expose(c, k.key);
    if (!strcmp(k.base, "thermostatProgram")) // homed special expose: the program keys of the state (zigbee.cpp regex)
    {
        add_program(c, ep);
        return;
    }
    const special_t *sp = special_find(k.base);
    if (!sp)
    {
        add_binding(c, k.key, writable(c, ep, &k), NULL);
        return;
    }
    bool ro = is(opt_str(c, &k, "access"), "r");
    for (int pass = 0; pass < 2; pass++)
        for (const char *p = pass ? sp->ro : sp->rw; p && *p;)
        {
            char prop[ZB_LIB_NAME_MAX + 2], pk[KEY_MAX];
            int n = 0;
            if (sscanf(p, "%31s%n", prop, &n) != 1) break;
            p += n;
            while (*p == ' ') p++;
            zb_fmt_key(pk, sizeof(pk), prop, ep, c->multi);
            state_key(c->d, pk, sizeof(pk), ep);
            add_binding(c, pk, !pass && !ro, !strcmp(prop, "color") ? "[{{ value[0] }}, {{ value[1] }}, {{ value[2] }}]" : NULL);
        }
}

static bool gen_multi(const zb_device_t *d, uint16_t cl) // the suffix rule of the state handlers -> keys "_<ep>"
{
    int n = 0; // endpoints with this cluster as in- or out-cluster
    for (int q = 0; q < d->n_ep; q++) n += ep_has(&d->ep[q], cl) != 0;
    return n > 1 || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d->options, "multiEp"));
}

// generic mode: homed option light_<ep> of an endpoint with On/Off, when the device is a light; caps = color capabilities
static bool gen_light(const zb_device_t *d, int k, char key[KEY_MAX], uint16_t *caps)
{
    bool onoff = false;
    for (int j = 0; d->ep[k].in && j < d->ep[k].n_in; j++) onoff = onoff || d->ep[k].in[j] == 0x0006;
    *caps = zb_generic_find(d, 0x0300) ? zb_generic_color_caps(d, d->ep[k].ep) : 0;
    if (!onoff || !zb_generic_light(d) || (!ep_has(&d->ep[k], 0x0008) && !*caps)) return false;
    snprintf(key, KEY_MAX, gen_multi(d, 0x0006) ? "light_%u" : "light", (unsigned)d->ep[k].ep);
    return true;
}

static void walk(bctx_t *c) // every expose of the device: exposes or bindings, depending on the section
{
    const zb_device_t *d = c->d;
    if (c->ds)
    {
        c->multi = zb_fmt_multi_ep(c->ds);
        for (uint16_t i = 0; i < c->ds->n_exp; i++)
        {
            zb_lib_ref_t r = zb_desc_ref(c->ds, ZB_EXP, i);
            add_one(c, r.name, r.ep);
        }
    }
    else
    {
        bool light = zb_generic_light(d);
        for (int k = 0; k < d->n_ep; k++)
            for (int j = 0; d->ep[k].in && j < d->ep[k].n_in; j++)
            {
                uint16_t cl = d->ep[k].in[j];
                const zb_generic_t *g = zb_generic_find(d, cl);
                if (!g || !g->exposes) continue;
                c->multi = gen_multi(d, cl);
                for (const char *const *e = g->exposes; *e; e++)
                    add_one(c, cl == 0x0006 && light ? "light" : *e, d->ep[k].ep);
            }
    }
    add_expose(c, "linkQuality"); // always in our state (§5)
    add_binding(c, "linkQuality", false, NULL);
}

static void options(bctx_t *c) // description first, device options win
{
    const zb_device_t *d = c->d;
    char key[KEY_MAX];
    const char *k;
    uint16_t caps;
    zb_val_t v;
    zb_out_t *o = c->o;
    sec_begin(c, SEC_EXPOSES, "],\"options\":{");
    for (uint16_t i = 0; (k = zb_desc_opt_at(c->ds, i, &v)); i++)
        if (!cJSON_GetObjectItemCaseSensitive(d->options, k) && first_time(c, k))
        {
            zb_out_str(o, k);
            zb_out_raw(o, ":");
            zb_val_print(o, &v);
        }
    for (const cJSON *it = d->options ? d->options->child : NULL; it; it = it->next)
    {
        bool gen = false;
        for (int e = 0; !c->ds && e < d->n_ep && !gen; e++) gen = gen_light(d, e, key, &caps) && !strcmp(key, it->string);
        if (gen || !first_time(c, it->string)) continue;
        char *t = cJSON_PrintUnformatted(it);
        zb_out_str(o, it->string);
        zb_out_raw(o, ":");
        zb_out_raw(o, t ? t : "null");
        if (!t) c->nomem = true;
        cJSON_free(t);
    }
    for (int e = 0; !c->ds && e < d->n_ep; e++)
    {
        if (!gen_light(d, e, key, &caps) || !first_time(c, key)) continue;
        const char *l[] = { ep_has(&d->ep[e], 0x0008) ? "level" : NULL, caps & 0x0009 ? "color" : NULL, caps & 0x0010 ? "colorTemperature" : NULL,
                            (caps & 0x0009) && (caps & 0x0010) ? "colorMode" : NULL };
        zb_out_str(o, key);
        zb_out_raw(o, ":[");
        for (int i = 0, n = 0; i < 4; i++)
        {
            if (!l[i]) continue;
            if (n++) zb_out_raw(o, ",");
            zb_out_str(o, l[i]);
        }
        zb_out_raw(o, "]");
    }
}

static void write_all(bctx_t *c, zb_out_t *o) // the whole document; the same bytes on every call while the device is unchanged
{
    const zb_device_t *d = c->d;
    char ieee[ZB_GROUP_ID_STR_MAX], avail[160]; // c->dev (128) + "/avail"
    c->o = o;
    snprintf(avail, sizeof(avail), "%s/avail", c->dev);
    sec_begin(c, SEC_EXPOSES, "{\"exposes\":[");
    walk(c);
    options(c);
    sec_begin(c, SEC_BINDINGS, "},\"bindings\":{");
    walk(c);
    zb_out_raw(o, "},");
    member(o, "availabilityTopic", avail);
    zb_out_raw(o, ",");
    member(o, "name", d->name[0] ? d->name : zb_group_id_str(d->ieee, ieee));
    zb_out_raw(o, ",");
    member(o, "note", c->ds && c->ds->text[0] ? c->ds->text : d->model);
    zb_out_raw(o, "}");
}
static bctx_t *def_open(const zb_device_t *d, const char *base, size_t *len) // len of the document; NULL = no memory
{
    bctx_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    char ieee[ZB_GROUP_ID_STR_MAX];
    c->d = d;
    c->ds = d->desc;
    zb_group_id_str(d->ieee, ieee); // group_<id> for a group
    snprintf(c->state, sizeof(c->state), "%s/zigbee/%s/state", base, ieee);
    snprintf(c->dev, sizeof(c->dev), "%s/zigbee/%s", base, ieee);
    zb_out_t o = { 0 }; // counts only
    write_all(c, &o);
    *len = o.total;
    if (!c->nomem) return c;
    free(c->seen);
    free(c);
    return NULL;
}
static void def_close(bctx_t *c)
{
    free(c->seen);
    free(c);
}
static char *def_text(bctx_t *c, size_t len)
{
    char *txt = zb_heap_room(len + 1) ? malloc(len + 1) : NULL;
    if (!txt) return NULL;
    zb_out_t o = { .buf = txt, .cap = len };
    write_all(c, &o);
    if (c->nomem || o.fail || o.total != len)
    {
        free(txt);
        return NULL;
    }
    txt[len] = 0;
    return txt;
}

char *zb_homed_definition(const zb_device_t *d, const char *base)
{
    size_t len;
    bctx_t *c = d && base ? def_open(d, base, &len) : NULL;
    char *txt = c ? def_text(c, len) : NULL;
    if (c) def_close(c);
    return txt;
}

// ---- large definitions: generated while they are sent (20 buttons: 49 KB; without PSRAM no free block is that large)
#define PIECE 1024
typedef struct { bctx_t *c; size_t len; zb_mqtt_write_fn write; void *arg; char buf[PIECE]; } gen_t;
static bool gen_flush(zb_out_t *o)
{
    gen_t *g = o->ctx;
    bool ok = g->write(g->arg, o->buf, o->len);
    o->len = 0;
    return ok;
}
static bool gen(void *ctx, zb_mqtt_write_fn write, void *arg)
{
    gen_t *g = ctx;
    g->write = write;
    g->arg = arg;
    zb_out_t o = { .buf = g->buf, .cap = PIECE, .flush = gen_flush, .ctx = g };
    write_all(g->c, &o); // the list of seen names has its size from counting: no allocation that could fail
    return !o.fail && !g->c->nomem && o.total == g->len && (!o.len || gen_flush(&o));
}

enum { PUB_OK, PUB_RETRY, PUB_NOMEM };
static int publish_def(const zb_device_t *d, const char *topic)
{
    size_t len = 0;
    bctx_t *c = def_open(d, base(), &len);
    if (!c) return PUB_NOMEM;
    int r = PUB_NOMEM;
    char *js = NULL;
    if (s_io && s_io->pub_gen && (len > ZB_HOMED_STREAM_MIN || !zb_heap_room(len + 1)))
    {
        gen_t *g = malloc(sizeof(*g));
        if (g)
        {
            g->c = c;
            g->len = len;
            r = s_io->pub_gen(topic, len, 1, gen, g) >= 0 ? PUB_OK : PUB_RETRY;
        }
        free(g);
    }
    else if ((js = def_text(c, len))) r = s_io && s_io->pub && s_io->pub(topic, js, (int)len, 0, 1) >= 0 ? PUB_OK : PUB_RETRY;
    if (r == PUB_NOMEM) ZB_LOGW(TAG, "%s: not enough memory for the HOMEd definition (%u B)", topic, (unsigned)len);
    free(js);
    def_close(c);
    return r;
}

// ---- change detection + rate-limited publishing (zb core task) ------------------------------------------
// again/fails: the definition did not fit into the free memory; next try 1, 2, 4 .. 32 minutes later
typedef struct { uint64_t ieee; uint32_t sig, pub_sig, again; uint8_t fails; bool used, published, pending, seen; } slot_t;
static slot_t *s_slots;
static int s_nslots;
static bool s_enabled;
static uint32_t s_scan_ms, s_pub_ms, s_retry_ms;

static uint32_t fnv(const char *s, uint32_t h)
{
    if (!s) return h;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}
static uint32_t now(void) { return s_io && s_io->now_ms ? s_io->now_ms() : 0; }

// everything the definition depends on (cheap: no JSON is built for unchanged devices)
static uint32_t sig_of(const zb_device_t *d)
{
    const zb_desc_t *ds = d->desc;
    uint32_t h = fnv(d->manuf, fnv(d->model, fnv(d->name, 2166136261u)));
    for (const cJSON *it = d->state ? d->state->child : NULL; it; it = it->next) h = fnv(it->string, h); // key names only
    return h ^ d->lib_hash ^ ((uint32_t)d->lib_state << 8) ^ ((uint32_t)(uintptr_t)d->options << 16)
        ^ ((uint32_t)cJSON_GetArraySize(d->options) * 31u) ^ (ds ? ds->hash * 2654435761u ^ zb_desc_crc(ds) : 0u);
}

static void clear(uint64_t ieee);
void zb_disc_homed_configure(bool enable, const char *prefix)
{
    char np[sizeof(s_prefix)];
    snprintf(np, sizeof(np), "%s", prefix && *prefix ? prefix : "homed");
    char *slash = strchr(np, '/'); // custom listens on "<prefix>/custom/#": the prefix is a single level
    if (slash) *slash = 0;
    bool moved = strcmp(np, s_prefix) != 0;
    // disabled or new prefix: drop every retained definition under the OLD prefix first
    if (s_enabled && (!enable || moved))
        for (int i = 0; i < s_nslots; i++)
            if (s_slots[i].used && s_slots[i].published) { clear(s_slots[i].ieee); s_slots[i].published = false; }
    memcpy(s_prefix, np, sizeof(s_prefix));
    s_enabled = enable;
    if (enable) { s_scan_ms = 0; s_retry_ms = 0; s_pub_ms = 0; }
}

// live settings (MQTT page: mqttCfg.homed / homedPrefix), polled in the core task like disc_ha's enabled()
static bool (*s_cfg_en)(void);
static const char *(*s_cfg_prefix)(void);
void zb_disc_homed_set_cfg(bool (*en)(void), const char *(*prefix)(void)) { s_cfg_en = en; s_cfg_prefix = prefix; }
static void poll_cfg(void)
{
    if (!s_cfg_en) return;
    bool en = s_cfg_en();
    const char *p = s_cfg_prefix ? s_cfg_prefix() : NULL;
    char np[sizeof(s_prefix)];
    snprintf(np, sizeof(np), "%s", p && *p ? p : "homed");
    char *slash = strchr(np, '/');
    if (slash) *slash = 0;
    if (en != s_enabled || strcmp(np, s_prefix)) zb_disc_homed_configure(en, np);
}

void zb_disc_homed_set_io(const zb_mqtt_io_t *io) { s_io = io; }

static void clear(uint64_t ieee)
{
    char topic[ZB_HOMED_TOPIC_MAX];
    zb_homed_topic(ieee, topic, sizeof(topic));
    if (s_io && s_io->pub) s_io->pub(topic, "", 0, 0, 1);
}

void zb_disc_homed_remove(uint64_t ieee)
{
    for (int i = 0; i < s_nslots; i++)
        if (s_slots[i].used && s_slots[i].ieee == ieee) { s_slots[i].used = false; break; }
    clear(ieee);
}

void zb_disc_homed_connected(void)
{
    s_scan_ms = 0; // rescan + re-send: the broker (or the HOMEd database) may be new
    for (int i = 0; i < s_nslots; i++)
        if (s_slots[i].used)
        {
            s_slots[i].pub_sig = ~s_slots[i].sig;
            s_slots[i].fails = 0;
        }
}

static slot_t *slot(uint64_t ieee)
{
    slot_t *fr = NULL;
    for (int i = 0; i < s_nslots; i++)
    {
        if (s_slots[i].used && s_slots[i].ieee == ieee) return &s_slots[i];
        if (!s_slots[i].used && !fr) fr = &s_slots[i];
    }
    if (!fr)
    {
        int n = s_nslots ? s_nslots * 2 : 16;
        slot_t *ns = realloc(s_slots, (size_t)n * sizeof(slot_t));
        if (!ns) return NULL;
        memset(ns + s_nslots, 0, (size_t)(n - s_nslots) * sizeof(slot_t));
        fr = ns + s_nslots;
        s_slots = ns;
        s_nslots = n;
    }
    memset(fr, 0, sizeof(*fr));
    fr->used = true;
    fr->ieee = ieee;
    return fr;
}

// groups (core/groups.c) are published like devices; these fallbacks keep the module usable without groups.c
__attribute__((weak)) const zb_device_t *zb_group_dev(uint64_t ieee) { return NULL; }
__attribute__((weak)) int zb_group_count(void) { return 0; }
__attribute__((weak)) const zb_device_t *zb_group_at(int i) { return NULL; }
static const zb_device_t *dev_find(uint64_t ieee)
{
    for (int i = 0; i < zb_dev_count(); i++)
        if (zb_dev_at(i) && zb_dev_at(i)->ieee == ieee) return zb_dev_at(i);
    return zb_group_dev(ieee);
}

void zb_disc_homed_tick(void)
{
    poll_cfg();
    if (!s_enabled) return;
    uint32_t t = now();
    if (t - s_scan_ms >= 2000 || t < s_scan_ms) // device scan every 2 s
    {
        s_scan_ms = t;
        for (int i = 0; i < s_nslots; i++) s_slots[i].seen = false;
        int nd = zb_dev_count(), ng = zb_group_count();
        for (int i = 0; i < nd + ng; i++)
        {
            const zb_device_t *d = i < nd ? zb_dev_at(i) : zb_group_at(i - nd);
            // only interviewed devices; a pending library answer would change the exposes right after
            if (!d || d->removed || !d->logical_type || d->interview != ZB_IV_DONE || d->lib_state == ZB_LIB_PENDING) continue;
            slot_t *sl = slot(d->ieee);
            if (!sl) break;
            sl->seen = true;
            uint32_t sig = sig_of(d);
            if (sig != sl->sig) sl->fails = 0;
            sl->sig = sig;
            sl->pending = !sl->published || sl->sig != sl->pub_sig;
        }
        for (int i = 0; i < s_nslots; i++)
            if (s_slots[i].used && !s_slots[i].seen)
            {
                if (s_slots[i].published) clear(s_slots[i].ieee); // gone from the device DB: drop the HOMEd device
                s_slots[i].used = false;
            }
    }
    if (t - s_pub_ms < ZB_HOMED_RATE_MS || (s_retry_ms && (int32_t)(t - s_retry_ms) < 0)) return;
    for (int i = 0; i < s_nslots; i++)
    {
        slot_t *sl = &s_slots[i];
        if (!sl->used || !sl->pending || (sl->fails && (int32_t)(t - sl->again) < 0)) continue;
        const zb_device_t *d = dev_find(sl->ieee);
        if (!d) { sl->used = false; continue; }
        char topic[ZB_HOMED_TOPIC_MAX];
        zb_homed_topic(sl->ieee, topic, sizeof(topic));
        int r = publish_def(d, topic);
        if (r == PUB_NOMEM)
        {
            sl->again = t + (60000u << (sl->fails > 5 ? 5 : sl->fails));
            if (sl->fails < 6) sl->fails++;
        }
        else if (r == PUB_OK)
        {
            sl->fails = 0;
            sl->published = true;
            sl->pub_sig = sl->sig;
            sl->pending = false;
        }
        else s_retry_ms = t + 1000; // not connected: try again in a second
        s_pub_ms = t;
        return; // at most one definition per tick
    }
}

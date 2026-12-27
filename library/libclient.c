// Device library client: zb_lib task, external converters (<ext>/*.json in the HOMEd format, docs/CUSTOM_DEVICES.md)
// first, then the ddb chain <libUrl>/index.json -> m/<manufacturer>.json -> d/<content>.json (docs/ZIGBEE_LIBRARY.md
// "Format"; b1/<content>.xzd = the binary form of d/, preferred when the root announces it), file cache per level (ETag / content hash), LRU, RAM table, negative cache, retry with backoff.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>
#include <time.h>
#include <utime.h>
#include "zb_lib.h"
#include "../core/zb_port.h"

static const char *TAG = "zb_lib";

#ifdef ZB_HOST
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#endif

#define JOBS ZB_LIB_JOBS_MAX
#define NEG_MAX 32

typedef struct { uint32_t hash; zb_desc_t *d; } ram_ent_t;
typedef struct { uint32_t hash; uint32_t due; uint32_t fails; char *names; } job_ent_t; // names: manuf NUL model NUL (zb_malloc)
typedef struct { uint32_t hash; char manuf[ZB_LIB_MANUF_MAX + 1], model[ZB_LIB_MODEL_MAX + 1]; } job_t; // the one being done

static struct {
    bool run;
    bool task;          // the zb_lib task exists; under mtx
    char url[ZB_LIB_URL_MAX + 1];
    char root[64], ext[96];
    uint32_t ext_sig; // names/sizes/mtimes of the external files: a change drops the RAM and negative cache
    zb_lib_cfg_t cfg;
    zb_mutex_t *mtx;
    zb_sem_t *wake;
    // tables from zb_calloc() in zb_lib_init (PSRAM when present), not static data: the internal RAM stays free
    ram_ent_t *ram;     // ram_cap entries; replaced by a larger table (ram_grow) under mtx, by the zb_lib task only
    int ram_cap;
    job_ent_t *jobs;    // JOBS
    zb_neg_ent_t *neg_st; // NEG_MAX
    zb_neg_t neg;
    uint32_t reqs;
    zb_lib_cond_t cond;
    bool root_ok;       // root.json in the cache dir is the current manufacturer index; false = unknown (no filtering)
    int schema;
    bool blob;          // the root announces binary descriptions (b1/)
    uint32_t index_due, reval_gen, reval_done[64];
    int index_http;       // last status of index.json, 0 = no answer
    unsigned index_fails; // refreshes in a row without a usable index
    bool no_index;        // the server answered, but there is no library at this URL (404, other content)
    uint32_t gen;         // counts new URLs and recoveries, zb_lib_gen()
    int n_reval_done;
    uint32_t *keep;     // n_keep hashes, room for keep_cap
    size_t n_keep, keep_cap;
} L;

static uint32_t now_s(void) { return zb_ms() / 1000u; }

// ------------------------------------------------------------------ HTTP
// GET url into a new zb_malloc() buffer sized to the body (Content-Length when known, else cap): *out (NUL
// terminated, caller frees) and *len; a body over cap gives *len = cap + 1 and no buffer. Returns status or <0.
#ifdef ZB_HOST
static int http_get(const char *url, const char *etag, char *etag_out, size_t cap, char **out, size_t *len)
{
    char host[64] = "", path[160] = "/";
    int port = 80;
    etag_out[0] = 0;
    *out = NULL;
    *len = 0;
    if (strncmp(url, "http://", 7))
        return -2; // host build: plain http only
    const char *h = url + 7, *p = strchr(h, '/');
    size_t hl = p ? (size_t)(p - h) : strlen(h);
    if (hl >= sizeof(host))
        return -2;
    memcpy(host, h, hl);
    if (p)
        snprintf(path, sizeof(path), "%s", p);
    char *hp = host, *colon;
    if (host[0] == '[') { // "[2001:db8::5]:8080"
        char *rb = strchr(host, ']');
        if (!rb)
            return -2;
        *rb = 0;
        hp = host + 1;
        colon = rb[1] == ':' ? rb + 1 : NULL;
    } else
        colon = strchr(host, ':');
    if (colon) {
        *colon = 0;
        port = atoi(colon + 1);
    }
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *ai;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    if (getaddrinfo(hp, ps, &hints, &ai))
        return -1;
    int s = socket(ai->ai_family, SOCK_STREAM, 0);
    struct timeval tv = {.tv_sec = 10};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int r = connect(s, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    if (r) {
        close(s);
        return -1;
    }
    char req[400];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s%s%s\r\n%s%s%sConnection: close\r\n\r\n", path,
                     hp != host ? "[" : "", hp, hp != host ? "]" : "",
                     etag && etag[0] ? "If-None-Match: " : "", etag && etag[0] ? etag : "", etag && etag[0] ? "\r\n" : "");
    if (write(s, req, n) != n) {
        close(s);
        return -1;
    }
    size_t rcap = cap + 2048, got = 0;
    char *buf = malloc(rcap + 1);
    ssize_t k;
    while (buf && got < rcap && (k = read(s, buf + got, rcap - got)) > 0)
        got += k;
    close(s);
    if (!buf)
        return -1;
    buf[got] = 0;
    int status = 0;
    char *body = strstr(buf, "\r\n\r\n");
    if (sscanf(buf, "HTTP/%*s %d", &status) != 1 || !body) {
        free(buf);
        return -1;
    }
    *body = 0;
    const char *et = strcasestr(buf, "\r\nETag:");
    if (et) {
        et += 7;
        while (*et == ' ')
            et++;
        size_t l = strcspn(et, "\r\n");
        if (l <= ZB_LIB_ETAG_MAX) {
            memcpy(etag_out, et, l);
            etag_out[l] = 0;
        }
    }
    body += 4;
    *len = got - (body - buf);
    if (*len > cap)
        *len = cap + 1;
    else if (*len && (*out = zb_malloc(*len + 1))) {
        memcpy(*out, body, *len);
        (*out)[*len] = 0;
    }
    free(buf);
    return status;
}
#else
static esp_err_t http_evt(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(e->header_key, "ETag") && strlen(e->header_value) <= ZB_LIB_ETAG_MAX)
        strcpy((char *)e->user_data, e->header_value);
    return ESP_OK;
}
static int http_get(const char *url, const char *etag, char *etag_out, size_t cap, char **out, size_t *len)
{
    etag_out[0] = 0;
    *out = NULL;
    *len = 0;
    esp_http_client_config_t c = {.url = url, .timeout_ms = 10000, .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 1024,
                                  .event_handler = http_evt, .user_data = etag_out};
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h)
        return -1;
    if (etag && etag[0])
        esp_http_client_set_header(h, "If-None-Match", etag);
    int status = -1;
    if (esp_http_client_open(h, 0) == ESP_OK) {
        int64_t cl = esp_http_client_fetch_headers(h);
        status = esp_http_client_get_status_code(h);
        if (cl > (int64_t)cap)
            *len = cap + 1;
        else if (status == 200) {
            size_t sz = cl > 0 ? (size_t)cl : cap, got = 0;
            char *b = zb_malloc(sz + 1);
            int k;
            while (b && got < sz && (k = esp_http_client_read(h, b + got, sz - got)) > 0)
                got += k;
            if (b && cl <= 0 && got == sz && esp_http_client_read(h, b, 1) > 0) // chunked body over cap
                got = cap + 1;
            if (!b)
                status = -1; // out of memory: retried later
            char *fit = b && cl <= 0 && got && got <= cap ? zb_malloc(got + 1) : NULL; // unknown length: do not keep cap bytes
            if (fit) {
                memcpy(fit, b, got);
                zb_free(b);
                b = fit;
            }
            if (b && got && got <= cap) {
                b[got] = 0;
                *out = b;
            } else
                zb_free(b);
            *len = got;
        }
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return status;
}
#endif

// ------------------------------------------------------------------ cache files
static void path_of(uint32_t hash, const char *ext, char *out, size_t n) // ext: "xzd", "json" (before v0.5.0)
{
    char hs[9];
    zb_lib_hash_str(hash, hs);
    snprintf(out, n, "%s/%s.%s", L.root, hs, ext);
}

// whole file into a new zb_malloc() buffer (NUL terminated) when it is 1..max bytes, else NULL
static char *file_load(const char *path, size_t max, int *n)
{
    struct stat st;
    if (stat(path, &st) || st.st_size <= 0 || (size_t)st.st_size > max)
        return NULL;
    FILE *f = fopen(path, "rb");
    char *b = f ? zb_malloc((size_t)st.st_size + 1) : NULL;
    size_t got = b ? fread(b, 1, (size_t)st.st_size, f) : 0;
    if (f)
        fclose(f);
    if (b && got != (size_t)st.st_size) {
        zb_free(b);
        b = NULL;
    }
    if (b)
        b[got] = 0;
    if (n)
        *n = b ? (int)got : 0;
    return b;
}

static bool file_write(const char *path, const char *buf, size_t len)
{
    if (!zb_fs_room(len, ZB_FS_RESERVE_CACHE)) {
        ZB_LOGW(TAG, "%s not cached: filesystem full", path);
        return false;
    }
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return false;
    bool ok = fwrite(buf, 1, len, f) == len;
    ok = !fclose(f) && ok;
    if (ok) {
        remove(path);
        ok = !rename(tmp, path);
    }
    if (!ok)
        remove(tmp);
    return ok;
}

// ------------------------------------------------------------------ RAM table
static ram_ent_t *ram_find(uint32_t hash)
{
    for (int i = 0; i < L.ram_cap; i++)
        if (L.ram[i].d && L.ram[i].hash == hash)
            return &L.ram[i];
    return NULL;
}

static void unref(zb_desc_t *d) // lock held
{
    if (d->refs > 1)
        d->refs--;
    else
        zb_fmt_desc_free(d);
}

// every description is in use by a device: double the table, up to one entry per device (lock held)
static ram_ent_t *ram_grow(void)
{
    int cap = L.ram_cap * 2 < ZB_LIB_KEEP_MAX ? L.ram_cap * 2 : ZB_LIB_KEEP_MAX;
    ram_ent_t *t = cap > L.ram_cap ? zb_calloc(cap, sizeof(*t)) : NULL;
    if (!t)
        return NULL;
    memcpy(t, L.ram, L.ram_cap * sizeof(*t));
    ram_ent_t *e = &t[L.ram_cap];
    zb_free(L.ram);
    L.ram = t;
    L.ram_cap = cap;
    return e;
}

// takes ownership of d; false = no room (d is freed), the device runs in generic mode
static bool ram_put(uint32_t key, zb_desc_t *d)
{
    zb_mutex_lock(L.mtx);
    ram_ent_t *e = ram_find(key);
    if (!e)
        for (int i = 0; i < L.ram_cap && !e; i++)
            if (!L.ram[i].d)
                e = &L.ram[i];
    if (!e) { // full: drop an unreferenced one
        for (int i = 0; i < L.ram_cap && !e; i++)
            if (L.ram[i].d->refs == 1) {
                zb_fmt_desc_free(L.ram[i].d);
                L.ram[i].d = NULL;
                e = &L.ram[i];
            }
        if (!e)
            e = ram_grow();
    }
    bool ok = e != NULL;
    if (e) {
        if (e->d && e->d != d)
            unref(e->d);
        e->hash = key;
        e->d = d;
    } else
        zb_fmt_desc_free(d);
    zb_mutex_unlock(L.mtx);
    if (!ok)
        ZB_LOGW(TAG, "%08lx: no room for the description, generic mode", (unsigned long)key);
    return ok;
}

// ------------------------------------------------------------------ ETag side files, root, LRU eviction
static void side_path(const char *name, const char *ext, char *out, size_t n) { snprintf(out, n, "%s/%s%s", L.root, name, ext); }

static void etag_load(const char *path, char *out)
{
    char p[100];
    snprintf(p, sizeof(p), "%.80s.etag", path);
    char *b = file_load(p, ZB_LIB_ETAG_MAX, NULL);
    snprintf(out, ZB_LIB_ETAG_MAX + 1, "%s", b ? b : "");
    zb_free(b);
}
static void etag_save(const char *path, const char *et)
{
    char p[100];
    snprintf(p, sizeof(p), "%.80s.etag", path);
    if (et[0])
        file_write(p, et, strlen(et));
    else
        remove(p);
}
static void remove_cached(const char *path)
{
    remove(path);
    etag_save(path, "");
}

// stored: the text is root.json in the cache dir. The index itself is not kept in RAM (3 KB): a lookup scans the file.
static void root_apply(const char *buf, size_t n, bool fresh, bool stored)
{
    int schema = 0, blob = 0, cnt = zb_fmt_root_find(buf, n, 0, &schema, NULL, &blob);
    L.schema = schema;
    L.root_ok = cnt && stored;
    L.blob = cnt && blob >= 1; // a later version keeps b1/ or answers 404 (then JSON)
    if (!cnt) {
        if (schema > ZB_LIB_SCHEMA)
            ZB_LOGW(TAG, "library schema %d > %d: incompatible, generic mode", schema, ZB_LIB_SCHEMA);
        return;
    }
    ZB_LOGI(TAG, "root: %d manufacturers (%s)", cnt, fresh ? "new" : "unchanged");
}

// false only when the index is known and does not list the manufacturer
static bool root_lists(uint32_t manuf_hash)
{
    char path[80];
    side_path("root", ".json", path, sizeof(path));
    int n = 0;
    bool found = false;
    char *b = L.root_ok ? file_load(path, ZB_LIB_MAX_ROOT, &n) : NULL;
    int cnt = b ? zb_fmt_root_find(b, n, manuf_hash, NULL, &found, NULL) : 0;
    zb_free(b);
    return !cnt || found;
}

// GET index.json (If-None-Match). New content -> each cached manufacturer file is revalidated once on next use.
static void root_refresh(void)
{
    char path[80], et[ZB_LIB_ETAG_MAX + 1], et_new[ZB_LIB_ETAG_MAX + 1], url[ZB_LIB_URL_MAX + 32];
    side_path("root", ".json", path, sizeof(path));
    etag_load(path, et);
    snprintf(url, sizeof(url), "%s/index.json", L.url);
    size_t len = 0;
    char *b = NULL;
    int st = http_get(url, et, et_new, ZB_LIB_MAX_ROOT, &b, &len);
    L.reqs++;
    ZB_LOGI(TAG, "GET %s%s -> %d (%u B)", url, et[0] ? " (If-None-Match)" : "", st, (unsigned)len);
    int schema = 0;
    bool usable = st == 304 || (st == 200 && b && (zb_fmt_root_find(b, len, 0, &schema, NULL, NULL) || schema > ZB_LIB_SCHEMA));
    L.index_http = st > 0 ? st : 0;
    if (usable) {
        if (L.index_fails) {
            zb_mutex_lock(L.mtx);
            zb_neg_clear(&L.neg);
            zb_mutex_unlock(L.mtx);
            L.gen++; // devices without a description are looked up again
        }
        L.index_fails = 0;
    } else if (++L.index_fails == ZB_LIB_WARN_FAILS)
        ZB_LOGW(TAG, "no device library at %s (index.json: %d): new devices get no description, check the library URL", L.url, st);
    L.no_index = !usable && st > 0 && st < 500;
    // unusable: 30 s, 1, 2 .. 32 minutes, then every hour
    uint32_t retry = L.index_fails && L.index_fails < 8 ? 30u << (L.index_fails - 1) : 3600u;
    L.index_due = now_s() + (usable ? ZB_LIB_INDEX_TTL_S : retry);
    if (st == 200 && usable) {
        L.cond = ZB_LIB_COND_OK;
        bool stored = file_write(path, b, len);
        if (stored) // else the old copy keeps its old ETag
            etag_save(path, et_new);
        L.reval_gen++;
        L.n_reval_done = 0;
        root_apply(b, len, true, stored);
    } else {
        if (st == 304)
            L.cond = ZB_LIB_COND_OK;
        else if (st < 0 || st >= 500)
            L.cond = ZB_LIB_COND_ERROR;
        if (!L.root_ok) { // 304 or offline: the cached copy
            zb_free(b);
            int n = 0;
            if ((b = file_load(path, ZB_LIB_MAX_ROOT, &n)))
                root_apply(b, n, false, true);
        }
    }
    zb_free(b);
}

static void remove_desc(uint32_t hash) // both forms
{
    char p[100];
    path_of(hash, "xzd", p, sizeof(p));
    remove(p);
    path_of(hash, "json", p, sizeof(p));
    remove_cached(p);
}

// LRU over <hash>.xzd / .json descriptions in the cache dir (atime = mtime, refreshed on use); pinned = joined devices
static void evict(size_t need) // need: also until a file of that size fits (0 = cache limits only)
{
    zb_lru_ent_t *ents = zb_malloc((ZB_LIB_MAX_FILES + 8) * sizeof(*ents)); // 8 KB, only during the scan
    DIR *dir = ents ? opendir(L.root) : NULL;
    if (!dir) { // out of memory: the next download tries again
        zb_free(ents);
        return;
    }
    zb_lru_t lru;
    zb_lru_init(&lru, ents, ZB_LIB_MAX_FILES + 8);
    struct dirent *de;
    char p[100];
    while ((de = readdir(dir))) {
        uint32_t h;
        char hs[9];
        size_t l = strlen(de->d_name);
        snprintf(hs, sizeof(hs), "%.8s", de->d_name);
        if (l < 12 || (strcmp(de->d_name + 8, ".xzd") && strcmp(de->d_name + 8, ".json")) || zb_fmt_hash_parse(hs, &h))
            continue;
        snprintf(p, sizeof(p), "%s/%.13s", L.root, de->d_name);
        struct stat st;
        if (!stat(p, &st))
            zb_lru_upsert(&lru, h, st.st_size, (uint32_t)st.st_mtime);
    }
    closedir(dir);
    while (lru.n && (zb_lru_bytes(&lru) > ZB_LIB_MAX_BYTES || lru.n > ZB_LIB_MAX_FILES || (need && !zb_fs_room(need, ZB_FS_RESERVE_CACHE)))) {
        int v = zb_lru_victim(&lru, L.keep, L.n_keep);
        if (v < 0)
            break;
        ZB_LOGI(TAG, "evict %08lx (%lu B, cache %lu B)", (unsigned long)lru.e[v].hash, (unsigned long)lru.e[v].size, (unsigned long)zb_lru_bytes(&lru));
        remove_desc(lru.e[v].hash);
        zb_lru_remove(&lru, v);
    }
    zb_free(ents);
}

// manufacturer files m_<hash>.json: at most ZB_LIB_MANUF_FILES, least recently used goes first
static void manuf_prune(void)
{
    for (;;) {
        DIR *dir = opendir(L.root);
        if (!dir)
            return;
        struct dirent *de;
        char p[100], old[100] = "";
        time_t oldest = 0;
        int n = 0;
        while ((de = readdir(dir))) {
            if (strncmp(de->d_name, "m_", 2) || strlen(de->d_name) != 15 || strcmp(de->d_name + 10, ".json"))
                continue;
            snprintf(p, sizeof(p), "%s/%.15s", L.root, de->d_name);
            struct stat st;
            if (stat(p, &st))
                continue;
            n++;
            if (!old[0] || st.st_mtime < oldest) {
                oldest = st.st_mtime;
                snprintf(old, sizeof(old), "%s", p);
            }
        }
        closedir(dir);
        if (n <= ZB_LIB_MANUF_FILES || !old[0])
            return;
        ZB_LOGI(TAG, "evict %s", old);
        remove_cached(old);
    }
}

static void touch_file(const char *path)
{
    struct utimbuf t = {.actime = time(NULL), .modtime = time(NULL)};
    utime(path, &t);
}

// ------------------------------------------------------------------ chain: manufacturer file -> description
// Level 2: m/<fnv(lower(manuf))>.json -> content hash of model, else (any) of "" = any model of manuf;
// *model is set to the matched one. ESP_OK / NOT_FOUND (not listed, 404, filtered by the root) /
// INVALID_RESPONSE / ESP_FAIL (transport, retry).
static esp_err_t manuf_lookup(const char *manuf, const char **model, bool any, uint32_t *ch)
{
    uint32_t mh = zb_lib_manuf_hash(manuf);
    if (!root_lists(mh))
        return ESP_ERR_NOT_FOUND; // not in the root index: no request
    char hs[9], path[80], url[ZB_LIB_URL_MAX + 32], et[ZB_LIB_ETAG_MAX + 1] = "", et_new[ZB_LIB_ETAG_MAX + 1];
    zb_lib_hash_str(mh, hs);
    snprintf(path, sizeof(path), "%s/m_%s.json", L.root, hs);
    int n = 0;
    char *b = file_load(path, ZB_LIB_MAX_MANUF, &n);
    bool reval = L.reval_gen > 0; // once per root change, also not again right after a download
    for (int q = 0; reval && q < L.n_reval_done; q++)
        reval = L.reval_done[q] != mh;
    if (reval && L.n_reval_done < 64)
        L.reval_done[L.n_reval_done++] = mh;
    reval = reval && b;
    if (!b || reval) {
        if (reval)
            etag_load(path, et);
        snprintf(url, sizeof(url), "%s/m/%s.json", L.url, hs);
        char *nb = NULL;
        size_t len = 0;
        int st = http_get(url, et, et_new, ZB_LIB_MAX_MANUF, &nb, &len);
        L.reqs++;
        ZB_LOGI(TAG, "GET %s%s -> %d (%u B)", url, et[0] ? " (If-None-Match)" : "", st, (unsigned)len);
        if (st < 0 || st >= 500) {
            L.cond = ZB_LIB_COND_ERROR;
            zb_free(nb);
            if (!b)
                return ESP_FAIL; // else offline: the cached copy is still good
        } else {
            L.cond = ZB_LIB_COND_OK;
            if (st == 404 && L.no_index) { // not an answer of a library: "unknown", not "missing", and the cached file stays
                zb_free(nb);
                if (!b)
                    return ESP_ERR_INVALID_RESPONSE;
            } else if (st == 404) {
                zb_free(b);
                zb_free(nb);
                remove_cached(path);
                return ESP_ERR_NOT_FOUND;
            } else if (st == 200 && nb) {
                zb_free(b);
                b = nb;
                n = (int)len;
                if (file_write(path, b, n))
                    etag_save(path, et_new);
                manuf_prune();
            } else {
                zb_free(nb);
                if (st != 304 && !b)
                    return ESP_ERR_INVALID_RESPONSE;
            }
        }
    } else
        touch_file(path);
    int r = zb_fmt_manuf_find(b, n, manuf, *model, ch);
    if (r == ZB_FMT_E_MISMATCH && any && (*model)[0] && (r = zb_fmt_manuf_find(b, n, manuf, "", ch)) == ZB_FMT_OK)
        *model = "";
    zb_free(b);
    if (r == ZB_FMT_E_JSON) {
        remove_cached(path);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return r == ZB_FMT_OK ? ESP_OK : ESP_ERR_NOT_FOUND;
}

// Level 3, content-addressed (never changes): b1/<ch>.xzd, the binary form that stays in RAM as it is, or d/<ch>.json,
// converted here (its cJSON tree must fit into the memory). Cached as <hash of manuf+model>.xzd, which contains ch;
// another ch in the manufacturer file = new content. A .json with a side file "c<ch>" is from before v0.5.0.
static esp_err_t desc_download(const char *dir, const char *ext, uint32_t ch, size_t cap, char **b, size_t *len)
{
    char hs[9], url[ZB_LIB_URL_MAX + 32], et[ZB_LIB_ETAG_MAX + 1];
    zb_lib_hash_str(ch, hs);
    snprintf(url, sizeof(url), "%s/%s/%s.%s", L.url, dir, hs, ext);
    int st = http_get(url, NULL, et, cap, b, len);
    L.reqs++;
    ZB_LOGI(TAG, "GET %s -> %d (%u B)", url, st, (unsigned)*len);
    L.cond = st < 0 || st >= 500 ? ZB_LIB_COND_ERROR : ZB_LIB_COND_OK;
    if (st == 200 && *b)
        return ESP_OK;
    zb_free(*b);
    *b = NULL;
    return L.cond == ZB_LIB_COND_ERROR ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE; // 404 = library inconsistent
}

// JSON text (freed here) -> description
static esp_err_t desc_convert(char *b, size_t n, const char *manuf, const char *model, zb_desc_t **d)
{
    int err = 0;
    size_t tree = zb_fmt_tree_size(b, n);
    bool room = zb_heap_room(tree);
    if (!room)
        ZB_LOGW(TAG, "%s/%s: not enough memory (%u B needed), generic mode", manuf, model, (unsigned)tree);
    *d = room ? zb_fmt_desc_parse(b, n, manuf, model, &err) : NULL;
    zb_free(b);
    if (!room || err == ZB_FMT_E_NOMEM)
        return ESP_ERR_NO_MEM;
    if (!*d)
        ZB_LOGW(TAG, "%s/%s: parse error %d", manuf, model, err);
    return *d ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t desc_get(job_t *j, const char *manuf, const char *model, uint32_t ch)
{
    char path[80], json[80], side[ZB_LIB_ETAG_MAX + 1], want[12], hs[9];
    uint32_t id = zb_lib_hash(manuf, model);
    path_of(id, "xzd", path, sizeof(path));
    path_of(id, "json", json, sizeof(json));
    zb_lib_hash_str(ch, hs);
    snprintf(want, sizeof(want), "c%s", hs);
    int n = 0;
    size_t len = 0;
    const char *from = "cache";
    char *b = file_load(path, ZB_LIB_MAX_BLOB, &n);
    zb_desc_t *d = b ? zb_blob_open(b, n, &ch, manuf, model, NULL) : NULL; // NULL: other content or damaged
    bool cached = d != NULL;
    esp_err_t r = ESP_ERR_NOT_FOUND;
    if (!d) {
        etag_load(json, side);
        if (!strcmp(side, want) && (b = file_load(json, ZB_LIB_MAX_DESC, &n)))
            r = desc_convert(b, n, manuf, model, &d);
        if (r == ESP_ERR_NO_MEM && !L.blob)
            return r;
    }
    if (!d && L.blob) {
        r = desc_download("b1", "xzd", ch, ZB_LIB_MAX_BLOB, &b, &len);
        if (r == ESP_FAIL)
            return r;
        d = r == ESP_OK ? zb_blob_open(b, len, &ch, manuf, model, NULL) : NULL;
        if (!d)
            ZB_LOGW(TAG, "b1/%s.xzd unusable, using the JSON form", hs);
        from = "downloaded";
    }
    if (!d) {
        r = desc_download("d", "json", ch, ZB_LIB_MAX_DESC, &b, &len);
        if (r == ESP_OK && zb_lib_text_hash(b, len) != ch) {
            zb_free(b);
            r = ESP_ERR_INVALID_RESPONSE;
        } else if (r == ESP_OK)
            r = desc_convert(b, len, manuf, model, &d);
        if (!d)
            return r;
        from = "downloaded, converted";
    }
    if (!cached) {
        if (!zb_fs_room(d->blob_len, ZB_FS_RESERVE_CACHE)) // before the write: make room with the least recently used ones
            evict(d->blob_len);
        if (file_write(path, (const char *)d->blob, d->blob_len))
            remove_cached(json);
        else
            ZB_LOGW(TAG, "cache write %s failed", path);
        evict(0);
    } else
        touch_file(path);
    ZB_LOGI(TAG, "%08lx: %s \"%s\" (%s) via %s/%s", (unsigned long)j->hash, from, d->text, d->vendor,
            manuf[0] ? manuf : "*", model[0] ? model : "*");
    return ram_put(j->hash, d) ? ESP_OK : ESP_ERR_INVALID_STATE; // final: generic mode
}

// ------------------------------------------------------------------ external converters
// homed DeviceList: the external dir is searched before the library; files in name order, first file with a matching
// record wins. Read on every lookup (no cache: a file put with /fs/put is used by the next interview / lookup).
static int ext_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static int ext_list(char names[][33])
{
    DIR *dir = L.ext[0] ? opendir(L.ext) : NULL;
    int n = 0;
    struct dirent *de;
    while (dir && (de = readdir(dir)) && n < ZB_LIB_EXT_FILES) {
        size_t l = strlen(de->d_name);
        if (l > 5 && l < 33 && !strcmp(de->d_name + l - 5, ".json"))
            memcpy(names[n++], de->d_name, l + 1); // l < 33 checked above
    }
    if (dir)
        closedir(dir);
    qsort(names, (size_t)n, 33, ext_cmp);
    return n;
}

static uint32_t ext_signature(void)
{
    char names[ZB_LIB_EXT_FILES][33], path[136];
    int n = ext_list(names);
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) {
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", L.ext, names[i]);
        uint32_t v[2] = {0, 0};
        if (!stat(path, &st)) {
            v[0] = (uint32_t)st.st_size;
            v[1] = (uint32_t)st.st_mtime;
        }
        h = (h ^ zb_lib_text_hash(names[i], strlen(names[i]))) * 16777619u;
        h = (h ^ zb_lib_text_hash((const char *)v, sizeof(v))) * 16777619u;
    }
    return h;
}

// a new, changed or removed external file: every description is looked up again (RAM table and "missing" dropped)
static void ext_check(void)
{
    uint32_t sig = ext_signature();
    if (sig == L.ext_sig)
        return;
    L.ext_sig = sig;
    zb_mutex_lock(L.mtx);
    zb_neg_clear(&L.neg);
    for (int i = 0; i < L.ram_cap; i++)
        if (L.ram[i].d) {
            unref(L.ram[i].d);
            L.ram[i].d = NULL;
        }
    zb_mutex_unlock(L.mtx);
    ZB_LOGI(TAG, "external converters changed (%s)", L.ext);
}

static esp_err_t ext_get(job_t *j)
{
    char names[ZB_LIB_EXT_FILES][33], path[136];
    int n = ext_list(names);
    for (int i = 0; i < n; i++) {
        snprintf(path, sizeof(path), "%s/%s", L.ext, names[i]);
        int len = 0, err = 0;
        char *b = file_load(path, ZB_LIB_MAX_DESC, &len);
        if (!b) {
            ZB_LOGW(TAG, "%s: unreadable or over %d bytes", path, ZB_LIB_MAX_DESC);
            continue;
        }
        size_t tree = 2 * zb_fmt_tree_size(b, len); // the file + the converted record
        if (!zb_heap_room(tree)) {
            ZB_LOGW(TAG, "%s: not enough memory (%u B needed), split the file", path, (unsigned)tree);
            zb_free(b);
            return ESP_ERR_NO_MEM;
        }
        names[i][strlen(names[i]) - 5] = 0; // vendor = file name without .json (dbgen)
        zb_desc_t *d = zb_homed_parse(b, (size_t)len, j->manuf, j->model, names[i], &err);
        zb_free(b);
        if (!d) {
            if (err != ZB_FMT_E_MISMATCH)
                ZB_LOGW(TAG, "%s: parse error %d", path, err);
            continue;
        }
        d->external = true;
        ZB_LOGI(TAG, "%08lx: external %s \"%s\"", (unsigned long)j->hash, path, d->text);
        return ram_put(j->hash, d) ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    return ESP_ERR_NOT_FOUND;
}

// ------------------------------------------------------------------ one job
// Lookup order as homed: exact (manuf, model), manuf with any model, model with any manufacturer.
// Returns ESP_OK / NOT_FOUND / INVALID_RESPONSE (final) or ESP_FAIL (transport, retry).
static esp_err_t fetch(job_t *j)
{
    if (j->hash != zb_lib_hash(j->manuf, j->model) || (!j->manuf[0] && !j->model[0]))
        return ESP_ERR_NOT_FOUND; // only a hash: the chain needs the names
    esp_err_t er = ext_get(j);
    if (er != ESP_ERR_NOT_FOUND)
        return er;
    if (!L.url[0]) // no library URL = external converters only, else generic mode (D5)
        return ESP_ERR_INVALID_STATE;
    if (L.schema > ZB_LIB_SCHEMA)
        return ESP_ERR_NOT_SUPPORTED;
    // one manufacturer file answers (manuf, model) and (manuf, any); then the group "" answers (any, model)
    const char *im[2] = {j->manuf, ""};
    int nc = j->manuf[0] && j->model[0] ? 2 : 1;
    esp_err_t res = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < nc; i++) {
        uint32_t ch;
        const char *model = j->model;
        esp_err_t r = manuf_lookup(im[i], &model, i == 0, &ch);
        if (r == ESP_OK)
            r = desc_get(j, im[i], model, ch);
        if (r == ESP_OK || r == ESP_FAIL)
            return r;
        if (r != ESP_ERR_NOT_FOUND)
            res = r;
    }
    return res;
}

static void done(uint32_t hash, esp_err_t r)
{
    const zb_desc_t *d = NULL;
    if (r == ESP_OK)
        d = zb_lib_get(hash);
    if (L.cfg.on_done)
        L.cfg.on_done(hash, r, d, L.cfg.ctx);
    if (d)
        zb_lib_release(d);
}

static bool work_due(uint32_t now) // under mtx
{
    if (L.url[0] && (int32_t)(now - L.index_due) >= 0)
        return true;
    for (int i = 0; i < JOBS; i++)
        if (L.jobs[i].hash && (int32_t)(now - L.jobs[i].due) >= 0)
            return true;
    return false;
}

// The task exists only while there is work, and IDLE_S longer: its stack is internal RAM.
#define IDLE_S 5
static void lib_task(void *arg);
static void task_start(void) // under mtx
{
    static bool failed;
    if (L.task || !L.run)
        return;
    L.task = zb_task("zb_lib", lib_task, NULL, 6144, 3);
    if (!L.task && !failed)
        ZB_LOGW(TAG, "no memory for the task, trying again");
    failed = !L.task;
}

void zb_lib_tick(void)
{
    if (!L.run)
        return;
    zb_mutex_lock(L.mtx);
    if (!L.task && work_due(now_s()))
        task_start();
    zb_mutex_unlock(L.mtx);
}

static void lib_task(void *arg)
{
    (void)arg;
    static uint32_t last_req; // over the end of the task: the gap between requests stays
    uint32_t busy = now_s();
    // no work buffer: every level allocates exactly its file (root ~5 KB, manufacturer < 12 KB, description) and frees it
    for (;;) {
        zb_sem_take(L.wake, 1000);
        zb_mutex_lock(L.mtx);
        if (work_due(now_s()))
            busy = now_s();
        else if (now_s() - busy >= IDLE_S) {
            L.task = false; // decided under the lock: a request after this starts a new task
            zb_mutex_unlock(L.mtx);
            break;
        }
        zb_mutex_unlock(L.mtx);
        if (L.url[0] && (int32_t)(now_s() - L.index_due) >= 0)
            root_refresh();
        bool ext_checked = false;
        for (;;) {
            job_t j;
            int idx = -1;
            uint32_t now = now_s();
            zb_mutex_lock(L.mtx);
            for (int i = 0; i < JOBS; i++)
                if (L.jobs[i].hash && (int32_t)(now - L.jobs[i].due) >= 0) {
                    idx = i;
                    const char *m = L.jobs[i].names, *n = m + strlen(m) + 1;
                    j.hash = L.jobs[i].hash;
                    snprintf(j.manuf, sizeof(j.manuf), "%s", m);
                    snprintf(j.model, sizeof(j.model), "%s", n);
                    break;
                }
            zb_mutex_unlock(L.mtx);
            if (idx < 0)
                break;
            if (!ext_checked) { // once per wake-up with work
                ext_check();
                ext_checked = true;
            }
            esp_err_t r;
            if (ram_find(j.hash))
                r = ESP_OK;
            else if (zb_neg_has(&L.neg, j.hash, now))
                r = ESP_ERR_NOT_FOUND;
            else {
                uint32_t reqs = L.reqs;
                if (L.url[0] && zb_ms() - last_req < ZB_LIB_REQ_GAP_S * 1000u)
                    zb_sleep(ZB_LIB_REQ_GAP_S * 1000u);
                r = fetch(&j);
                if (L.reqs != reqs)
                    last_req = zb_ms();
            }
            zb_mutex_lock(L.mtx);
            if (r == ESP_FAIL || r == ESP_ERR_NO_MEM) {
                L.jobs[idx].fails++;
                L.jobs[idx].due = now + zb_fmt_backoff_s(L.jobs[idx].fails);
            } else {
                L.jobs[idx].hash = 0;
                zb_free(L.jobs[idx].names);
                L.jobs[idx].names = NULL;
            }
            if (r == ESP_ERR_NOT_FOUND)
                zb_neg_add(&L.neg, j.hash, now);
            zb_mutex_unlock(L.mtx);
            if (r != ESP_OK && r != ESP_ERR_NOT_FOUND)
                ZB_LOGW(TAG, "%08lx: %s", (unsigned long)j.hash, esp_err_to_name(r));
            done(j.hash, r);
        }
    }
    zb_task_exit();
}

// ------------------------------------------------------------------ API
esp_err_t zb_lib_init(const zb_lib_cfg_t *cfg)
{
    if (L.run)
        return ESP_ERR_INVALID_STATE;
    zb_fmt_set_alloc(zb_malloc, zb_free); // parsed descriptions and the root index: PSRAM when present
    if (!L.ram) {
        L.ram = zb_calloc(ZB_LIB_RAM_MAX, sizeof(*L.ram));
        L.ram_cap = L.ram ? ZB_LIB_RAM_MAX : 0;
    }
    if (!L.jobs)
        L.jobs = zb_calloc(JOBS, sizeof(*L.jobs));
    if (!L.neg_st)
        L.neg_st = zb_calloc(NEG_MAX, sizeof(*L.neg_st));
    if (!L.ram || !L.jobs || !L.neg_st)
        return ESP_ERR_NO_MEM; // not running: requests are refused, no mutex yet
    L.cfg = *cfg;
    snprintf(L.url, sizeof(L.url), "%s", cfg->url ? cfg->url : "");
    size_t ul = strlen(L.url);
    while (ul && L.url[ul - 1] == '/')
        L.url[--ul] = 0;
    snprintf(L.root, sizeof(L.root), "%s", cfg->root ? cfg->root : ZB_LIB_CACHE_DIR);
    snprintf(L.ext, sizeof(L.ext), "%s", cfg->ext ? cfg->ext : "");
    if (L.ext[0])
        mkdir(L.ext, 0755);
    L.ext_sig = ext_signature();
    for (char *p = L.root + 1; *p; p++) // mkdir -p
        if (*p == '/') {
            *p = 0;
            mkdir(L.root, 0755);
            *p = '/';
        }
    mkdir(L.root, 0755);
    char old[96]; // index of the dropped per-model layout (its description files fail to parse and are replaced)
    snprintf(old, sizeof(old), "%s/index.json", L.root);
    remove_cached(old);
    zb_neg_init(&L.neg, L.neg_st, NEG_MAX);
    L.mtx = zb_mutex_new();
    L.wake = zb_sem_new();
    L.cond = L.url[0] ? ZB_LIB_COND_OK : ZB_LIB_COND_OFF;
    L.index_due = now_s();
    L.run = true;
    ZB_LOGI(TAG, "url \"%s\", cache %s, external %s", L.url, L.root, L.ext[0] ? L.ext : "-");
    zb_lib_tick();
    return ESP_OK;
}

void zb_lib_set_url(const char *url)
{
    if (!L.mtx)
        return;
    zb_mutex_lock(L.mtx);
    snprintf(L.url, sizeof(L.url), "%s", url ? url : "");
    zb_neg_clear(&L.neg);
    L.index_due = now_s();
    L.cond = L.url[0] ? ZB_LIB_COND_OK : ZB_LIB_COND_OFF;
    L.index_fails = 0;
    L.index_http = 0;
    L.no_index = false;
    for (int i = 0; i < JOBS; i++) // waiting for the old server: now
        L.jobs[i].due = L.index_due;
    L.gen++;
    if (L.url[0])
        task_start();
    zb_mutex_unlock(L.mtx);
    zb_sem_give(L.wake);
}

uint32_t zb_lib_gen(void) { return L.gen; }
#ifdef ZB_HOST
bool zb_lib_test_task(void) { return L.task; }
#endif

const char *zb_lib_cond_str(zb_lib_cond_t c)
{
    static const char *const s[] = {"off", "ok", "error", "noIndex"};
    return s[c <= ZB_LIB_COND_NO_INDEX ? c : ZB_LIB_COND_ERROR];
}

void zb_lib_keep(const uint32_t *hashes, size_t n)
{
    if (!L.mtx)
        return;
    zb_mutex_lock(L.mtx);
    if (n > ZB_LIB_KEEP_MAX)
        n = ZB_LIB_KEEP_MAX;
    if (n > L.keep_cap) { // grows with the number of devices
        uint32_t *k = zb_malloc((n + 16) * sizeof(uint32_t));
        if (k) {
            zb_free(L.keep);
            L.keep = k;
            L.keep_cap = n + 16;
        } else
            n = L.keep_cap;
    }
    L.n_keep = n;
    if (n)
        memcpy(L.keep, hashes, n * sizeof(uint32_t));
    zb_mutex_unlock(L.mtx);
}

void zb_lib_status(zb_lib_stat_t *st)
{
    memset(st, 0, sizeof(*st));
    st->cond = L.cond == ZB_LIB_COND_OK && L.index_fails ? ZB_LIB_COND_ERROR : L.cond;
    if (L.no_index && L.cond != ZB_LIB_COND_OFF)
        st->cond = ZB_LIB_COND_NO_INDEX;
    st->http = L.index_http;
    st->fails = L.index_fails;
    st->schema = L.schema ? L.schema : ZB_LIB_SCHEMA;
    st->reqs = L.reqs;
    st->neg = L.neg.n;
    if (!L.mtx)
        return;
    zb_mutex_lock(L.mtx); // the table may be replaced by ram_grow()
    for (int i = 0; i < L.ram_cap; i++)
        st->cached += L.ram[i].d != NULL;
    zb_mutex_unlock(L.mtx);
}

esp_err_t zb_lib_request(uint32_t hash, const char *manuf, const char *model)
{
    if (!L.run)
        return ESP_ERR_INVALID_STATE;
    zb_mutex_lock(L.mtx);
    int free_i = -1;
    for (int i = 0; i < JOBS; i++) {
        if (L.jobs[i].hash == hash) {
            zb_mutex_unlock(L.mtx);
            return ESP_OK;
        }
        if (!L.jobs[i].hash && free_i < 0)
            free_i = i;
    }
    if (free_i < 0) {
        zb_mutex_unlock(L.mtx);
        return ESP_ERR_NO_MEM;
    }
    job_ent_t *j = &L.jobs[free_i];
    int ml = (int)strnlen(manuf ? manuf : "", ZB_LIB_MANUF_MAX), nl = (int)strnlen(model ? model : "", ZB_LIB_MODEL_MAX);
    j->names = zb_malloc((size_t)(ml + nl + 2));
    if (!j->names) {
        zb_mutex_unlock(L.mtx);
        return ESP_ERR_NO_MEM;
    }
    memcpy(j->names, manuf ? manuf : "", ml);
    j->names[ml] = 0;
    memcpy(j->names + ml + 1, model ? model : "", nl);
    j->names[ml + 1 + nl] = 0;
    j->fails = 0;
    j->due = now_s();
    j->hash = hash;
    task_start(); // on failure zb_lib_tick() tries again
    zb_mutex_unlock(L.mtx);
    zb_sem_give(L.wake);
    return ESP_OK;
}

const zb_desc_t *zb_lib_get(uint32_t hash)
{
    if (!L.mtx)
        return NULL;
    zb_mutex_lock(L.mtx);
    ram_ent_t *e = ram_find(hash);
    zb_desc_t *d = e ? e->d : NULL;
    if (d)
        d->refs++;
    zb_mutex_unlock(L.mtx);
    return d;
}

void zb_lib_hold(const zb_desc_t *cd)
{
    zb_mutex_lock(L.mtx);
    ((zb_desc_t *)cd)->refs++;
    zb_mutex_unlock(L.mtx);
}

void zb_lib_release(const zb_desc_t *cd)
{
    if (!cd)
        return;
    zb_mutex_lock(L.mtx);
    unref((zb_desc_t *)cd);
    zb_mutex_unlock(L.mtx);
}

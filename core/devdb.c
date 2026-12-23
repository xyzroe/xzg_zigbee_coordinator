// Device database: in-memory table (PSRAM) + one JSON file per device (D7). Owned by the zb_core task.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "zb_core_int.h"
#include "zb_lib.h"

static const char *TAG = "zb_db";
void zb_lib_release(const zb_desc_t *d) __attribute__((weak)); // optional
static zb_device_t **s_dev;
static uint16_t s_max, s_n, s_skipped; // s_skipped: records left on the flash at load (limit)
#define ZB_DEVDB_CAP 400 // D10 upper bound of maxDevices
static char s_dir[128];

void zb_ieee_str(uint64_t ieee, char out[17]) { snprintf(out, 17, "%016llx", (unsigned long long)ieee); }

bool zb_ieee_parse(const char *s, uint64_t *out)
{
    if (!s)
        return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    uint64_t v = 0;
    int n = 0;
    for (; *s; s++) {
        if (*s == ':' || *s == '-')
            continue;
        int c = *s;
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0 || ++n > 16)
            return false;
        v = (v << 4) | d;
    }
    if (n != 16)
        return false;
    *out = v;
    return true;
}

static void mkdirs(const char *path)
{
    char p[128];
    snprintf(p, sizeof(p), "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(p, 0755);
            *c = '/';
        }
    mkdir(p, 0755);
}

void zb_devdb_set_max(uint16_t max_devices)
{
    s_max = max_devices < 1 ? 1 : max_devices > ZB_DEVDB_CAP ? ZB_DEVDB_CAP : max_devices;
}

void zb_devdb_init(const char *dir, uint16_t max_devices)
{
    snprintf(s_dir, sizeof(s_dir), "%s/dev", dir);
    mkdirs(s_dir);
    s_max = max_devices ? max_devices : 150;
    s_dev = zb_calloc(ZB_DEVDB_CAP, sizeof(*s_dev)); // capacity for the largest maxDevices: the limit changes live

    s_n = s_skipped = 0;
}

int zb_dev_count(void) { return s_n; }
int zb_devdb_skipped(void) { return s_skipped; }
zb_device_t *zb_dev_at(int i) { return (i >= 0 && i < s_n) ? s_dev[i] : NULL; }

zb_device_t *zb_dev_find(uint64_t ieee)
{
    for (int i = 0; i < s_n; i++)
        if (s_dev[i]->ieee == ieee)
            return s_dev[i];
    return NULL;
}

zb_device_t *zb_dev_find_nwk(uint16_t nwk)
{
    for (int i = 0; i < s_n; i++)
        if (s_dev[i]->nwk == nwk && !s_dev[i]->removed)
            return s_dev[i];
    return NULL;
}

static void path_for(uint64_t ieee, char *p, size_t n, const char *suffix);
static zb_device_t *load_file(const char *path);
static void dev_free(zb_device_t *d);

bool zb_devdb_on_flash(uint64_t ieee)
{
    char p[160];
    struct stat st;
    path_for(ieee, p, sizeof(p), "");
    return !stat(p, &st);
}

zb_device_t *zb_devdb_add(uint64_t ieee, uint16_t nwk)
{
    zb_device_t *d = zb_dev_find(ieee);
    if (d)
        return d;
    if (!s_dev || s_n >= s_max)
        return NULL;
    if (s_skipped && zb_devdb_on_flash(ieee)) { // not loaded at start (limit), there is room now: its record, not a new one
        char p[160];
        path_for(ieee, p, sizeof(p), "");
        d = load_file(p);
        if (d && d->ieee == ieee) {
            s_skipped--;
            d->active = true;
            s_dev[s_n++] = d;
            return d;
        }
        if (d)
            dev_free(d);
    }
    d = zb_calloc(1, sizeof(*d));
    if (!d)
        return NULL;
    d->ieee = ieee;
    d->nwk = nwk;
    d->interview = ZB_IV_NEW;
    d->joined = zb_unix();
    d->active = true;
    s_dev[s_n++] = d;
    return d;
}

void zb_dev_free_eps(zb_device_t *d)
{
    for (int i = 0; i < d->n_ep; i++) {
        zb_free(d->ep[i].in);
        zb_free(d->ep[i].out);
        zb_free(d->ep[i].grp);
    }
    zb_free(d->ep);
    d->ep = NULL;
    d->n_ep = 0;
}

// Adds or updates an endpoint (the group list of a known endpoint is kept); returns it, NULL when out of memory.
zb_endpoint_t *zb_dev_set_ep(zb_device_t *d, uint8_t ep, uint16_t profile, uint16_t dev_id, const uint16_t *in, uint8_t n_in, const uint16_t *out, uint8_t n_out)
{
    zb_endpoint_t *e = NULL;
    for (int i = 0; i < d->n_ep; i++)
        if (d->ep[i].ep == ep)
            e = &d->ep[i];
    if (!e) {
        zb_endpoint_t *n = zb_calloc(d->n_ep + 1, sizeof(*n));
        if (!n)
            return NULL;
        if (d->n_ep)
            memcpy(n, d->ep, d->n_ep * sizeof(*n));
        zb_free(d->ep);
        d->ep = n;
        e = &d->ep[d->n_ep++];
    } else {
        zb_free(e->in);
        zb_free(e->out);
    }
    e->ep = ep;
    e->profile = profile;
    e->device_id = dev_id;
    e->n_in = n_in;
    e->n_out = n_out;
    e->in = n_in ? zb_malloc(n_in * 2) : NULL;
    e->out = n_out ? zb_malloc(n_out * 2) : NULL;
    if (e->in)
        memcpy(e->in, in, n_in * 2);
    if (e->out)
        memcpy(e->out, out, n_out * 2);
    return e;
}

static void path_for(uint64_t ieee, char *p, size_t n, const char *suffix)
{
    char s[17];
    zb_ieee_str(ieee, s);
    snprintf(p, n, "%s/%s.json%s", s_dir, s, suffix);
}

// ------------------------------------------------------------ atomic save of a record file
// zb_devdb_save(), groups.c: the record is written to <path>.tmp, flushed to the storage and renamed over <path>.
// lfs_rename() replaces an existing file in one directory commit, so after a power cut <path> is the old or the new
// record, never none (unlink() + rename() had a window without a record). A cut before the rename leaves <path>.tmp;
// it is finished or discarded at load by zb_file_recover(). The component never formats the filesystem.
#define ZB_REC_MAX 16384 // longest record file, as in load_file()
int zb_file_cut;        // host tests: step where the next zb_file_save() stops as after a power cut (ZB_CUT_*)

esp_err_t zb_file_save(const char *path, const char *data, size_t len)
{
    char t[192];
    snprintf(t, sizeof(t), "%s.tmp", path);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        ZB_LOGE(TAG, "open %s failed (%d)", t, errno);
        return ESP_FAIL;
    }
    if (zb_file_cut == ZB_CUT_CREATED) { // empty temporary file
        close(fd);
        return ESP_FAIL;
    }
    // in two parts, so that a test can cut in the middle of the data
    size_t half = len / 2;
    size_t w = write(fd, data, half);
    if (w == half && zb_file_cut == ZB_CUT_PARTIAL) { // cut off record, not flushed
        close(fd);
        return ESP_FAIL;
    }
    if (w == half)
        w += write(fd, data + half, len - half);
    if (w != len) {
        ZB_LOGE(TAG, "write %s failed (%d)", t, errno);
        close(fd);
        unlink(t);
        return ESP_FAIL;
    }
    int e = fsync(fd) ? -1 : 0; // on the flash the file is complete here
    if (close(fd))
        e = -1;
    if (e) { // LittleFS takes the data blocks at this point: out of space shows up here, not after the rename
        ZB_LOGE(TAG, "flush %s failed (%d)", t, errno);
        unlink(t);
        return ESP_FAIL;
    }
    if (zb_file_cut == ZB_CUT_SYNCED) // complete record in the temporary file, no rename
        return ESP_FAIL;
    if (rename(t, path)) {
        ZB_LOGE(TAG, "rename %s failed (%d)", t, errno); // the complete .tmp stays and is finished at the next load
        return ESP_FAIL;
    }
    return ESP_OK;
}

// A leftover <path>.tmp of a save that was cut before its rename. Its content is newer than <path>: when valid()
// accepts it, it is finished (renamed over <path>, complete or not there is nothing else), else it is discarded.
// <path> itself is never touched. 1 = finished, 0 = nothing to do, -1 = discarded, -2 = left as it is (error).
// data passed to valid() is NUL terminated, at most ZB_REC_MAX bytes.
int zb_file_recover(const char *path, bool (*valid)(const char *data, size_t len))
{
    char t[192];
    snprintf(t, sizeof(t), "%s.tmp", path);
    FILE *f = fopen(t, "rb");
    if (!f)
        return 0;
    char *b = zb_malloc(ZB_REC_MAX + 1);
    size_t r = b ? fread(b, 1, ZB_REC_MAX + 1, f) : 0;
    fclose(f);
    bool ok = false;
    if (b) {
        b[r] = 0;
        ok = r <= ZB_REC_MAX && valid(b, r);
        zb_free(b);
    }
    if (!ok) {
        if (unlink(t)) {
            ZB_LOGE(TAG, "delete %s failed (%d)", t, errno);
            return -2;
        }
        ZB_LOGW(TAG, "discarded incomplete %s", t);
        return -1;
    }
    if (rename(t, path)) {
        ZB_LOGE(TAG, "rename %s failed (%d)", t, errno);
        return -2;
    }
    ZB_LOGW(TAG, "finished %s", path);
    return 1;
}

// ---- Zigbee groups of an endpoint (homed Endpoint::groups()) ----
bool zb_ep_group_has(const zb_endpoint_t *e, uint16_t id)
{
    for (int i = 0; e->grp && i < e->n_grp; i++)
        if (e->grp[i] == id)
            return true;
    return false;
}

void zb_ep_group_set(zb_endpoint_t *e, const uint16_t *ids, uint8_t n)
{
    zb_free(e->grp);
    e->grp = NULL;
    e->n_grp = 0;
    if (!n || !ids)
        return;
    e->grp = zb_malloc((size_t)n * 2);
    if (!e->grp)
        return;
    memcpy(e->grp, ids, (size_t)n * 2);
    e->n_grp = n;
}

int zb_ep_group_add(zb_endpoint_t *e, uint16_t id)
{
    if (zb_ep_group_has(e, id))
        return 1;
    uint16_t *n = zb_malloc(((size_t)e->n_grp + 1) * 2);
    if (!n)
        return -1;
    if (e->n_grp)
        memcpy(n, e->grp, (size_t)e->n_grp * 2);
    n[e->n_grp++] = id;
    zb_free(e->grp);
    e->grp = n;
    return 0;
}

int zb_ep_group_remove(zb_endpoint_t *e, uint16_t id)
{
    for (int i = 0; e->grp && i < e->n_grp; i++)
        if (e->grp[i] == id) {
            memmove(&e->grp[i], &e->grp[i + 1], (size_t)(e->n_grp - i - 1) * 2);
            if (!--e->n_grp)
                zb_ep_group_set(e, NULL, 0);
            return 1;
        }
    return 0;
}

// everything a record owns, then the record itself
static void dev_free(zb_device_t *d)
{
    zb_dev_free_eps(d);
    cJSON_Delete(d->options);
    cJSON_Delete(d->state);
    if (d->desc && zb_lib_release)
        zb_lib_release((const zb_desc_t *)d->desc); // else the description could never leave the RAM table
    zb_free(d);
}

void zb_devdb_remove(zb_device_t *d)
{
    zb_group_forget(d); // no running Groups cluster request may point at it any more
    char p[160], t[160];
    path_for(d->ieee, p, sizeof(p), "");
    path_for(d->ieee, t, sizeof(t), ".tmp");
    unlink(p);
    unlink(t); // a complete leftover of a cut save must not bring the device back at the next load
    for (int i = 0; i < s_n; i++)
        if (s_dev[i] == d) {
            memmove(&s_dev[i], &s_dev[i + 1], (s_n - i - 1) * sizeof(*s_dev));
            s_n--;
            break;
        }
    dev_free(d);
}

static cJSON *u16_array(const uint16_t *v, int n)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < n; i++)
        cJSON_AddItemToArray(a, cJSON_CreateNumber(v[i]));
    return a;
}

cJSON *zb_devdb_to_json(const zb_device_t *d)
{
    char s[17], h[9];
    cJSON *j = cJSON_CreateObject();
    zb_ieee_str(d->ieee, s);
    cJSON_AddStringToObject(j, "ieee", s);
    cJSON_AddNumberToObject(j, "nwk", d->nwk);
    cJSON_AddStringToObject(j, "name", d->name);
    cJSON_AddStringToObject(j, "manuf", d->manuf);
    cJSON_AddStringToObject(j, "model", d->model);
    cJSON_AddStringToObject(j, "fw", d->fw);
    if (d->version)
        cJSON_AddNumberToObject(j, "ver", d->version);
    cJSON_AddNumberToObject(j, "mc", d->manuf_code);
    cJSON_AddNumberToObject(j, "type", d->logical_type);
    cJSON_AddNumberToObject(j, "ps", d->power_source);
    cJSON_AddBoolToObject(j, "rx", d->rx_on_idle);
    cJSON_AddNumberToObject(j, "joined", d->joined);
    cJSON_AddNumberToObject(j, "iv", d->interview);
    snprintf(h, sizeof(h), "%08lx", (unsigned long)d->lib_hash);
    cJSON_AddStringToObject(j, "lib", d->lib_hash ? h : "");
    cJSON *eps = cJSON_AddArrayToObject(j, "ep");
    for (int i = 0; i < d->n_ep; i++) {
        const zb_endpoint_t *e = &d->ep[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ep", e->ep);
        cJSON_AddNumberToObject(o, "p", e->profile);
        cJSON_AddNumberToObject(o, "d", e->device_id);
        cJSON_AddItemToObject(o, "in", u16_array(e->in, e->n_in));
        cJSON_AddItemToObject(o, "out", u16_array(e->out, e->n_out));
        if (e->n_grp)
            cJSON_AddItemToObject(o, "g", u16_array(e->grp, e->n_grp)); // Zigbee groups of the endpoint
        cJSON_AddItemToArray(eps, o);
    }
    cJSON_AddItemToObject(j, "opt", d->options ? cJSON_Duplicate(d->options, 1) : cJSON_CreateObject());
    if (d->state && d->state->child) // last state, restored after a reboot 
        cJSON_AddItemToObject(j, "st", cJSON_Duplicate(d->state, 1));
    return j;
}

static int num(const cJSON *j, const char *k, int def)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    return cJSON_IsNumber(v) ? v->valueint : def;
}
static double numd(const cJSON *j, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}
static void str(const cJSON *j, const char *k, char *out, size_t n)
{
    const cJSON *v = cJSON_GetObjectItem(j, k);
    snprintf(out, n, "%s", cJSON_IsString(v) ? v->valuestring : "");
}
static uint8_t u16s(const cJSON *a, uint16_t *out, int max)
{
    int n = 0;
    const cJSON *x;
    cJSON_ArrayForEach(x, a) if (n < max && cJSON_IsNumber(x)) out[n++] = (uint16_t)x->valueint;
    return n;
}

bool zb_devdb_from_json(zb_device_t *d, const cJSON *j)
{
    char s[24];
    str(j, "ieee", s, sizeof(s));
    if (!zb_ieee_parse(s, &d->ieee))
        return false;
    d->nwk = num(j, "nwk", 0xFFFE);
    str(j, "name", d->name, sizeof(d->name));
    str(j, "manuf", d->manuf, sizeof(d->manuf));
    str(j, "model", d->model, sizeof(d->model));
    str(j, "fw", d->fw, sizeof(d->fw));
    d->version = (uint8_t)num(j, "ver", 0);
    d->manuf_code = num(j, "mc", 0);
    d->logical_type = num(j, "type", 2);
    d->power_source = num(j, "ps", 0);
    d->rx_on_idle = cJSON_IsTrue(cJSON_GetObjectItem(j, "rx"));
    d->joined = (uint32_t)numd(j, "joined");
    d->interview = num(j, "iv", ZB_IV_NEW);
    str(j, "lib", s, sizeof(s));
    d->lib_hash = s[0] ? (uint32_t)strtoul(s, NULL, 16) : 0;
    const cJSON *e;
    uint16_t in[64], out[64];
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(j, "ep"))
    {
        uint8_t ni = u16s(cJSON_GetObjectItem(e, "in"), in, 64), no = u16s(cJSON_GetObjectItem(e, "out"), out, 64);
        zb_endpoint_t *pe = zb_dev_set_ep(d, num(e, "ep", 1), num(e, "p", 0x104), num(e, "d", 0), in, ni, out, no);
        uint16_t gr[64];
        uint8_t ng = u16s(cJSON_GetObjectItem(e, "g"), gr, 64);
        if (pe && ng)
            zb_ep_group_set(pe, gr, ng);
    }
    const cJSON *opt = cJSON_GetObjectItem(j, "opt");
    if (cJSON_IsObject(opt) && opt->child)
        d->options = cJSON_Duplicate(opt, 1);
    const cJSON *st = cJSON_GetObjectItem(j, "st");
    if (cJSON_IsObject(st) && st->child)
        d->state = cJSON_Duplicate(st, 1);
    return true;
}

esp_err_t zb_devdb_save(const zb_device_t *d)
{
    char p[160];
    path_for(d->ieee, p, sizeof(p), "");
    cJSON *j = zb_devdb_to_json(d);
    char *txt = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!txt)
        return ESP_ERR_NO_MEM;
    size_t len = strlen(txt);
    if (!zb_fs_room(len, ZB_FS_RESERVE_DB)) { // the previous record stays
        ZB_LOGE(TAG, "%s not saved: filesystem full", p);
        cJSON_free(txt);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = zb_file_save(p, txt, len);
    cJSON_free(txt);
    return e;
}

// a record from its file content (NUL terminated, r bytes): NULL when it is not one
static zb_device_t *dev_from_text(const char *b, size_t r)
{
    (void)r;
    cJSON *j = cJSON_Parse(b);
    if (!j)
        return NULL;
    zb_device_t *d = zb_calloc(1, sizeof(*d));
    if (d && !zb_devdb_from_json(d, j)) {
        dev_free(d);
        d = NULL;
    }
    cJSON_Delete(j);
    return d;
}

static bool dev_ok(const char *b, size_t r) // = zb_file_recover(): is this a complete record?
{
    zb_device_t *d = dev_from_text(b, r);
    if (!d)
        return false;
    dev_free(d);
    return true;
}

static zb_device_t *load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > ZB_REC_MAX) {
        fclose(f);
        return NULL;
    }
    char *b = zb_malloc(n + 1);
    size_t r = b ? fread(b, 1, n, f) : 0;
    fclose(f);
    if (!b)
        return NULL;
    b[r] = 0;
    zb_device_t *d = dev_from_text(b, r);
    zb_free(b);
    return d;
}

int zb_devdb_load(void)
{
    struct dirent *de;
    char p[192], f[184];
    int bad = 0, fin = 0, disc = 0;
    // 1) a .tmp left by a save that lost power before its rename: finished over the record, or discarded
    DIR *dir = opendir(s_dir);
    if (!dir)
        return 0;
    while ((de = readdir(dir))) {
        size_t l = strlen(de->d_name);
        if (l < 11 || l - 4 > 40 || strcmp(de->d_name + l - 9, ".json.tmp"))
            continue;
        snprintf(p, sizeof(p), "%s/%.44s", s_dir, de->d_name);
        char name[44];
        snprintf(name, sizeof(name), "%.40s", de->d_name);
        name[l - 4] = 0; // without ".tmp"
        snprintf(f, sizeof(f), "%s/%s", s_dir, name);
        int r = zb_file_recover(f, dev_ok);
        if (r > 0)
            fin++;
        else if (r < 0)
            disc++;
    }
    closedir(dir);
    // 2) the records
    dir = opendir(s_dir);
    if (!dir)
        return 0;
    while ((de = readdir(dir))) {
        size_t l = strlen(de->d_name);
        if (l < 6 || strcmp(de->d_name + l - 5, ".json"))
            continue;
        if (l > 40)
            continue;
        if (s_n >= s_max) { // the limit protects the RAM: the record is not even parsed, its file is left as it is
            s_skipped++;
            continue;
        }
        snprintf(f, sizeof(f), "%s/%.40s", s_dir, de->d_name);
        zb_device_t *d = load_file(f);
        if (!d) {
            bad++;
            ZB_LOGW(TAG, "skip unreadable %s", de->d_name);
            continue;
        }
        if (zb_dev_find(d->ieee)) {
            dev_free(d);
            continue;
        }
        d->active = false; // until heard from
        s_dev[s_n++] = d;
    }
    closedir(dir);
    ZB_LOGI(TAG, "loaded %u devices (%d unreadable, %d finished, %d discarded)", s_n, bad, fin, disc);
    if (s_skipped)
        ZB_LOGW(TAG, "%u device records not loaded: device limit %u reached (the files stay)", s_skipped, s_max);
    return s_n;
}

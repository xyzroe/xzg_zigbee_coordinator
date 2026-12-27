// Host check of library/libclient.c (ddb chain root -> manufacturer -> description, external converters) against a
// running libserver (LIB=http://127.0.0.1:8099) that serves a dbgen.py output:
//   build/test_libclient <cache dir> [warm|json]      json = the library has no usable b1/: descriptions are converted from d/
// cold run (empty cache): every level is downloaded once; warm run (same cache dir, new process): root answers
// 304, manufacturer files and descriptions come from the cache -> exactly 1 request. make libclient
// Cold run also puts HOMEd files into <cache dir>.ext (external converters): they win over ddb, are picked up
// without a restart (also for a model that was "missing" before) and are removed again at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "zb_lib.h"
#include "zb_port.h"
extern size_t zb_host_heap; // port_posix.c
static int done_n; static esp_err_t last; static char text[80];
static void on_done(uint32_t h, esp_err_t r, const zb_desc_t *d, void *c)
{
    (void)h; (void)c;
    last = r;
    snprintf(text, sizeof(text), "%s", d ? d->text : "");
    done_n++;
}
static int wait1(void) { int n = done_n; for (int i = 0; i < 200 && done_n == n; i++) usleep(50000); return done_n > n; }
static int fail;
static void req(const char *m, const char *n, esp_err_t want)
{
    zb_lib_request(zb_lib_hash(m, n), m, n);
    if (!wait1() || last != want) { printf("FAIL %s/%s: %d (want %d)\n", m, n, last, want); fail++; }
    else printf("  %s/%s -> %s %s\n", m[0] ? m : "*", n, want == ESP_OK ? "ok" : "not found", text);
}
static size_t fs_free = 1024 * 1024;
static size_t get_free(void) { return fs_free; }
int main(int argc, char **argv)
{
    const char *url = getenv("LIB") ? getenv("LIB") : "http://127.0.0.1:8099";
    bool warm = argc > 2 && !strcmp(argv[2], "warm");
    bool json = argc > 2 && !strcmp(argv[2], "json");
    const char *root = argc > 1 ? argv[1] : "/tmp/zblibtest";
    char ext[256], f1[300], f2[300];
    snprintf(ext, sizeof(ext), "%s.ext", root);
    snprintf(f1, sizeof(f1), "%s/a-my.json", ext);
    snprintf(f2, sizeof(f2), "%s/b-sonoff.json", ext);
    zb_lib_cfg_t c = {.url = url, .root = root, .ext = ext, .on_done = on_done};
    char bad[200];
    snprintf(bad, sizeof(bad), "%s/none", url);
    bool wrong = argc > 2 && !strcmp(argv[2], "wrong");
    if (wrong) c.url = bad;
    if (zb_lib_init(&c)) return 1;
    if (wrong) { // no library at the URL: not "missing", visible in the status; the right URL helps without a restart
        zb_lib_stat_t s;
        uint32_t gen = zb_lib_gen();
        req("SONOFF", "S60ZBTPF", ESP_ERR_INVALID_RESPONSE);
        zb_lib_status(&s);
        if (s.cond != ZB_LIB_COND_NO_INDEX || s.http != 404 || s.fails != 1 || s.neg) { printf("FAIL wrong URL: cond %d http %d fails %u neg %u\n", s.cond, s.http, s.fails, s.neg); fail++; }
        zb_lib_set_url(url);
        if (zb_lib_gen() == gen) { printf("FAIL gen\n"); fail++; }
        req("SONOFF", "S60ZBTPF", ESP_OK);
        zb_lib_status(&s);
        if (s.cond != ZB_LIB_COND_OK || s.fails || s.http != 200) { printf("FAIL right URL: cond %d http %d fails %u\n", s.cond, s.http, s.fails); fail++; }
        printf("wrong URL -> %s\n", fail ? "FAIL" : "ok");
        return fail;
    }
    req("SONOFF", "S60ZBTPF", ESP_OK);              // exact: root + m/sonoff + d
    req("", "lumi.sensor_motion", ESP_OK);          // no manufacturerName: wildcard group (manufacturer "")
    req("LUMI", "lumi.sensor_motion", ESP_OK);      // LUMI is an alias: not in the root, falls back to the group
    req("_TZ3000_kqvb5akv", "TS0001", ESP_OK);      // Tuya: manufacturer with any model
    req("MindY", "Leleka AQ1", ESP_ERR_NOT_FOUND);  // not in the library
    req("nobody", "nothing-xyz", ESP_ERR_NOT_FOUND);
    zb_lib_stat_t st; zb_lib_status(&st);
    unsigned long reqs = st.reqs;
    if (!warm) { // filesystem full: the description is used, but not cached, and nothing is written
        zb_port_set_fs_free(get_free);
        fs_free = ZB_FS_RESERVE_CACHE;
        const uint32_t keep[] = {zb_lib_hash("SONOFF", "S60ZBTPF"), zb_lib_hash("", "lumi.sensor_motion"), zb_lib_hash("_TZ3000_kqvb5akv", ""),
                                 zb_lib_hash("_TZ3000_kqvb5akv", "TS0001")};
        zb_lib_keep(keep, 4); // files of joined devices are not evicted to make room
        req("IKEA of Sweden", "TRADFRI on/off switch", ESP_OK);
        char hs[9], p[300];
        struct stat sb;
        zb_lib_hash_str(zb_lib_hash("IKEA of Sweden", "TRADFRI on/off switch"), hs);
        snprintf(p, sizeof(p), "%s/%s.xzd", root, hs);
        if (!stat(p, &sb)) { printf("FAIL cached on a full filesystem\n"); fail++; }
        if (zb_fs_state() != ZB_FS_NO_CACHE) { printf("FAIL storage state %d\n", zb_fs_state()); fail++; }
        if (zb_fs_room(100, ZB_FS_RESERVE_DB) != true || zb_fs_state() != ZB_FS_NO_CACHE) { printf("FAIL record refused\n"); fail++; }
        fs_free = ZB_FS_RESERVE_DB;
        if (zb_fs_room(100, ZB_FS_RESERVE_DB) || zb_fs_state() != ZB_FS_FULL) { printf("FAIL storage not full\n"); fail++; }
        zb_port_set_fs_free(NULL);
        if (!zb_fs_room(100, ZB_FS_RESERVE_CACHE) || zb_fs_state() != ZB_FS_OK) { printf("FAIL storage not ok\n"); fail++; }
        zb_lib_keep(NULL, 0);
        zb_lib_status(&st);
        reqs = st.reqs;
    }
    if (!warm) { // the task ends when idle, and a request starts it again
        extern bool zb_lib_test_task(void);
        for (int i = 0; i < 100 && zb_lib_test_task(); i++) { zb_lib_tick(); usleep(100000); }
        if (zb_lib_test_task()) { printf("FAIL idle task did not end\n"); fail++; }
        zb_lib_tick();
        if (zb_lib_test_task()) { printf("FAIL task started without work\n"); fail++; }
        req("SONOFF", "S60ZBTPF", ESP_OK);
        if (!zb_lib_test_task()) { printf("FAIL task after a request\n"); fail++; }
    }
    if (!warm) { // external converters: no request, win over ddb, hot reload
        FILE *f = fopen(f1, "w");
        fputs("{\"MindY\":[{\"description\":\"ext Leleka\",\"modelNames\":[\"Leleka AQ1\"],\"exposes\":[\"co2\"]}]}", f);
        fclose(f);
        req("MindY", "Leleka AQ1", ESP_OK);                      // was "missing" (negative cache) a moment ago
        if (strcmp(text, "ext Leleka")) { printf("FAIL external text %s\n", text); fail++; }
        sleep(1); // another mtime second
        f = fopen(f2, "w");
        fputs("{\"SONOFF\":[{\"description\":\"ext S60\",\"modelNames\":[\"S60ZBTPF\"],\"properties\":[\"status\"]}]}", f);
        fclose(f);
        req("SONOFF", "S60ZBTPF", ESP_OK);                       // external wins over the description in RAM / cache
        const zb_desc_t *d = zb_lib_get(zb_lib_hash("SONOFF", "S60ZBTPF"));
        if (!d || strcmp(d->text, "ext S60") || !d->external || strcmp(d->vendor, "b-sonoff")) { printf("FAIL external priority\n"); fail++; }
        zb_lib_release(d);
        remove(f1);
        remove(f2);
        req("SONOFF", "S60ZBTPF", ESP_OK);                       // file gone: ddb again (from the cache)
        d = zb_lib_get(zb_lib_hash("SONOFF", "S60ZBTPF"));
        if (!d || d->external || !strcmp(d->text, "ext S60")) { printf("FAIL external removed\n"); fail++; }
        zb_lib_release(d);
        zb_lib_status(&st);
        if (st.reqs != reqs) { printf("FAIL external lookups made %lu requests\n", (unsigned long)(st.reqs - reqs)); fail++; }
        // more models in use than the RAM table starts with (ZB_LIB_RAM_MAX): it grows, no device falls back to generic
        enum { MANY = ZB_LIB_RAM_MAX + 12 };
        const zb_desc_t *held[MANY];
        char mn[16];
        f = fopen(f1, "w");
        fputs("{\"Many\":[", f);
        for (int i = 0; i < MANY; i++)
            fprintf(f, "%s{\"description\":\"many %d\",\"modelNames\":[\"M%d\"],\"exposes\":[\"co2\"]}", i ? "," : "", i, i);
        fputs("]}", f);
        fclose(f);
        for (int i = 0; i < MANY; i++) {
            snprintf(mn, sizeof(mn), "M%d", i);
            req("Many", mn, ESP_OK);
            held[i] = zb_lib_get(zb_lib_hash("Many", mn));
        }
        for (int i = 0; i < MANY; i++) {
            char want[16];
            snprintf(want, sizeof(want), "many %d", i);
            if (!held[i] || strcmp(held[i]->text, want)) { printf("FAIL model %d of %d not kept\n", i, MANY); fail++; }
            zb_lib_release(held[i]);
        }
        zb_lib_status(&st);
        if (st.cached < MANY) { printf("FAIL cached %u of %d\n", st.cached, MANY); fail++; }
        remove(f1);
        zb_host_heap = 30000; // the binary form needs its own size only; a JSON tree that does not fit is refused before parsing
        req("Slacky-DIY", "FreePad-20K-SlD", json ? ESP_ERR_NO_MEM : ESP_OK);
        if (!json) {
            d = zb_lib_get(zb_lib_hash("Slacky-DIY", "FreePad-20K-SlD"));
            if (!d || zb_desc_n(d, ZB_EXP) != 141 || d->n_bind != 101) { printf("FAIL FreePad lists %u/%u\n", zb_desc_n(d, ZB_EXP), d ? d->n_bind : 0); fail++; }
            zb_lib_release(d);
        }
        zb_host_heap = (size_t)1 << 30;
        printf("  external: missing -> found, priority over ddb, removed -> ddb, 0 requests\n");
    }
    // cold: + d of the full filesystem check; root, m/sonoff, d, m/"" (group), d, m/tuya, d (LUMI: group file and description cached already)
    unsigned want_max = warm ? 1 : json ? 14 : 8; // json: + a 404 or a damaged file per description
    if (st.reqs > want_max || st.schema != ZB_LIB_SCHEMA) { printf("FAIL reqs %lu (max %u) schema %d\n", (unsigned long)st.reqs, want_max, st.schema); fail++; }
    printf("%s: reqs %lu cached %u neg %u -> %s\n", warm ? "warm" : "cold", (unsigned long)st.reqs, st.cached, st.neg, fail ? "FAIL" : "ok");
    return fail;
}

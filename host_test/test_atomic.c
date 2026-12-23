// Host unit tests: a device record or groups.json is never lost by a power cut in the middle of its save.
// zb_file_save() writes <file>.tmp, flushes it and renames it over <file>; the test cuts the save at each step
// (zb_file_cut = the files on the flash at that moment) and loads the database again, as after a reboot: the record
// is then the old or the new one, a complete .tmp is finished, a cut off one is discarded. The groups are loaded
// once per process (zb_groups_init), so their "reboots" and saves run in child processes.
// Build: make -C host_test test (test_atomic).
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "cJSON.h"
#include "zb_core_int.h"
#include "zb_groups.h"
#include "zb_power.h"
#include "zb_disc.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- stubs of the core (zb_core.c / zb_glue.c / discovery / MQTT): nothing is sent, nothing published ----
static int s_lock;
void zb_core_lock(void) { s_lock++; }
void zb_core_unlock(void) { s_lock--; }
bool zb_core_ready(void) { return true; }
uint8_t zb_core_tsn(void) { return 1; }
esp_err_t zb_core_save(const zb_device_t *d) { return zb_devdb_save(d); }
esp_err_t zb_core_send_zcl(const zb_device_t *d, uint8_t ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    (void)d; (void)ep; (void)cluster; (void)zcl; (void)len;
    return ESP_OK;
}
esp_err_t zb_core_send_group(uint16_t group, uint8_t src_ep, uint16_t cluster, const uint8_t *zcl, uint16_t len)
{
    (void)group; (void)src_ep; (void)cluster; (void)zcl; (void)len;
    return ESP_OK;
}
void zb_core_notify(const zb_device_t *d, const char *event) { (void)d; (void)event; }
esp_err_t zb_cmd_post(zb_cmd_t cmd, uint64_t ieee, uint16_t arg, const void *data, uint16_t len)
{
    (void)cmd; (void)ieee; (void)arg; (void)data; (void)len;
    return ESP_OK;
}
void zb_disc_publish(const zb_device_t *d) { (void)d; }
int zb_mqtt_publish_device(const zb_device_t *d, bool retain) { (void)d; (void)retain; return 0; }
int zb_mqtt_publish_avail(uint64_t ieee, bool on) { (void)ieee; (void)on; return 0; }
void zb_mqtt_remove(uint64_t ieee) { (void)ieee; }
int zb_glue_group_set(uint16_t id, const cJSON *values) { (void)id; (void)values; return -1; }
// library / description lookups of a group device: no device is a member here, so none is called with an expose
void zb_expose_list(const zb_device_t *d, zb_expose_cb_t cb, void *arg) { (void)d; (void)cb; (void)arg; }
cJSON *zb_expose_json(const zb_device_t *d) { (void)d; return cJSON_CreateArray(); }
const char *zb_homed_special(const char *name, const char **ro) { (void)name; (void)ro; return NULL; }
const char *zb_group_id_str(uint64_t ieee, char out[ZB_GROUP_ID_STR_MAX]) { snprintf(out, ZB_GROUP_ID_STR_MAX, "group_%u", (unsigned)ieee); return out; }
void zb_lib_release(const zb_desc_t *d) { (void)d; }

static char s_base[64], s_root[128], s_dev[144], s_gj[160], s_gjt[168]; // nested: <base>/persist/zb/dev/<ieee>.json.tmp
#define A 0x00124b0000000001ULL
#define B 0x00124b0000000002ULL
#define C 0x00124b0000000003ULL
#define D 0x00124b0000000004ULL
#define E 0x00124b0000000005ULL

static int exists(const char *p)
{
    struct stat st;
    return !stat(p, &st);
}
static void put(const char *p, const char *txt)
{
    FILE *f = fopen(p, "wb");
    if (!f)
        return;
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}
static void rec(uint64_t ieee, char *out, size_t n, const char *suffix)
{
    char s[17];
    zb_ieee_str(ieee, s);
    snprintf(out, n, "%s/%s.json%s", s_dev, s, suffix);
}
// number of directory entries with this ending
static int files(const char *dir, const char *suffix)
{
    DIR *d = opendir(dir);
    int n = 0;
    if (!d)
        return -1;
    struct dirent *de;
    size_t l = strlen(suffix);
    while ((de = readdir(d)))
        if (strlen(de->d_name) >= l && !strcmp(de->d_name + strlen(de->d_name) - l, suffix))
            n++;
    closedir(d);
    return n;
}
// the database is opened and loaded again, as after a reboot
static int boot(void)
{
    zb_devdb_init(s_root, 150);
    return zb_devdb_load();
}
// a new device with one endpoint, a last state and version ver of its record
static zb_device_t *mkdev(uint64_t ieee, int ver, const char *name)
{
    static const uint16_t in[] = {6, 8};
    zb_device_t *d = zb_devdb_add(ieee, (uint16_t)(0x1000 + ieee));
    if (d) {
        zb_dev_set_ep(d, 1, 0x0104, 0x0100, in, 2, NULL, 0);
        d->logical_type = 1;
        d->power_source = ZB_PS_MAINS;
        d->interview = ZB_IV_DONE;
        d->manuf_code = (uint16_t)ver; // saved as "mc": marks the version of the record
        d->active = true;
        snprintf(d->name, sizeof(d->name), "%s", name);
        cJSON_Delete(d->state);
        d->state = cJSON_Parse("{\"status\":\"on\",\"level\":120}");
    }
    return d;
}
static int same(const zb_device_t *d, int ver, const char *name) // the record as it was saved
{
    return d && d->manuf_code == ver && !strcmp(d->name, name) && d->nwk == (uint16_t)(0x1000 + d->ieee) && d->n_ep == 1 && d->ep[0].n_in == 2 \
        && d->ep[0].in[1] == 8 && d->state && !strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(d->state, "status")), "on") \
        && cJSON_GetObjectItem(d->state, "level")->valueint == 120 && !d->active;
}

// ---- groups: each child process is one run of the firmware (zb_groups_init() loads once per process) ----
static int run_child(void (*fn)(void)) // 0 = the child made no failed check
{
    fflush(NULL);
    pid_t p = fork();
    if (p == 0) {
        fails = checks = 0;
        fn();
        fflush(NULL);
        _exit(fails ? 1 : 0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) && !WEXITSTATUS(st);
}
static char s_arg[64];
static int s_cut;
static void child_groups_boot(void) // as the firmware after zb_devdb_load(): the groups must be as expected
{
    int n = 0;
    char *tok, s[64];
    snprintf(s, sizeof(s), "%s", s_arg);
    boot();
    zb_groups_init();
    tok = strtok(s, ",");
    while (tok) {
        n++;
        const zb_device_t *g = zb_group_at(n - 1);
        CHECK(g && !strcmp(g->name, tok));
        tok = strtok(NULL, ",");
    }
    CHECK(zb_group_count() == n);
}
static int groups_boot(const char *names) // comma separated names, "" = none
{
    snprintf(s_arg, sizeof(s_arg), "%s", names);
    int ok = run_child(child_groups_boot);
    CHECK(ok);
    return ok;
}
static void child_group_create(void) // the real save of groups.c: a group is created, the save is cut
{
    boot();
    zb_groups_init();
    cJSON *j = cJSON_Parse(s_arg);
    zb_file_cut = s_cut;
    zb_group_cmd_core(j);
    zb_file_cut = ZB_CUT_NONE;
    cJSON_Delete(j);
}
static void group_create(int id, const char *name, int cut)
{
    snprintf(s_arg, sizeof(s_arg), "{\"action\":\"create\",\"id\":%d,\"name\":\"%s\"}", id, name);
    s_cut = cut;
    CHECK(run_child(child_group_create));
}
static int has(const char *path, const char *txt)
{
    FILE *f = fopen(path, "rb");
    char b[512];
    size_t n = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
    if (f)
        fclose(f);
    b[n] = 0;
    return f && strstr(b, txt) != NULL;
}

int main(void)
{
    snprintf(s_base, sizeof(s_base), "/tmp/zbtestatomic-%d", (int)getpid());
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", s_base);
    if (system(cmd))
        return 2;
    snprintf(s_root, sizeof(s_root), "%s/persist/zb", s_base); // a base directory of its own
    snprintf(s_dev, sizeof(s_dev), "%s/dev", s_root);
    snprintf(s_gj, sizeof(s_gj), "%s/groups.json", s_root);
    snprintf(s_gjt, sizeof(s_gjt), "%s.tmp", s_gj);
    zb_port_set_root(s_root);
    char pa[192], pat[192], pb[192], pbt[192], pc[192], pct[192], pd[192], pdt[192], pe[192], pet[192];
    rec(A, pa, sizeof(pa), "");
    rec(A, pat, sizeof(pat), ".tmp");
    rec(B, pb, sizeof(pb), "");
    rec(B, pbt, sizeof(pbt), ".tmp");
    rec(C, pc, sizeof(pc), "");
    rec(C, pct, sizeof(pct), ".tmp");
    rec(D, pd, sizeof(pd), "");
    rec(D, pdt, sizeof(pdt), ".tmp");
    rec(E, pe, sizeof(pe), "");
    rec(E, pet, sizeof(pet), ".tmp");
    zb_device_t *d;

    // ---- 1. saved records: no .tmp is left, the records are complete after a reboot
    CHECK(boot() == 0);
    CHECK(mkdev(A, 80, "Alpha") && mkdev(B, 60, "Beta") && mkdev(C, 40, "Gamma"));
    for (int i = 0; i < 3; i++)
        CHECK(zb_devdb_save(zb_dev_at(i)) == ESP_OK);
    CHECK(files(s_dev, ".json") == 3 && files(s_dev, ".tmp") == 0);
    CHECK(boot() == 3 && same(zb_dev_find(A), 80, "Alpha") && same(zb_dev_find(B), 60, "Beta") && same(zb_dev_find(C), 40, "Gamma"));

    // ---- 2. power cut while an existing record is saved again: after the reboot it is the old or the new record, never none
    for (int cut = ZB_CUT_CREATED; cut <= ZB_CUT_SYNCED; cut++) {
        d = zb_dev_find(A);
        d->manuf_code = (uint16_t)(90 + cut);
        snprintf(d->name, sizeof(d->name), "Alpha%d", cut);
        zb_file_cut = cut;
        CHECK(zb_devdb_save(d) != ESP_OK); // not saved: the caller saves again later
        zb_file_cut = ZB_CUT_NONE;
        CHECK(exists(pat) && files(s_dev, ".json") == 3); // the .tmp is there, the record file too
        CHECK(boot() == 3);
        // complete .tmp = finished (the new record); empty / cut off .tmp = discarded (the old record stays)
        if (cut == ZB_CUT_SYNCED)
            CHECK(same(zb_dev_find(A), 90 + cut, "Alpha3"));
        else
            CHECK(same(zb_dev_find(A), 80, "Alpha"));
        CHECK(same(zb_dev_find(B), 60, "Beta") && same(zb_dev_find(C), 40, "Gamma"));
        CHECK(exists(pa) && !exists(pat) && files(s_dev, ".tmp") == 0);
    }

    // ---- 3. a new record: durable once its .tmp is complete (finished at the reboot), a cut off one is discarded
    for (int cut = ZB_CUT_CREATED; cut <= ZB_CUT_SYNCED; cut++) {
        d = mkdev(D, 10, "Delta");
        CHECK(d);
        zb_file_cut = cut;
        CHECK(zb_devdb_save(d) != ESP_OK);
        zb_file_cut = ZB_CUT_NONE;
        CHECK(!exists(pd) && exists(pdt)); // no record yet, only the .tmp
        CHECK(boot() == (cut == ZB_CUT_SYNCED ? 4 : 3));
        if (cut == ZB_CUT_SYNCED)
            CHECK(same(zb_dev_find(D), 10, "Delta")); // finished: the device is there without anything else
        else
            CHECK(!zb_dev_find(D)); // the save never completed: the device is saved again when it is heard from
        CHECK(exists(pd) == (cut == ZB_CUT_SYNCED) && !exists(pdt) && files(s_dev, ".tmp") == 0);
        if (zb_dev_find(D)) {
            zb_devdb_remove(zb_dev_find(D));
            CHECK(boot() == 3);
        }
    }

    // ---- 4. the old loss window (unlink + rename): no record file, only the complete .tmp -> finished
    CHECK(!rename(pb, pbt) && !exists(pb));
    CHECK(boot() == 3 && same(zb_dev_find(B), 60, "Beta"));
    CHECK(exists(pb) && !exists(pbt));

    // ---- 5. a cut off .tmp: discarded, the record stays as it was
    put(pct, "{\"ieee\":\"00124b0000000003\",\"nwk\":1,\"na"); // cut in the middle of the data
    CHECK(boot() == 3 && same(zb_dev_find(C), 40, "Gamma") && exists(pc) && !exists(pct));
    put(pct, "{\"nwk\":1}"); // complete JSON, but no record
    CHECK(boot() == 3 && same(zb_dev_find(C), 40, "Gamma") && exists(pc) && !exists(pct));
    put(pat, ""); // empty
    CHECK(boot() == 3 && same(zb_dev_find(A), 93, "Alpha3") && !exists(pat));
    CHECK(!unlink(pa));
    put(pat, "{\"ieee\":\"00124b0000"); // nothing behind it: the record was never durable
    CHECK(boot() == 2 && !zb_dev_find(A) && !exists(pat) && !exists(pa));
    CHECK(mkdev(A, 80, "Alpha") && zb_devdb_save(zb_dev_find(A)) == ESP_OK);
    CHECK(boot() == 3 && same(zb_dev_find(A), 80, "Alpha"));

    // ---- 6. a removed device does not come back with a leftover .tmp
    d = mkdev(E, 20, "Eps");
    CHECK(d && zb_devdb_save(d) == ESP_OK);
    d->manuf_code = 21;
    zb_file_cut = ZB_CUT_SYNCED;
    CHECK(zb_devdb_save(d) != ESP_OK && exists(pet));
    zb_file_cut = ZB_CUT_NONE;
    zb_devdb_remove(d);
    CHECK(!exists(pe) && !exists(pet));
    CHECK(boot() == 3 && !zb_dev_find(E));

    // ---- 7. groups.json: the same save, a .tmp of a cut save is finished at zb_groups_init()
    CHECK(groups_boot(""));
    group_create(1, "Old", ZB_CUT_NONE);
    CHECK(has(s_gj, "Old") && !exists(s_gjt));
    CHECK(groups_boot("Old"));
    group_create(5, "New", ZB_CUT_SYNCED); // complete .tmp, the rename did not happen
    CHECK(has(s_gj, "Old") && !has(s_gj, "New") && has(s_gjt, "New"));
    CHECK(groups_boot("Old,New") && has(s_gj, "New") && !exists(s_gjt)); // finished
    group_create(7, "Seven", ZB_CUT_PARTIAL);
    CHECK(has(s_gjt, "{\"groups\"") && !has(s_gjt, "Seven"));
    CHECK(groups_boot("Old,New") && has(s_gj, "New") && !exists(s_gjt)); // discarded
    group_create(7, "Seven", ZB_CUT_CREATED);
    CHECK(exists(s_gjt) && !has(s_gjt, "groups"));
    CHECK(groups_boot("Old,New") && !exists(s_gjt));
    put(s_gjt, "{\"groups\":[{\"id\":9,\"name\":\"Lost\"}"); // cut off
    CHECK(groups_boot("Old,New") && !exists(s_gjt));
    put(s_gjt, "{\"other\":1}"); // complete JSON, not a group list
    CHECK(groups_boot("Old,New") && !exists(s_gjt));
    CHECK(!rename(s_gj, s_gjt) && !exists(s_gj)); // the old loss window
    CHECK(groups_boot("Old,New") && exists(s_gj) && !exists(s_gjt));

    snprintf(cmd, sizeof(cmd), "rm -rf %s", s_base);
    if (system(cmd))
        return 2;
    printf("test_atomic: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

// Start with more saved devices than the limit: only max_devices records are loaded, the others stay on the flash untouched,
// are counted in the status, are not thrown out of the network and are loaded when there is room.
// Start with many devices that do not answer: one probe at a time, no bind / reporting before an answer.
#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../src/zb_core.c"

void zb_sse_send(const char *event, const char *json) { (void)event; (void)json; } // zb_http.c is not linked

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define N 30
#define MAX 24
#define IEEE(i) (0x00124b0000000100ull + (i))
#define NWK(i) (0x1000 + (i))

static int s_aps, s_zdo, s_leave, s_to[N];
static esp_err_t f_aps(const zb_aps_tx_t *t)
{
    s_aps++;
    if (t->dst_nwk >= NWK(0) && t->dst_nwk < NWK(N))
        s_to[t->dst_nwk - NWK(0)]++;
    return ESP_OK;
}
static esp_err_t f_zdo(uint16_t dst, uint16_t cl, const uint8_t *d, uint16_t n) { (void)dst; (void)cl; (void)d; (void)n; s_zdo++; return ESP_OK; }
static esp_err_t f_leave(uint64_t i, uint16_t n, bool r) { (void)i; (void)n; (void)r; s_leave++; return ESP_OK; }
static esp_err_t f_info(zb_adapter_info_t *o) { memset(o, 0, sizeof(*o)); o->ieee = 1; return ESP_OK; }
static const zb_adapter_ops_t s_fake = {.name = "fake", .send_aps = f_aps, .send_zdo = f_zdo, .leave = f_leave, .get_info = f_info};

static char s_dir_t[32] = "/tmp/zbbootXXXXXX";
static void path(int i, char *p, size_t n) { snprintf(p, n, "%s/dev/%016llx.json", s_dir_t, (unsigned long long)IEEE(i)); }
static long fsum(int *n) // number of the record files and a sum over all their bytes
{
    long s = 0;
    *n = 0;
    for (int i = 0; i < N; i++) {
        char p[96];
        path(i, p, sizeof(p));
        FILE *f = fopen(p, "r");
        if (!f)
            continue;
        (*n)++;
        for (int c, k = 1; (c = fgetc(f)) != EOF; k++)
            s += (long)c * (k + i);
        fclose(f);
    }
    return s;
}
static int skipped(void) // as the web API and MQTT show it, -1 = no such field
{
    cJSON *j = xzg_zigbee_status_json(), *k = cJSON_GetObjectItem(j, "skipped");
    int v = k ? k->valueint : -1;
    cJSON_Delete(j);
    return v;
}
static int run(uint32_t ms) // the core task; returns the most frames sent in one tick
{
    int most = 0;
    for (uint32_t t = zb_ms(); zb_ms() - t < ms;) {
        int b = s_aps + s_zdo;
        zb_evt_t e;
        zb_core_lock();
        tick();
        zb_core_unlock();
        if (s_aps + s_zdo - b > most)
            most = s_aps + s_zdo - b;
        while (zb_queue_recv(c.q, &e, 2)) {
            zb_core_lock();
            dispatch(&e);
            zb_core_unlock();
            zb_free(e.data);
        }
    }
    return most;
}
static void annce(int i)
{
    zb_evt_t e = {.type = ZB_EVT_DEV_ANNCE, .ieee = IEEE(i), .nwk = NWK(i), .status = 0x8E};
    dispatch(&e);
}
static void answer(int i) // Read Attributes Response, On/Off = 1
{
    uint8_t z[] = {0x18, 1, 0x01, 0x00, 0x00, 0x00, 0x10, 0x01};
    zb_evt_t e = {.type = ZB_EVT_APS_RX, .nwk = NWK(i), .src_ep = 1, .dst_ep = 1, .cluster = 6, .profile = 0x0104, .data = z, .len = sizeof(z)};
    dispatch(&e);
}
static int loaded_idx(bool loaded) // first device that is (not) in the RAM; the order of readdir() is not known
{
    for (int i = 0; i < N; i++)
        if (!!zb_dev_find(IEEE(i)) == loaded)
            return i;
    return -1;
}

int main(void)
{
    if (!mkdtemp(s_dir_t))
        return 2;
    c.a = &s_fake;
    c.q = zb_queue_new(sizeof(zb_evt_t), 16);
    c.lock = zb_mutex_new();
    zb_port_set_root(s_dir_t);

    // ---- 30 saved routers
    zb_devdb_init(s_dir_t, N);
    const uint16_t in[] = {0, 3, 4, 5, 6, 8};
    for (int i = 0; i < N; i++) {
        zb_device_t *d = zb_devdb_add(IEEE(i), NWK(i));
        zb_dev_set_ep(d, 1, 0x0104, 0x0101, in, 6, NULL, 0);
        d->interview = ZB_IV_DONE;
        d->rx_on_idle = true;
        d->logical_type = 1;
        snprintf(d->name, sizeof(d->name), "Lamp %d", i);
        snprintf(d->model, sizeof(d->model), "Lamp"); // a real interview has one (no model = Basic is asked again)
        CHECK(zb_devdb_save(d) == ESP_OK);
    }
    int files, f2;
    long sum = fsum(&files);
    CHECK(files == N);

    // ---- limit not reached: everything is loaded, no "skipped"
    zb_devdb_init(s_dir_t, N);
    CHECK(zb_devdb_load() == N && zb_devdb_skipped() == 0 && skipped() == -1);

    // ---- limit 24: 24 in the RAM, 6 files left as they are
    c.cfg.max_devices = MAX;
    zb_devdb_init(s_dir_t, MAX);
    CHECK(zb_devdb_load() == MAX && zb_dev_count() == MAX && zb_devdb_skipped() == N - MAX && skipped() == N - MAX);
    CHECK(fsum(&f2) == sum && f2 == N);
    zb_glue_init("");
    c.ready = true;

    // ---- nobody answers: 3 probes per device, one device per tick, no bindings / reportings
    for (int i = 0; i < zb_dev_count(); i++)
        zb_dev_at(i)->lib_state = ZB_LIB_MISSING; // generic mode
    c.state = "up";
    zb_hook_status();
    CHECK(s_aps == 0 && s_zdo == 0); // nothing at once
    CHECK(run(300) == 1);
    CHECK(s_aps > 0 && s_aps < MAX); // paced
    CHECK(run(3500) == 1);
    CHECK(s_aps == 3 * MAX && s_zdo == 0);
    for (int i = 0; i < N; i++)
        CHECK(s_to[i] == (zb_dev_find(IEEE(i)) ? 3 : 0));
    for (int i = 0; i < zb_dev_count(); i++)
        CHECK(!zb_dev_at(i)->bound);

    // ---- all answer at the same moment: configured one after the other
    s_aps = s_zdo = 0;
    for (int i = 0; i < N; i++)
        if (zb_dev_find(IEEE(i)))
            answer(i);
    CHECK(s_aps == 0 && s_zdo == 0);
    int one = run(20), all = 0;
    CHECK(one > 1 && s_aps + s_zdo == one); // the first device: reads, bindings, reportings
    CHECK(run(2500) == one);
    all = s_aps + s_zdo;
    CHECK(all == one * MAX);
    CHECK(run(200) == 0); // once

    // ---- a sleepy device is configured at once: it listens only now
    zb_device_t *z = zb_dev_at(0);
    z->bound = z->rx_on_idle = false;
    answer((int)(z->ieee - IEEE(0)));
    CHECK(s_aps + s_zdo > all && z->bound && !z->bind_due);
    z->rx_on_idle = true;

    // ---- a device that was not loaded: not told to leave; its record comes back when there is room
    int x = loaded_idx(false);
    annce(x);
    CHECK(s_leave == 0 && zb_dev_count() == MAX && zb_devdb_skipped() == N - MAX);
    CHECK(fsum(&f2) == sum && f2 == N);
    zb_evt_t n = {.type = ZB_EVT_DEV_ANNCE, .ieee = 0x00124b00000009ffull, .nwk = 0x2222, .status = 0x8E}; // a really new one
    dispatch(&n);
    CHECK(s_leave == 1 && zb_dev_count() == MAX);
    int gone = loaded_idx(true);
    zb_core_notify(zb_dev_find(IEEE(gone)), "left");
    zb_devdb_remove(zb_dev_find(IEEE(gone)));
    annce(x);
    zb_device_t *d = zb_dev_find(IEEE(x));
    char nm[16];
    snprintf(nm, sizeof(nm), "Lamp %d", x);
    CHECK(d && !strcmp(d->name, nm) && d->interview == ZB_IV_DONE && d->active && zb_devdb_skipped() == N - MAX - 1 && skipped() == N - MAX - 1);
    fsum(&f2);
    CHECK(f2 == N - 1);

    char rm[48];
    snprintf(rm, sizeof(rm), "rm -rf %s", s_dir_t);
    if (system(rm))
        return 2;
    printf("test_boot: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

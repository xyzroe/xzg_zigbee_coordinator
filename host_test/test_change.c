// Application change hook (xzg_zigbee_config_t.change): values, actions, join/leave/interview, online/offline, set result,
// group result, network; the subscriber is never called with the core lock (or the ring lock) held; ring overflow; no heap
// when the hook is off. Drives the real core steps (core_step_evt / core_step_tick) with a fake adapter.
#include <stdlib.h>
#include <unistd.h> // mkdtemp on macOS
#include "../src/zb_core.c"
#include "zb_mqtt.h"
int zb_mutex_depth(zb_mutex_t *m); // port_posix.c

void zb_sse_send(const char *event, const char *json) { (void)event; (void)json; }

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static esp_err_t f_send(const zb_aps_tx_t *t) { (void)t; return ESP_OK; }
static esp_err_t f_zdo(uint16_t n, uint16_t cl, const uint8_t *d, uint16_t l) { (void)n; (void)cl; (void)d; (void)l; return ESP_OK; }
static esp_err_t f_permit(uint8_t s, uint16_t n) { (void)s; (void)n; return ESP_OK; }
static esp_err_t f_leave(uint64_t i, uint16_t n, bool r) { (void)i; (void)n; (void)r; return ESP_OK; }
static const zb_adapter_ops_t s_fake = {.name = "fake", .send_aps = f_send, .send_zdo = f_zdo, .permit_join = f_permit, .leave = f_leave};
static int t_pub(const char *t, const char *d, int len, int qos, int retain) { (void)t; (void)d; (void)len; (void)qos; (void)retain; return 0; }
static int t_sub(const char *t, int qos) { (void)t; (void)qos; return 0; }
static const char *t_base(void) { return "T"; }
static const zb_mqtt_io_t s_io = {.pub = t_pub, .sub = t_sub, .base = t_base, .now_ms = zb_ms};

#define MAXR 64
static struct { int kind, status; uint64_t ieee; uint8_t ep; char id[24], name[48], key[32], val[48], old[48]; bool v, o, k; } s_r[MAXR];
static int s_nr, s_locked; // records seen, calls made with a lock held
static void on_change(const zb_change_t *ch)
{
    if (zb_mutex_depth(c.lock)) s_locked++;
    char v[48];
    if (ch->ieee && !ch->kind) s_locked += 1000; // never: kind is always set
    (void)xzg_zigbee_get(ch->ieee, "x", v, sizeof(v), NULL); // takes the core lock: must not deadlock / must be free here
    if (s_nr >= MAXR) return;
    typeof(s_r[0]) *r = &s_r[s_nr++];
    r->kind = ch->kind; r->status = ch->status; r->ieee = ch->ieee; r->ep = ch->ep;
    snprintf(r->id, sizeof(r->id), "%s", ch->id); snprintf(r->name, sizeof(r->name), "%s", ch->name);
    if ((r->k = ch->key)) snprintf(r->key, sizeof(r->key), "%s", ch->key);
    if ((r->v = ch->val)) snprintf(r->val, sizeof(r->val), "%s", ch->val);
    if ((r->o = ch->old)) snprintf(r->old, sizeof(r->old), "%s", ch->old);
}
static int find(int kind, const char *key)
{
    for (int i = 0; i < s_nr; i++) if (s_r[i].kind == kind && (!key || (s_r[i].k && !strcmp(s_r[i].key, key)))) return i;
    return -1;
}
static int count(int kind) { int n = 0; for (int i = 0; i < s_nr; i++) n += s_r[i].kind == kind; return n; }
static void reset(void) { s_nr = 0; }
static void post_run(zb_evt_t *e) // as the core task: post, then one step per queued event
{
    zb_evt_t q;
    if (e) zb_core_post(e);
    while (zb_queue_recv(c.q, &q, 10)) core_step_evt(&q);
}
static void aps(uint16_t nwk, uint16_t cluster, const uint8_t *z, uint16_t len)
{
    zb_evt_t e = {.type = ZB_EVT_APS_RX, .nwk = nwk, .profile = 0x0104, .cluster = cluster, .src_ep = 1, .dst_ep = 1, .len = len};
    e.data = zb_malloc(len); memcpy(e.data, z, len);
    post_run(&e);
}

int main(void)
{
    const uint64_t ieee = 0x7c2c67fffe5890b4ull;
    char dir[] = "/tmp/zbchgXXXXXX";
    if (!mkdtemp(dir)) return 2;
    c.a = &s_fake;
    c.q = zb_queue_new(sizeof(zb_evt_t), 16);
    c.lock = zb_mutex_new();
    zb_port_set_root(dir);
    zb_devdb_init(dir, 8);
    zb_mqtt_set_io(&s_io);
    zb_glue_init("");
    c.ready = true;

    // hook off: nothing allocated, nothing recorded, no "changeDrops"
    CHECK(zb_core_change_init(NULL) && !zb_change_on() && zb_change_heap() == 0);
    zb_change_add(ZB_CH_NETWORK, NULL, 0, 0, NULL, NULL, NULL, 0);
    zb_change_flush();
    CHECK(s_nr == 0 && zb_change_heap() == 0);
    cJSON *st = xzg_zigbee_status_json();
    CHECK(!cJSON_GetObjectItem(st, "changeDrops"));
    cJSON_Delete(st);

    CHECK(zb_core_change_init(on_change) && zb_change_on() && zb_change_heap() > 0);

    const uint16_t in[] = {0, 3, 6};
    zb_device_t *d = zb_devdb_add(ieee, 0x16b6);
    zb_dev_set_ep(d, 1, 0x0104, 0x0101, in, 3, NULL, 0);
    snprintf(d->name, sizeof(d->name), "lamp");
    d->interview = ZB_IV_DONE;
    d->lib_state = ZB_LIB_GENERIC; // generic mode
    snprintf(d->manuf, sizeof(d->manuf), "ACME");
    snprintf(d->model, sizeof(d->model), "LAMP1");
    d->active = d->rx_on_idle = true;
    d->bound = true;
    d->power_source = 0x01;

    // value: On/Off report on -> VALUE (new key, old NULL); same again -> nothing; off -> VALUE with old
    const uint8_t on[] = {0x18, 0x01, 0x0A, 0x00, 0x00, 0x10, 0x01}, off[] = {0x18, 0x02, 0x0A, 0x00, 0x00, 0x10, 0x00};
    reset(); aps(0x16b6, 0x0006, on, sizeof(on));
    int i = find(ZB_CH_VALUE, NULL);
    CHECK(i >= 0 && s_r[i].v && !s_r[i].o && s_r[i].ieee == ieee && !strcmp(s_r[i].id, "0x7c2c67fffe5890b4") && !strcmp(s_r[i].name, "lamp"));
    char key[32] = "";
    if (i >= 0) { snprintf(key, sizeof(key), "%s", s_r[i].key); printf("value key %s = %s\n", key, s_r[i].val); }
    char got[48]; uint32_t age = 99;
    CHECK(xzg_zigbee_get(ieee, key, got, sizeof(got), &age) && i >= 0 && !strcmp(got, s_r[i].val) && age < 5);
    CHECK(!xzg_zigbee_get(ieee, "nope", got, sizeof(got), NULL) && !xzg_zigbee_get(0x1234, key, got, sizeof(got), NULL));
    reset(); aps(0x16b6, 0x0006, on, sizeof(on));
    CHECK(count(ZB_CH_VALUE) == 0);
    reset(); aps(0x16b6, 0x0006, off, sizeof(off));
    i = find(ZB_CH_VALUE, key);
    CHECK(i >= 0 && s_r[i].v && s_r[i].o && strcmp(s_r[i].val, s_r[i].old));

    // action: event key fires every time, also with the same value; old is NULL
    reset();
    cJSON *a1 = cJSON_CreateObject(); cJSON_AddStringToObject(a1, "action", "single");
    zb_core_lock();
    handlers_change(d, "action", 0, cJSON_GetObjectItem(a1, "action"), NULL, true); // through the handlers tap
    zb_core_unlock();
    zb_change_flush();
    cJSON_Delete(a1);
    i = find(ZB_CH_ACTION, "action");
    CHECK(i >= 0 && !strcmp(s_r[i].val, "\"single\"") && !s_r[i].o);
    // real handler path: a remote's On/Off "toggle" command (client to server, cluster specific)
    const uint8_t tog[] = {0x01, 0x05, 0x02};
    reset(); aps(0x16b6, 0x0006, tog, sizeof(tog));
    int a_first = count(ZB_CH_ACTION);
    reset(); aps(0x16b6, 0x0006, tog, sizeof(tog));
    CHECK(a_first == 1 && count(ZB_CH_ACTION) == 1); // the same action again: sent again

    // network: permit join
    reset(); CHECK(zb_permit_join(60) == ESP_OK); post_run(NULL);
    CHECK(count(ZB_CH_NETWORK) == 1 && s_r[0].ieee == 0 && !strcmp(s_r[0].id, ""));

    // join (announce of a new device), interview finished / failed, leave
    reset();
    zb_evt_t an = {.type = ZB_EVT_DEV_ANNCE, .ieee = 0x00124b0000aa0001ull, .nwk = 0x2222, .status = 0x8e};
    post_run(&an);
    i = find(ZB_CH_JOINED, NULL);
    CHECK(i >= 0 && s_r[i].ieee == 0x00124b0000aa0001ull);
    zb_device_t *j = zb_dev_find(0x00124b0000aa0001ull);
    reset();
    zb_core_lock(); zb_core_notify(j, "interviewFinished"); zb_core_notify(j, "interviewFailed"); zb_core_unlock();
    zb_change_flush();
    CHECK(s_nr == 2 && s_r[0].kind == ZB_CH_INTERVIEW && s_r[0].status == 0 && s_r[1].kind == ZB_CH_INTERVIEW && s_r[1].status == 1);
    reset();
    zb_evt_t lv = {.type = ZB_EVT_DEV_LEAVE, .ieee = 0x00124b0000aa0001ull, .nwk = 0x2222, .status = 0};
    post_run(&lv);
    CHECK(count(ZB_CH_LEFT) == 1 && s_r[find(ZB_CH_LEFT, NULL)].ieee == 0x00124b0000aa0001ull);

    // offline (availability expiry in the glue tick), online again with the next frame
    int on_before = xzg_zigbee_online();
    reset();
    d->seen_ms = zb_ms() - 48u * 3600u * 1000u;
    core_step_tick();
    i = find(ZB_CH_OFFLINE, NULL);
    CHECK(i >= 0 && s_r[i].ieee == ieee && d->offline);
    CHECK(xzg_zigbee_online() == on_before - 1);
    reset(); aps(0x16b6, 0x0006, on, sizeof(on));
    CHECK(count(ZB_CH_ONLINE) == 1 && !d->offline && xzg_zigbee_online() == on_before);

    // set result: the device reports back -> status 0, key = first key of the set
    reset();
    CHECK(xzg_zigbee_set(ieee, 1, "{\"status\":\"off\",\"level\":3}") == ESP_OK);
    post_run(NULL);
    aps(0x16b6, 0x0006, off, sizeof(off));
    i = find(ZB_CH_SET_RESULT, "status");
    CHECK(i >= 0 && s_r[i].status == 0 && s_r[i].ieee == ieee);
    // no answer: resent once after 3 s, then status 1
    reset();
    CHECK(xzg_zigbee_set(ieee, 1, "{\"status\":\"on\"}") == ESP_OK);
    post_run(NULL);
    usleep(3100 * 1000); core_step_tick(); // glue: 3 s without an answer
    usleep(3100 * 1000); core_step_tick(); // glue: 3 s without an answer
    zb_change_flush();
    i = find(ZB_CH_SET_RESULT, "status");
    CHECK(i >= 0 && s_r[i].status == 1);
    CHECK(xzg_zigbee_set(ieee, 1, NULL) == ESP_ERR_INVALID_ARG && xzg_zigbee_set(ieee, 1, "") == ESP_ERR_INVALID_ARG);

    // ring overflow: 20 records in one locked step -> 16 delivered, the 4 oldest dropped and counted
    reset();
    uint32_t drops = zb_change_drops();
    zb_core_lock();
    for (int k = 0; k < 20; k++) zb_change_add(ZB_CH_INTERVIEW, d, 0, 0, NULL, NULL, NULL, k);
    zb_core_unlock();
    zb_change_flush();
    CHECK(s_nr == ZB_CHANGE_RING && s_r[0].status == 4 && s_r[15].status == 19 && zb_change_drops() == drops + 4);
    st = xzg_zigbee_status_json();
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(st, "changeDrops")) == drops + 4);
    cJSON_Delete(st);

    // a long string is cut and stays a JSON string
    reset();
    cJSON *ls = cJSON_CreateString("0123456789012345678901234567890123456789012345678901234567890123456789");
    zb_change_add(ZB_CH_VALUE, d, 0, 0, "text", ls, NULL, 0);
    cJSON_Delete(ls);
    zb_change_flush();
    CHECK(s_nr == 1 && s_r[0].val[0] == '"' && s_r[0].val[strlen(s_r[0].val) - 1] == '"' && strlen(s_r[0].val) == 47);

    CHECK(s_locked == 0); // the subscriber never ran with the core lock held
    char rm[48];
    snprintf(rm, sizeof(rm), "rm -rf %s", dir);
    if (system(rm)) return 2;
    printf("test_change: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

// A set of a device, from the web API and from MQTT, through the core queue, on_cmd(), the glue and the handlers, must leave
// as an APS frame. The other tests stub the core or call the handlers directly and do not see a break between them.
#include <stdlib.h>
#include <unistd.h> // mkdtemp on macOS
#include "../src/zb_core.c"
esp_err_t zb_core_set_values(uint64_t ieee, uint8_t ep, const cJSON *values); // zb_http.h needs the IDF web server
#include "zb_mqtt.h"

void zb_sse_send(const char *event, const char *json) { (void)event; (void)json; } // zb_http.c is not linked

static int fails, checks, s_n;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static struct { uint16_t nwk, cluster, len; uint8_t ep, data[32]; bool group; } s_tx;
static esp_err_t f_send(const zb_aps_tx_t *t)
{
    s_n++;
    s_tx.nwk = t->dst_nwk;
    s_tx.cluster = t->cluster;
    s_tx.ep = t->dst_ep;
    s_tx.group = t->group;
    s_tx.len = t->len;
    memcpy(s_tx.data, t->data, t->len < sizeof(s_tx.data) ? t->len : sizeof(s_tx.data));
    return ESP_OK;
}
static int s_permits; static uint8_t s_permit_s; static uint16_t s_permit_nwk;
static esp_err_t f_permit(uint8_t seconds, uint16_t nwk) { s_permits++; s_permit_s = seconds; s_permit_nwk = nwk; return ESP_OK; }
static const zb_adapter_ops_t s_fake = {.name = "fake", .send_aps = f_send, .permit_join = f_permit};

static int t_pub(const char *t, const char *d, int len, int qos, int retain) { (void)t; (void)d; (void)len; (void)qos; (void)retain; return 0; }
static int t_sub(const char *t, int qos) { (void)t; (void)qos; return 0; }
static const char *t_base(void) { return "T"; }
static const zb_mqtt_io_t s_io = {.pub = t_pub, .sub = t_sub, .base = t_base, .now_ms = zb_ms};

static int run(void) // what the core task does with the queue; returns the frames sent
{
    zb_evt_t e;
    s_n = 0;
    memset(&s_tx, 0, sizeof(s_tx));
    while (zb_queue_recv(c.q, &e, 10)) {
        zb_core_lock();
        dispatch(&e);
        zb_core_unlock();
        zb_free(e.data);
    }
    return s_n;
}
static esp_err_t web(uint64_t ieee, uint8_t ep, const char *json)
{
    cJSON *v = cJSON_Parse(json);
    esp_err_t e = zb_core_set_values(ieee, ep, v);
    cJSON_Delete(v);
    return e;
}
static bool sent(uint16_t nwk, uint8_t ep, uint16_t cluster, uint8_t cmd)
{
    return s_tx.nwk == nwk && s_tx.ep == ep && s_tx.cluster == cluster && !s_tx.group && s_tx.len >= 3 && s_tx.data[2] == cmd;
}

static void aps(uint16_t nwk, uint16_t cluster, const uint8_t *z, uint16_t len) // a frame of a device, as the adapter gives it
{
    zb_evt_t e = {.type = ZB_EVT_APS_RX, .nwk = nwk, .profile = 0x0104, .cluster = cluster, .src_ep = 1, .dst_ep = 1, .data = (uint8_t *)z, .len = len};
    s_n = 0;
    memset(&s_tx, 0, sizeof(s_tx));
    zb_core_lock();
    dispatch(&e);
    zb_core_unlock();
}

int main(void)
{
    const uint64_t ieee = 0x7c2c67fffe5890b4ull;
    char dir[] = "/tmp/zbsetXXXXXX";
    if (!mkdtemp(dir)) return 2;
    c.a = &s_fake;
    c.q = zb_queue_new(sizeof(zb_evt_t), 16);
    c.lock = zb_mutex_new();
    zb_port_set_root(dir);
    zb_devdb_init(dir, 8);
    zb_mqtt_set_io(&s_io);
    zb_glue_init("");
    c.ready = true;
    // #43: permit join 180 s. Half way a router joins and, by BDB network steering, broadcasts Mgmt_Permit_Join 180 s;
    // Z-Stack reports it as ZDO_PERMIT_JOIN_IND. Our deadline must not move, and at its end the core must close the
    // whole network by broadcast (the radio's own timer would not close the routers the joiner reopened).
    CHECK(zb_permit_join(180) == ESP_OK && run() == 0 && s_permits == 1 && s_permit_s == 180);
    CHECK(zb_core_permit_left() == 180);
    c.permit_until = zb_ms() + 90000u; // 90 s of the window have passed
    zb_evt_t pe = {.type = ZB_EVT_PERMIT, .status = 180};
    zb_core_post(&pe);
    run();
    CHECK(zb_core_permit_left() <= 90 && zb_core_permit_left() >= 89); // not 180 again
    tick();
    CHECK(s_permits == 1); // still inside the window: nothing sent
    c.permit_until = zb_ms() - 1;
    tick();
    CHECK(s_permits == 2 && s_permit_s == 0 && s_permit_nwk == 0xFFFC && zb_core_permit_left() == 0);
    tick();
    CHECK(s_permits == 2); // closed once
    zb_core_post(&pe); // a window opened by someone else: we requested nothing, nothing shown
    run();
    CHECK(zb_core_permit_left() == 0);
    CHECK(zb_permit_join(0) == ESP_OK && run() == 0 && s_permits == 3 && s_permit_s == 0 && zb_core_permit_left() == 0);
    tick();
    CHECK(s_permits == 3);


    const uint16_t in[] = {0, 3, 10, 6, 8};
    zb_device_t *d = zb_devdb_add(ieee, 0x16b6);
    const uint16_t in2[] = {0x040d};
    zb_dev_set_ep(d, 2, 0x0104, 0x0002, in2, 1, NULL, 0); // listed first, has no On/Off: MQTT gives no endpoint
    zb_dev_set_ep(d, 1, 0x0104, 0x0101, in, 5, NULL, 0);
    d->interview = ZB_IV_DONE;
    d->lib_state = ZB_LIB_MISSING; // generic mode
    d->active = d->rx_on_idle = true;

    // web API
    CHECK(web(ieee, 1, "{\"status\":\"on\"}") == ESP_OK && run() == 1 && sent(0x16b6, 1, 0x0006, 0x01));
    CHECK(web(ieee, 1, "{\"status\":\"off\"}") == ESP_OK && run() == 1 && sent(0x16b6, 1, 0x0006, 0x00));
    CHECK(web(ieee, 1, "{\"level\":60}") == ESP_OK && run() == 1 && sent(0x16b6, 1, 0x0008, 0x04) && s_tx.data[3] == 60);
    // MQTT, both topic forms
    const char *t1 = "T/zigbee/7c2c67fffe5890b4/set", *t2 = "T/zigbee/7c2c67fffe5890b4/set/status";
    CHECK(zb_mqtt_on_data(t1, strlen(t1), "{\"status\":\"on\"}", 15) && run() == 1 && sent(0x16b6, 1, 0x0006, 0x01));
    CHECK(zb_mqtt_on_data(t2, strlen(t2), "off", 3) && run() == 1 && sent(0x16b6, 1, 0x0006, 0x00));
    // unknown device: nothing sent, no crash
    CHECK(web(0x1122334455667788ull, 1, "{\"status\":\"on\"}") == ESP_OK && run() == 0);

    // BUG 1: a set during the interview is deferred (it took the place of the interview requests), sent when it is done
    zb_device_t *d2 = zb_devdb_add(0x00124b0000aa0001ull, 0x2222);
    zb_dev_set_ep(d2, 1, 0x0104, 0x0101, in, 5, NULL, 0);
    d2->interview = ZB_IV_BASIC;
    d2->active = d2->rx_on_idle = true;
    CHECK(web(d2->ieee, 1, "{\"status\":\"on\"}") == ESP_OK && run() == 0);
    s_n = 0;
    zb_glue_tick(); // still interviewing: nothing
    CHECK(s_n == 0);
    d2->interview = ZB_IV_DONE;
    d2->lib_state = ZB_LIB_PENDING; // library lookup running: still deferred
    zb_glue_tick();
    CHECK(s_n == 0);
    d2->lib_state = ZB_LIB_MISSING;
    memset(&s_tx, 0, sizeof(s_tx));
    zb_glue_tick();
    CHECK(s_n >= 1 && sent(0x2222, 1, 0x0006, 0x01));
    s_n = 0;
    zb_glue_tick(); // sent once
    CHECK(s_n == 0);

    // BUG 1: interview finished without the Basic answer (timed out): any later message asks Basic again, the answer
    // finishes it with the model (library lookup, name)
    zb_device_t *d4 = zb_devdb_add(0x00124b0000aa0004ull, 0x4444);
    const uint16_t in4[] = {0x0000, 0x0402};
    zb_dev_set_ep(d4, 1, 0x0104, 0x0302, in4, 2, NULL, 0);
    d4->interview = ZB_IV_DONE;
    d4->lib_state = ZB_LIB_GENERIC;
    d4->bound = true; // the fake adapter has no get_info: no bindings in this test
    snprintf(d4->name, sizeof(d4->name), "00124b0000aa0004");
    const uint8_t temp_rep[] = {0x18, 0x10, 0x0A, 0x00, 0x00, 0x29, 0x34, 0x08};
    aps(0x4444, 0x0402, temp_rep, sizeof(temp_rep));
    CHECK(s_tx.nwk == 0x4444 && s_tx.cluster == 0x0000 && s_tx.data[2] == 0x00); // Read Attributes Basic
    aps(0x4444, 0x0402, temp_rep, sizeof(temp_rep));
    CHECK(s_n == 0 || s_tx.cluster != 0x0000); // rate limited
    const uint8_t basic_rsp[] = {0x18, 0x11, 0x01, 0x05, 0x00, 0x00, 0x42, 0x05, 'T', 'H', '0', '1', 'X', 0x07, 0x00, 0x00, 0x30, 0x03};
    aps(0x4444, 0x0000, basic_rsp, sizeof(basic_rsp));
    CHECK(!strcmp(d4->model, "TH01X") && d4->power_source == 0x03 && d4->interview == ZB_IV_DONE && !strcmp(d4->name, "TH01X") && d4->lib_hash);

    // BUG 3: ZigUSB C6 reports the same voltage in 0x0505 (AC, divisor 100) and 0x0100 (DC): both scaled
    zb_device_t *d3 = zb_devdb_add(0x404ccafffe42c298ull, 0xd8b9);
    const uint16_t in3[] = {0x0000, 0x0006, 0x0B04};
    zb_dev_set_ep(d3, 1, 0x0104, 0x0002, in3, 3, NULL, 0);
    d3->interview = ZB_IV_DONE;
    d3->lib_state = ZB_LIB_MISSING;
    d3->active = d3->rx_on_idle = true;
    d3->power_source = 0x04;
    d3->bound = true;
    const uint8_t ac_scal[] = {0x18, 0x20, 0x01, 0x00, 0x06, 0x00, 0x21, 0x01, 0x00, 0x01, 0x06, 0x00, 0x21, 0x64, 0x00};
    aps(0xd8b9, 0x0B04, ac_scal, sizeof(ac_scal));
    const uint8_t dc_unsup[] = {0x18, 0x21, 0x01, 0x00, 0x02, 0x86, 0x01, 0x02, 0x86};
    aps(0xd8b9, 0x0B04, dc_unsup, sizeof(dc_unsup));
    const uint8_t rep_ac[] = {0x18, 0x22, 0x0A, 0x05, 0x05, 0x21, 0x04, 0x02}; // 516
    const uint8_t rep_dc[] = {0x18, 0x23, 0x0A, 0x00, 0x01, 0x29, 0x04, 0x02}; // 516
    aps(0xd8b9, 0x0B04, rep_ac, sizeof(rep_ac));
    cJSON *v = cJSON_GetObjectItem(d3->state, "voltage");
    CHECK(cJSON_IsNumber(v) && v->valuedouble > 5.15 && v->valuedouble < 5.17);
    aps(0xd8b9, 0x0B04, rep_dc, sizeof(rep_dc));
    v = cJSON_GetObjectItem(d3->state, "voltage");
    CHECK(cJSON_IsNumber(v) && v->valuedouble > 5.15 && v->valuedouble < 5.17); // was 516
    // the device's own DC scaling wins over the copied AC one
    const uint8_t dc_scal[] = {0x18, 0x24, 0x01, 0x00, 0x02, 0x00, 0x21, 0x01, 0x00, 0x01, 0x02, 0x00, 0x21, 0x0A, 0x00};
    aps(0xd8b9, 0x0B04, dc_scal, sizeof(dc_scal));
    aps(0xd8b9, 0x0B04, rep_dc, sizeof(rep_dc));
    v = cJSON_GetObjectItem(d3->state, "voltage");
    CHECK(cJSON_IsNumber(v) && v->valuedouble > 51.5 && v->valuedouble < 51.7);

    // BUG 2: power names in the API
    cJSON *dj = zb_dev_json(d3, false);
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(dj, "power")), "dc") && !cJSON_GetObjectItem(dj, "batteryBackup"));
    cJSON_Delete(dj);
    d3->power_source = 0x81;
    dj = zb_dev_json(d3, false);
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(dj, "power")), "mains") && cJSON_IsTrue(cJSON_GetObjectItem(dj, "batteryBackup")));
    cJSON_Delete(dj);

    char rm[48];
    snprintf(rm, sizeof(rm), "rm -rf %s", dir);
    if (system(rm)) return 2;
    printf("test_set: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

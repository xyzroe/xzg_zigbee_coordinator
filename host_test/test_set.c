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
static const zb_adapter_ops_t s_fake = {.name = "fake", .send_aps = f_send};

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

    char rm[48];
    snprintf(rm, sizeof(rm), "rm -rf %s", dir);
    if (system(rm)) return 2;
    printf("test_set: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

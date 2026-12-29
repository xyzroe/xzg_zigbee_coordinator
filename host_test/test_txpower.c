// TX power and radio counters through the real core (zb_core.c included) with a fake adapter: the value is sent only
// with the network up, a refused value and "back to default" are shown in the status, send confirmations and chip
// counters add up, a reset clears them (the chip first).
#include <stdlib.h>
#include <unistd.h> // mkdtemp on macOS
#include "../src/zb_core.c"
void zb_sse_send(const char *event, const char *json) { (void)event; (void)json; }

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static int s_set_calls, s_reads;
static int8_t s_last = 99;
static zb_adapter_info_t s_info;
static esp_err_t f_info(zb_adapter_info_t *o) { *o = s_info; return ESP_OK; }
static esp_err_t f_txp(int8_t dbm)
{
    s_set_calls++;
    s_last = dbm;
    if (dbm > 20)
        return ESP_ERR_INVALID_ARG; // beyond the PA
    s_info.tx_power = dbm > 10 ? 10 : dbm; // clamps like an NCP
    s_info.tx_power_known = true;
    return ESP_OK;
}
static esp_err_t f_cnt(zb_radio_counters_t *acc)
{
    s_reads++;
    uint8_t b[66] = {0};
    b[0] = 5;  // MAC rx broadcast
    b[64] = 2; // PHY CCA fail (32)
    zb_rc_ember(acc, b, sizeof(b));
    return ESP_OK;
}
static const zb_adapter_ops_t s_fake = {.name = "fake", .get_info = f_info, .set_tx_power = f_txp, .read_counters = f_cnt};

static void tx(uint8_t st)
{
    zb_evt_t e = {.type = ZB_EVT_TX_STATUS, .status = st};
    zb_core_lock();
    dispatch(&e);
    zb_core_unlock();
}

static const char *status_str(const char *k, char *buf, size_t n)
{
    cJSON *j = xzg_zigbee_status_json();
    cJSON *v = cJSON_GetObjectItem(j, k);
    if (!v) snprintf(buf, n, "-");
    else if (cJSON_IsNull(v)) snprintf(buf, n, "null");
    else if (cJSON_IsNumber(v)) snprintf(buf, n, "%d", v->valueint);
    else snprintf(buf, n, "%s", v->valuestring);
    cJSON_Delete(j);
    return buf;
}

int main(void)
{
    char dir[] = "/tmp/zbtxpXXXXXX", b[24];
    if (!mkdtemp(dir)) return 2;
    c.a = &s_fake;
    c.q = zb_queue_new(sizeof(zb_evt_t), 16);
    c.lock = zb_mutex_new();
    zb_port_set_root(dir);
    zb_devdb_init(dir, 8);
    zb_rc_init(&c.rc, false, true);
    c.rc_since = c.rc_polled = zb_ms();
    c.ready = true;
    c.state = "starting";

    // default: nothing sent, the power the radio reports is shown
    s_info.tx_power = 3;
    s_info.tx_power_known = true;
    CHECK(!strcmp(status_str("txPowerSet", b, sizeof(b)), "default") && !strcmp(status_str("txPower", b, sizeof(b)), "3"));
    CHECK(!strcmp(status_str("txPowerError", b, sizeof(b)), "-"));
    // a setting while the network is down waits for it
    CHECK(xzg_zigbee_set_tx_power(true, 8) == ESP_OK);
    tick();
    CHECK(s_set_calls == 0);
    c.state = "up";
    tick();
    CHECK(s_set_calls == 1 && s_last == 8 && !strcmp(status_str("txPower", b, sizeof(b)), "8"));
    CHECK(!strcmp(status_str("txPowerSet", b, sizeof(b)), "8"));
    tick();
    CHECK(s_set_calls == 1); // once
    // clamped by the radio: the real value is shown
    xzg_zigbee_set_tx_power(true, 15);
    tick();
    CHECK(!strcmp(status_str("txPower", b, sizeof(b)), "10") && !strcmp(status_str("txPowerSet", b, sizeof(b)), "15"));
    // refused
    xzg_zigbee_set_tx_power(true, 30);
    tick();
    CHECK(!strcmp(status_str("txPowerError", b, sizeof(b)), "refused") && !strcmp(status_str("txPower", b, sizeof(b)), "10"));
    // back to default: nothing sent, the radio keeps the value until its reset
    int calls = s_set_calls;
    xzg_zigbee_set_tx_power(false, 0);
    tick();
    CHECK(s_set_calls == calls && !strcmp(status_str("txPowerError", b, sizeof(b)), "resetNeeded"));
    // a restart of the network (bring_up path): the setting is sent again
    xzg_zigbee_set_tx_power(true, 5);
    tick();
    c.txp_pending = c.cfg.tx_power_set; // what bring_up() does after a successful start
    tick();
    CHECK(s_last == 5 && s_set_calls == calls + 2 && !strcmp(status_str("txPowerError", b, sizeof(b)), "-"));

    // counters: send confirmations at once, chip counters every 60 s
    tx(0); tx(0); tx(0x66);
    zb_radio_counters_t rc;
    uint32_t since = 99;
    CHECK(xzg_zigbee_counters(&rc, &since) && rc.tx_ok == 2 && rc.tx_fail == 1 && rc.mac_rx == 0 && since < 5);
    CHECK(rc.no_ack == ZB_RC_NA && rc.no_route == ZB_RC_NA); // EZSP-like: no Z-Stack buckets
    tick();
    CHECK(s_reads == 0);
    c.rc_polled = zb_ms() - 60001;
    tick();
    xzg_zigbee_counters(&rc, NULL);
    CHECK(s_reads == 1 && rc.mac_rx == 5 && rc.cca_fail == 2);
    // reset: the chip is read-and-cleared first, then everything is zero
    xzg_zigbee_counters_reset();
    CHECK(c.rc_reset); // waits for the core task (network up, chip counters)
    tick();
    xzg_zigbee_counters(&rc, NULL);
    CHECK(s_reads == 2 && rc.mac_rx == 0 && rc.tx_ok == 0 && rc.cca_fail == 0 && !c.rc_reset && rc.no_ack == ZB_RC_NA);
    // network down: reset right away, no chip access
    c.state = "down";
    tx(0);
    xzg_zigbee_counters_reset();
    xzg_zigbee_counters(&rc, NULL);
    CHECK(rc.tx_ok == 0 && s_reads == 2);

    printf("test_txpower: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

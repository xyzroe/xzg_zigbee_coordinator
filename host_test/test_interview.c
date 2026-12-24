// Interview of a sleepy LUMI device (homed interviewTimeoutHandler / parseAttribute): the model comes in a Basic
// report sent on join while ZDO requests stay unanswered.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "zb_core_int.h"
#include "zb_lib.h"
#include "zb_port.h"
#include "zb_power.h"
#include "zb_zclf.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t now_ms;
static int zdo_sent, zcl_sent, saved;
static char last_event[32];
uint32_t zb_ms(void) { return now_ms; }
static esp_err_t send_zdo(uint16_t dst, uint16_t cl, const uint8_t *d, uint16_t n) { zdo_sent++; return ESP_OK; }
static zb_adapter_ops_t ops = {.send_zdo = send_zdo};
const zb_adapter_ops_t *zb_core_adapter(void) { return &ops; }
uint8_t zb_core_tsn(void) { return 7; }
esp_err_t zb_core_send_zcl(const zb_device_t *d, uint8_t ep, uint16_t cl, const uint8_t *z, uint16_t n) { zcl_sent++; return ESP_OK; }
esp_err_t zb_core_save(const zb_device_t *d) { saved++; return ESP_OK; }
void zb_core_notify(const zb_device_t *d, const char *ev) { snprintf(last_event, sizeof(last_event), "%s", ev); }
uint32_t zb_lib_hash(const char *m, const char *o) { return 1; }
esp_err_t zb_lib_request(uint32_t h, const char *m, const char *o) { return ESP_FAIL; }
void zb_log(char l, const char *t, const char *f, ...) {}
void zb_dev_free_eps(zb_device_t *d) {}
zb_endpoint_t *zb_dev_set_ep(zb_device_t *d, uint8_t ep, uint16_t p, uint16_t id, const uint16_t *in, uint8_t ni,
                             const uint16_t *out, uint8_t no) { return NULL; }
void zb_ieee_str(uint64_t ieee, char out[17]) { snprintf(out, 17, "%016llx", (unsigned long long)ieee); }

// Basic report 0x0005 "lumi.sensor_motion" as received from 00158d000122a8e8 (fc 18, tsn 11, cmd 0a)
static const uint8_t REPORT[] = {0x18, 0x11, 0x0a, 0x05, 0x00, 0x42, 0x12, 'l', 'u', 'm', 'i', '.', 's', 'e', 'n',
                                 's', 'o', 'r', '_', 'm', 'o', 't', 'i', 'o', 'n'};

static bool basic_rx(zb_device_t *d)
{
    zb_evt_t e = {.type = ZB_EVT_APS_RX, .cluster = 0x0000, .profile = 0x0104, .data = (uint8_t *)REPORT,
                  .len = sizeof(REPORT)};
    return zb_iv_on_zcl(d, &e);
}

int main(void)
{
    // 1. report arrives while node descriptor requests time out -> finished on the interview timeout
    zb_device_t d = {.ieee = 0x00158d000122a8e8ULL, .nwk = 0xfbef};
    now_ms = 1000;
    zb_iv_start(&d);
    CHECK(d.interview == ZB_IV_NODE_DESC && zdo_sent == 1);
    CHECK(!basic_rx(&d)); // report: not swallowed, model stored
    CHECK(!strcmp(d.model, "lumi.sensor_motion") && d.interview == ZB_IV_NODE_DESC);
    now_ms += 5000;
    zb_iv_tick();
    CHECK(d.interview == ZB_IV_DONE && !strcmp(last_event, "interviewFinished"));
    CHECK(!strcmp(d.manuf, "LUMI") && d.manuf_code == 0x1037 && d.power_source == ZB_PS_BATTERY);
    CHECK(!strcmp(d.name, "lumi.sensor_motion") && zdo_sent == 1);

    // 2. interview already failed, the report comes later -> finished at once
    zb_device_t f = {.ieee = 0x00158d0001000001ULL, .nwk = 0x1234, .interview = ZB_IV_FAILED};
    CHECK(!basic_rx(&f));
    CHECK(f.interview == ZB_IV_DONE && f.power_source == ZB_PS_BATTERY);

    // 3. finished devices are untouched; non-LUMI device still fails after the retries
    zb_device_t g = {.ieee = 2, .nwk = 0x2222, .interview = ZB_IV_DONE, .model = "TS0001"};
    CHECK(!basic_rx(&g) && !strcmp(g.model, "TS0001"));
    // ... a finished device WITHOUT a model (Basic step timed out) takes it from a later Basic report: interview finished again
    zb_device_t m = {.ieee = 4, .nwk = 0x4444, .interview = ZB_IV_DONE};
    CHECK(!basic_rx(&m) && m.model[0] && m.interview == ZB_IV_DONE && !strcmp(last_event, "interviewFinished"));
    // ... except the application version (homed version(), LUMI FP1 data point layout): stored and saved
    static const uint8_t VER[] = {0x18, 0x12, 0x0a, 0x01, 0x00, 0x20, 0x3c};
    zb_evt_t ve = {.type = ZB_EVT_APS_RX, .cluster = 0x0000, .profile = 0x0104, .data = (uint8_t *)VER, .len = sizeof(VER)};
    int sv = saved;
    CHECK(!zb_iv_on_zcl(&g, &ve) && g.version == 60 && saved == sv + 1 && !strcmp(g.model, "TS0001"));
    CHECK(!zb_iv_on_zcl(&g, &ve) && saved == sv + 1); // unchanged: not saved again
    zb_device_t h = {.ieee = 3, .nwk = 0x3333};
    zb_iv_start(&h);
    for (int i = 0; i < 6; i++) {
        now_ms += 30000;
        zb_iv_tick();
    }
    CHECK(h.interview == ZB_IV_FAILED && !strcmp(last_event, "interviewFailed"));

    {   // homed Time cluster read answer and IKEA group binding frame
        uint8_t z[64], b[32];
        static const uint8_t ids[] = { 0x00, 0x00, 0x02, 0x00, 0x07, 0x00, 0x05, 0x00 };
        size_t n = zclf_build_time_rsp(z, sizeof(z), 0x42, 0, ids, sizeof(ids), 946684800 + 1000, 3600, false);
        CHECK(n == 3 + 8 * 3 + 3 && z[0] == 0x18 && z[1] == 0x42 && z[2] == 0x01);
        CHECK(z[3] == 0x00 && z[5] == 0 && z[6] == 0xE2 && z[7] == 0xE8 && z[8] == 0x03);            // UTC 1000
        CHECK(z[13] == 0x00 && z[14] == 0x2B && z[15] == 0x10 && z[16] == 0x0E);                       // zone 3600
        CHECK(z[21] == 0x00 && z[22] == 0x23 && z[23] == 0xF8 && z[24] == 0x11);                       // local 4600
        CHECK(z[27] == 0x05 && z[29] == 0x86);                                                         // unsupported
        n = zclf_build_time_rsp(z, sizeof(z), 1, 0, ids, 2, 946684800 + 1000, 3600, true);
        CHECK(z[7] == 0xF8 && z[8] == 0x11);                                                           // option utcTime
        CHECK(zdo_build_bind_group(b, 0x0102030405060708ULL, 1, 0x0006, 0x0385) == 14 && b[11] == 0x01 && b[12] == 0x85 && b[13] == 0x03);
    }
    printf("test_interview: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

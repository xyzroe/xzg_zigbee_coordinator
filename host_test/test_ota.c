// OTA Upgrade server (core/ota.c): frame builders byte-exact vs ZCL spec 11.13 + the session state machine against
// stubbed core calls (the test plays the OTA client: Query Next Image, Image Block Requests, Upgrade End).
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "zb_core_int.h"
#include "zb_ota.h"
#include "zb_zclf.h"
#ifndef ESP_ERR_INVALID_VERSION
#define ESP_ERR_INVALID_VERSION 0x10A
#endif

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t now_ms = 1000;
static uint8_t tx[128]; static uint16_t tx_len; static int tx_n; static uint8_t tx_ep;
static int hooks; static zb_ota_status_t last_hook;
uint32_t zb_ms(void) { return now_ms; }
uint8_t zb_core_tsn(void) { return 0x42; }
esp_err_t zb_core_send_zcl(const zb_device_t *d, uint8_t ep, uint16_t cl, const uint8_t *z, uint16_t n)
{
    memcpy(tx, z, n); tx_len = n; tx_n++; tx_ep = ep; return ESP_OK;
}
void zb_log(char l, const char *t, const char *f, ...) {}
void zb_core_lock(void) {}
void zb_core_unlock(void) {}
void zb_ieee_str(uint64_t ieee, char out[17]) { snprintf(out, 17, "%016llx", (unsigned long long)ieee); }
void zb_hook_ota(const zb_ota_status_t *s) { hooks++; last_hook = *s; }

static uint16_t outcl[] = {0x0019};
static zb_endpoint_t ep1 = {.ep = 2, .n_out = 1, .out = outcl};
static zb_device_t dev1 = {.ieee = 0x1111, .nwk = 0x1234, .n_ep = 1, .ep = &ep1};
static zb_device_t dev2 = {.ieee = 0x2222, .nwk = 0x5678};
zb_device_t *zb_dev_find(uint64_t ieee) { return ieee == dev1.ieee ? &dev1 : ieee == dev2.ieee ? &dev2 : NULL; }

static bool eq(const uint8_t *a, const uint8_t *b, size_t n) { return !memcmp(a, b, n); }
static bool rx(zb_device_t *d, const uint8_t *z, uint16_t n)
{
    zb_evt_t e = {.type = ZB_EVT_APS_RX, .ieee = d->ieee, .nwk = d->nwk, .src_ep = 2, .dst_ep = 1, .cluster = 0x0019, .profile = 0x0104,
                  .len = n, .data = (uint8_t *)z};
    tx_len = 0;
    return zb_ota_on_zcl(d, &e);
}
static void qni(zb_device_t *d, uint16_t m, uint16_t t, uint32_t v)
{
    uint8_t z[] = {0x01, 0x10, 0x01, 0x00, m, m >> 8, t, t >> 8, v, v >> 8, v >> 16, v >> 24};
    rx(d, z, sizeof(z));
}
static void block(zb_device_t *d, uint32_t off, uint8_t max)
{
    uint8_t z[] = {0x01, 0x11, 0x03, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, off, off >> 8, off >> 16, off >> 24, max};
    rx(d, z, sizeof(z));
}
static void tick(uint32_t adv) { now_ms += adv; tx_len = 0; zb_ota_tick(); }

#define IMG "/tmp/zb_ota_test.ota"
static void mkimg(uint32_t body)
{
    uint8_t h[56] = {0};
    uint32_t total = 56 + body;
    h[0] = 0x1E; h[1] = 0xF1; h[2] = 0xEE; h[3] = 0x0B; h[4] = 0; h[5] = 1; h[6] = 56; h[8] = 0;
    h[10] = 0x34; h[11] = 0x12; h[12] = 0x42; h[13] = 0x00; h[14] = 4; h[15] = 3; h[16] = 2; h[17] = 1; h[18] = 2;
    h[52] = total; h[53] = total >> 8; h[54] = total >> 16; h[55] = total >> 24;
    FILE *f = fopen(IMG, "wb");
    fwrite(h, 1, 56, f);
    for (uint32_t i = 0; i < body; i++) fputc((int)(i & 0xFF), f);
    fclose(f);
}

static void test_frames(void)
{
    uint8_t b[96];
    size_t n = zb_ota_build_notify(b, 7);
    CHECK(n == 5 && eq(b, (uint8_t[]){0x19, 7, 0x00, 0x00, 100}, 5));
    n = zb_ota_build_qni_rsp(b, 9, 0x00, 0x1234, 0x0042, 0x01020304, 0x00012345);
    CHECK(n == 16 && eq(b, (uint8_t[]){0x19, 9, 0x02, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, 0x45, 0x23, 0x01, 0}, 16));
    n = zb_ota_build_qni_rsp(b, 9, 0x98, 1, 2, 3, 4);
    CHECK(n == 4 && eq(b, (uint8_t[]){0x19, 9, 0x02, 0x98}, 4));
    n = zb_ota_build_block_rsp(b, 5, 0x00, 0x1234, 0x0042, 0x01020304, 0x100, (uint8_t[]){0xAA, 0xBB}, 2);
    CHECK(n == 19 && eq(b, (uint8_t[]){0x19, 5, 0x05, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, 0x00, 0x01, 0, 0, 2, 0xAA, 0xBB}, 19));
    n = zb_ota_build_block_rsp(b, 5, 0x95, 0, 0, 0, 0, NULL, 0);
    CHECK(n == 4 && eq(b, (uint8_t[]){0x19, 5, 0x05, 0x95}, 4));
    n = zb_ota_build_end_rsp(b, 6, 0x1234, 0x0042, 0x01020304);
    CHECK(n == 19 && eq(b, (uint8_t[]){0x19, 6, 0x07, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0}, 19));
    n = zb_ota_build_read_attrs(b, 3);
    CHECK(n == 11 && eq(b, (uint8_t[]){0x08, 3, 0x00, 0x02, 0, 0x01, 0, 0x08, 0, 0x06, 0}, 11));
}

static void test_session(void)
{
    zb_ota_status_t s;
    mkimg(200); // total 256 = 4 blocks of 64
    // query: read attrs + notify, read-attr rsp fills the device info
    CHECK(zb_ota_query(0x1111) == ESP_OK);
    tx_n = 0; tick(100);
    CHECK(tx_n == 2 && tx_ep == 2 && tx[0] == 0x19 && tx[2] == 0x00); // last: Image Notify to ep 2 (0x0019 out)
    uint8_t rr[] = {0x18, 0x42, 0x01, 0x02, 0x00, 0x00, 0x23, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x21, 0x34, 0x12,
                    0x08, 0x00, 0x86, 0x06, 0x00, 0x00, 0x20, 0x00};
    CHECK(rx(&dev1, rr, sizeof(rr)));
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_IDLE && s.dev_known && s.dev_file_ver == 0x01000000 && s.dev_manuf == 0x1234 && s.dev_upg_status == 0);
    // mismatch without force: refused (type 0x0042 attr unsupported -> 0, file has 0x0042)
    CHECK(zb_ota_start(0x1111, IMG, false) == ESP_ERR_INVALID_VERSION);
    CHECK(zb_ota_start(0x1111, "/nonexistent", true) == ESP_ERR_NOT_FOUND);
    CHECK(zb_ota_start(0x1111, IMG, true) == ESP_OK);
    CHECK(zb_ota_start(0x2222, IMG, true) == ESP_ERR_INVALID_STATE);
    tick(100);
    CHECK(tx_len == 5 && tx[2] == 0x00); // Image Notify
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_WAIT_QUERY && s.total == 256);
    // other device asks: NO_IMAGE_AVAILABLE
    qni(&dev2, 0x1234, 0x0042, 1);
    CHECK(tx_len == 4 && tx[2] == 0x02 && tx[3] == 0x98);
    // our device asks (force: echo its manuf/type 0x5555/0x0001)
    qni(&dev1, 0x5555, 0x0001, 0x01000000);
    CHECK(tx_len == 16 && tx[1] == 0x10 && tx[3] == 0 && tx[4] == 0x55 && tx[5] == 0x55 && tx[6] == 1 && tx[8] == 4 && tx[12] == 0x00 && tx[13] == 0x01);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_TRANSFER);
    block(&dev1, 0, 100); // max 100 -> clipped to 64
    CHECK(tx_len == 17 + 64 && tx[3] == 0 && tx[16] == 64 && tx[17] == 0x1E && tx[18] == 0xF1);
    block(&dev1, 64, 50);
    CHECK(tx_len == 17 + 50 && tx[12] == 64 && tx[17] == 8); // body byte 8 at file offset 64
    block(&dev2, 0, 64);
    CHECK(tx_len == 4 && tx[3] == 0x95); // foreign block request: ABORT
    block(&dev1, 114, 64); block(&dev1, 178, 64);
    zb_ota_get(&s);
    CHECK(s.offset == 242 && s.pct == 94 && s.state == ZB_OTA_TRANSFER);
    block(&dev1, 242, 64);
    CHECK(tx_len == 17 + 14);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_VERIFY && s.pct == 100);
    uint8_t page[] = {0x01, 0x12, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0, 0x01, 0};
    rx(&dev1, page, sizeof(page));
    CHECK(tx_len == 5 && tx[2] == 0x0B && tx[4] == 0x81); // default rsp UNSUP_CLUSTER_COMMAND
    uint8_t end[] = {0x01, 0x13, 0x06, 0x00, 0x55, 0x55, 0x01, 0x00, 4, 3, 2, 1};
    rx(&dev1, end, sizeof(end));
    CHECK(tx_len == 19 && tx[2] == 0x07 && tx[3] == 0x55 && tx[7] == 4);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_DONE && s.dev_file_ver == 0x01020304 && last_hook.state == ZB_OTA_DONE);
    tx_n = 0; tick(61000);
    CHECK(tx_n == 1 && tx[0] == 0x08 && tx[2] == 0x00); // re-read the version after 60 s

    // strict (no force) with matching ids, then cancel mid-transfer -> ABORT -> CANCELLED
    CHECK(zb_ota_start(0x2222, IMG, false) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0x01020304); // same version: no image (HOMEd), session failed
    CHECK(tx_len == 4 && tx[3] == 0x98);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_FAILED && s.zcl_status == 0x98);
    CHECK(zb_ota_start(0x2222, IMG, false) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0x01000000); // older: ok (downgrade would be ok too)
    CHECK(tx_len == 16 && tx[3] == 0 && tx[4] == 0x34);
    CHECK(tx_ep == 2);
    block(&dev2, 0, 64);
    CHECK(zb_ota_cancel() == ESP_OK);
    block(&dev2, 64, 64);
    CHECK(tx_len == 4 && tx[3] == 0x95);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_CANCELLED && s.zcl_status == 0x95);
    CHECK(zb_ota_cancel() == ESP_ERR_INVALID_STATE);

    // timeouts: no QNI after 8 notifies -> FAILED; no block for 60 s -> FAILED
    CHECK(zb_ota_start(0x2222, IMG, false) == ESP_OK);
    tx_n = 0;
    for (int i = 0; i < 10; i++) tick(15000);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_FAILED && s.zcl_status == 0x94 && tx_n == 8);
    CHECK(zb_ota_start(0x2222, IMG, false) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    tick(30000);
    block(&dev2, 0, 64);
    tick(59000);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_TRANSFER);
    tick(2000);
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_FAILED && s.zcl_status == 0x94);
    // device rejects the image at the end
    CHECK(zb_ota_start(0x2222, IMG, false) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    uint8_t bad[] = {0x01, 0x14, 0x06, 0x96, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1};
    rx(&dev2, bad, sizeof(bad));
    zb_ota_get(&s);
    CHECK(s.state == ZB_OTA_FAILED && s.zcl_status == 0x96);
    // no session: QNI -> NO_IMAGE; non OTA cluster not consumed
    qni(&dev1, 1, 2, 3);
    CHECK(tx_len == 4 && tx[3] == 0x98);
    CHECK(hooks > 10);
    remove(IMG);
}

static void test_tuning(void)
{
    zb_ota_status_t s; zb_ota_tuning_t tn;
    mkimg(200);
    zb_ota_get_tuning(&tn);
    CHECK(tn.block_size == 64 && tn.min_block_period_ms == 0);
    CHECK(zb_ota_set_tuning(&(zb_ota_tuning_t){7, 0}) == ESP_ERR_INVALID_ARG);
    CHECK(zb_ota_set_tuning(&(zb_ota_tuning_t){65, 0}) == ESP_ERR_INVALID_ARG);
    CHECK(zb_ota_set_tuning(NULL) == ESP_ERR_INVALID_ARG);
    CHECK(zb_ota_set_tuning(&(zb_ota_tuning_t){32, 300}) == ESP_OK);
    CHECK(zb_ota_start(0x2222, IMG, true) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    block(&dev2, 0, 100);                       // capped by tuning: 32
    CHECK(tx_len == 17 + 32 && tx[16] == 32);
    int n0 = tx_n;
    block(&dev2, 32, 100);                      // too early: deferred
    CHECK(tx_n == n0);
    tick(100); CHECK(tx_n == n0);
    tick(100); CHECK(tx_n == n0);
    tick(100);                                  // 300 ms since the last response
    CHECK(tx_n == n0 + 1 && tx[12] == 32 && tx_len == 17 + 32);
    zb_ota_get(&s);
    CHECK(s.block_size == 32 && s.block_period_ms == 300 && s.offset == 64 && s.bytes_per_s > 0 && s.eta_s > 0);
    // device Minimum Block Period (field control bit 1) 500 ms beats tuning 300
    uint8_t z[] = {0x01, 0x11, 0x03, 0x02, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, 64, 0, 0, 0, 100, 0xF4, 0x01};
    now_ms += 300; rx(&dev2, z, sizeof(z));     // 300 ms: still too early for 500
    CHECK(tx_n == n0 + 1);
    tick(200);
    CHECK(tx_n == n0 + 2 && tx[12] == 64);
    zb_ota_get(&s);
    CHECK(s.block_period_ms == 500);
    // no pacing: answered at once
    zb_ota_set_tuning(&(zb_ota_tuning_t){8, 0});
    CHECK(zb_ota_cancel() == ESP_OK);
    block(&dev2, 96, 64);
    CHECK(tx_len == 4 && tx[3] == 0x95);
    tick(100);
    zb_ota_set_tuning(&(zb_ota_tuning_t){64, 0});
    remove(IMG);
}

static void page(zb_device_t *d, uint8_t tsn, uint32_t off, uint8_t max, uint16_t psz, uint16_t sp)
{
    uint8_t z[] = {0x01, tsn, 0x04, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, off, off >> 8, off >> 16, off >> 24, max,
                   psz, psz >> 8, sp, sp >> 8};
    rx(d, z, sizeof(z));
}
static void test_page(void)
{
    zb_ota_status_t s;
    mkimg(200);                                 // total = 56 + 200 = 256
    CHECK(zb_ota_get_page() == false);
    // default OFF: Page Request -> Default Response UNSUP_CLUSTER_COMMAND (0x81), byte exact
    CHECK(zb_ota_start(0x2222, IMG, true) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    page(&dev2, 0x21, 0, 64, 256, 0);
    { const uint8_t ex[] = {0x18, 0x21, 0x0B, 0x04, 0x81}; CHECK(tx_len == 5 && eq(tx, ex, 5)); }
    zb_ota_get(&s); CHECK(!s.use_page && !s.page_mode);
    // ON: page 100 B, device max 40, block_size 32, spacing 0 -> tuning 200 ms wins
    CHECK((zb_ota_set_page(true), zb_ota_set_tuning(&(zb_ota_tuning_t){32, 200})) == ESP_OK);
    int n0 = tx_n;
    page(&dev2, 0x22, 0, 40, 100, 0);
    CHECK(tx_n == n0 + 1);                      // first block at once
    { const uint8_t ex[] = {0x19, 0x22, 0x05, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1, 0, 0, 0, 0, 32};
      CHECK(tx_len == 17 + 32 && eq(tx, ex, 17)); }
    tick(100); CHECK(tx_n == n0 + 1);
    tick(100); CHECK(tx_n == n0 + 2 && tx[12] == 32 && tx[16] == 32);
    tick(200); CHECK(tx_n == n0 + 3 && tx[12] == 64 && tx[16] == 32);
    tick(200); CHECK(tx_n == n0 + 4 && tx[12] == 96 && tx[16] == 4); // page tail: 100 - 96
    tick(200); CHECK(tx_n == n0 + 4);           // page done, waits for the next request
    zb_ota_get(&s); CHECK(s.use_page && s.page_mode && s.offset == 100 && s.block_period_ms == 200 && s.state == ZB_OTA_TRANSFER);
    // device spacing 300 beats tuning 200; resend mid-page restarts from the new offset
    page(&dev2, 0x23, 100, 64, 200, 300);
    CHECK(tx_n == n0 + 5 && tx[1] == 0x23 && tx[12] == 100 && tx[16] == 32);
    tick(300); CHECK(tx_n == n0 + 6 && tx[12] == 132);
    page(&dev2, 0x24, 120, 64, 200, 0);         // resend from 120
    CHECK(tx_n == n0 + 7 && tx[1] == 0x24 && tx[12] == 120);
    // Block Request mid-page stops the burst (Block path unchanged)
    block(&dev2, 152, 64);                      // paced like any block request (200 ms)
    CHECK(tx_n == n0 + 7);
    tick(200);
    CHECK(tx_n == n0 + 8 && tx[12] == 152 && tx[16] == 32);
    tick(1000); CHECK(tx_n == n0 + 8);
    // last short page: spacing 0 -> all due blocks in one tick, capped at file end (256)
    (zb_ota_set_page(true), zb_ota_set_tuning(&(zb_ota_tuning_t){64, 0}));
    page(&dev2, 0x25, 184, 64, 1000, 0);
    zb_ota_get(&s); CHECK(s.state == ZB_OTA_VERIFY && s.offset == 256 && tx[12] == 0xF8 && tx[16] == 8);
    CHECK(tx_n == n0 + 10);                     // 64 + 8
    uint8_t end[] = {0x01, 0x30, 0x06, 0x00, 0x34, 0x12, 0x42, 0x00, 4, 3, 2, 1};
    rx(&dev2, end, sizeof(end));
    zb_ota_get(&s); CHECK(s.state == ZB_OTA_DONE);
    // cancel mid-page: next due block becomes ABORT
    CHECK(zb_ota_start(0x2222, IMG, true) == ESP_OK);
    (zb_ota_set_page(true), zb_ota_set_tuning(&(zb_ota_tuning_t){32, 500}));
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    page(&dev2, 0x26, 0, 64, 128, 0);
    zb_ota_get(&s); CHECK(s.page_mode == true);
    CHECK(zb_ota_cancel() == ESP_OK);
    tick(500);
    CHECK(tx_len == 4 && tx[3] == 0x95);
    zb_ota_get(&s); CHECK(s.state == ZB_OTA_CANCELLED);
    // timeout: no requests after a page -> FAILED 0x94 as for blocks
    CHECK(zb_ota_start(0x2222, IMG, true) == ESP_OK);
    tick(100);
    qni(&dev2, 0x1234, 0x0042, 0);
    (zb_ota_set_page(true), zb_ota_set_tuning(&(zb_ota_tuning_t){64, 0}));
    page(&dev2, 0x27, 0, 64, 64, 0);
    for (int i = 0; i < 1000; i++) tick(100);
    zb_ota_get(&s); CHECK(s.state == ZB_OTA_FAILED && s.zcl_status == 0x94);
    // malformed (short) page request ignored
    { uint8_t z[] = {0x01, 0x28, 0x04, 0x00, 0x34, 0x12}; int n1 = tx_n; rx(&dev2, z, sizeof(z)); CHECK(tx_n == n1); }
    (zb_ota_set_page(false), zb_ota_set_tuning(&(zb_ota_tuning_t){64, 0}));
    remove(IMG);
}

int main(void)
{
    test_frames();
    test_session();
    test_tuning();
    test_page();
    printf("test_ota: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

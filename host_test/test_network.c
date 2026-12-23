// zb_network_start: the network of the radio is kept (channel, PAN), a new one only on request or for an empty radio.
#include <stdio.h>
#include <string.h>
#include "zb_core_int.h"
static uint8_t kvbuf[64]; static int kvset = 0;
bool zb_kv_get(const char *k, void *b, size_t l) { if (!kvset) return false; memcpy(b, kvbuf, l); return true; }
bool zb_kv_set(const char *k, const void *b, size_t l) { memcpy(kvbuf, b, l); kvset = 1; return true; }
static uint32_t rnd = 0x1234;
uint32_t zb_rand(void) { return rnd += 0x01010101; }
void zb_log(char lvl, const char *tag, const char *fmt, ...) {}

// radio with the start() semantics of the three drivers: all zero = resume or NOT_FOUND, mismatch or reset_nwk = form
static struct { uint8_t ch; uint16_t pan; uint64_t ext; uint8_t key[16]; } r;
static int formed, hide_key, fail_form; static esp_err_t dead;
static esp_err_t st(const zb_network_cfg_t *n)
{
    if (dead) return dead;
    if (!n->pan_id && !n->ext_pan_id && !n->reset_nwk) return r.pan ? ESP_OK : ESP_ERR_NOT_FOUND;
    if (!n->reset_nwk && r.pan == n->pan_id && r.ext == n->ext_pan_id && r.ch == n->channel) return ESP_OK;
    formed++;
    r.ch = n->channel; r.pan = n->pan_id; r.ext = n->ext_pan_id; memcpy(r.key, n->net_key, 16);
    if (fail_form) { r.pan ^= 0x55; return ESP_FAIL; } // interrupted: a temporary network is left in the radio (Z-Stack)
    return ESP_OK;
}
static esp_err_t gi(zb_adapter_info_t *o)
{
    memset(o, 0, sizeof(*o)); o->channel = r.ch; o->pan_id = r.pan; o->ext_pan_id = r.ext;
    if (!hide_key) memcpy(o->net_key, r.key, 16);
    return ESP_OK;
}
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static zb_net_params_t kv(void) { zb_net_params_t p; memcpy(&p, kvbuf, sizeof(p)); return p; }
static void radio(uint8_t ch, uint16_t pan) { memset(&r, 0, sizeof(r)); r.ch = ch; r.pan = pan; r.ext = 0x559c9befbdfe0000ULL | pan; r.key[0] = 0xAB; formed = 0; }

int main(void)
{
    zb_adapter_ops_t a = {0}; a.start = st; a.get_info = gi;
    // 1) radio on channel 15, settings say 11, nothing saved: adopted; also at the 2nd and 3rd start (was: new network)
    radio(15, 0x3a49);
    for (int i = 0; i < 3; i++) {
        CHECK(zb_network_start(&a, 11, false) == ESP_OK && !formed && r.ch == 15 && r.pan == 0x3a49);
        CHECK(kv().magic == 0x5B && kv().pan == 0x3a49 && kv().channel == 15 && kv().ext == r.ext && kv().key[0] == 0xAB);
    }
    // settings with any other channel do not matter either
    CHECK(zb_network_start(&a, 25, false) == ESP_OK && zb_network_start(&a, 0, false) == ESP_OK && !formed);
    // 2) zbNet of another network (radio swapped or written by another tool): the network of the radio wins
    radio(20, 0x7777);
    CHECK(zb_network_start(&a, 15, false) == ESP_OK && !formed && kv().pan == 0x7777 && kv().channel == 20);
    // 3) radio does not answer: error, nothing formed, nothing saved over
    dead = ESP_ERR_TIMEOUT;
    CHECK(zb_network_start(&a, 11, false) != ESP_OK && !formed && kv().pan == 0x7777);
    dead = 0;
    // 4) NCP that hides its key: the key we formed with stays saved
    hide_key = 1;
    CHECK(zb_network_start(&a, 11, false) == ESP_OK && kv().key[0] == 0xAB);
    hide_key = 0;
    // 5) empty radio + saved network: the same network again, on its own channel, not the one of the settings
    radio(0, 0); r.ext = 0; memset(r.key, 0, 16);
    CHECK(zb_network_start(&a, 11, false) == ESP_OK && formed == 1 && r.pan == 0x7777 && r.ch == 20 && r.key[0] == 0xAB && kv().magic == 0x5B);
    // 6) empty radio, nothing saved: a new one on the channel of the settings (default 11)
    radio(0, 0); kvset = 0;
    CHECK(zb_network_start(&a, 18, false) == ESP_OK && formed == 1 && r.ch == 18);
    radio(0, 0); kvset = 0;
    CHECK(zb_network_start(&a, 0, false) == ESP_OK && formed == 1 && r.ch == 11);
    // 7) explicit request (survives the restart in zbNet): formed once on that channel, then resumed
    radio(15, 0x3a49); kvset = 0;
    CHECK(zb_network_start(&a, 11, false) == ESP_OK && !formed);
    CHECK(!zb_network_request_new(0) && !zb_network_request_new(27) && kv().magic == 0x5B);
    CHECK(zb_network_request_new(24));
    CHECK(zb_network_start(&a, 15, false) == ESP_OK && formed == 1 && r.ch == 24 && r.pan != 0x3a49);
    CHECK(zb_network_start(&a, 15, false) == ESP_OK && formed == 1 && kv().channel == 24);
    // 8) formation interrupted: the retry goes on with the same parameters, the temporary network is not adopted
    CHECK(zb_network_request_new(12));
    fail_form = 1;
    CHECK(zb_network_start(&a, 24, false) == ESP_FAIL);
    uint16_t want = kv().pan;
    fail_form = 0;
    CHECK(zb_network_start(&a, 24, false) == ESP_OK && r.pan == want && r.ch == 12 && kv().magic == 0x5B);
    // 9) force_new (host harness)
    formed = 0;
    CHECK(zb_network_start(&a, 11, true) == ESP_OK && formed == 1 && r.ch == 11);
    printf("test_network: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}

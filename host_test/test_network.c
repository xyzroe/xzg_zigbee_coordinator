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
    zb_net_req_t q = {.channel = 27, .overwrite = true};
    CHECK(!zb_network_request(&q) && kv().magic == 0x5B);
    q.channel = 24;
    CHECK(zb_network_request(&q));
    CHECK(zb_network_start(&a, 15, false) == ESP_OK && formed == 1 && r.ch == 24 && r.pan != 0x3a49);
    CHECK(zb_network_start(&a, 15, false) == ESP_OK && formed == 1 && kv().channel == 24);
    // 8) formation interrupted: the retry goes on with the same parameters, the temporary network is not adopted
    q.channel = 12;
    CHECK(zb_network_request(&q));
    fail_form = 1;
    CHECK(zb_network_start(&a, 24, false) == ESP_FAIL);
    uint16_t want = kv().pan;
    fail_form = 0;
    CHECK(zb_network_start(&a, 24, false) == ESP_OK && r.pan == want && r.ch == 12 && kv().magic == 0x5B);
    // 9) force_new (host harness)
    formed = 0;
    CHECK(zb_network_start(&a, 11, true) == ESP_OK && formed == 1 && r.ch == 11);
    // 10) own parameters for an empty radio: used as given, the rest generated; a radio with a network is adopted instead
    memset(&q, 0, sizeof(q));
    CHECK(!zb_net_req_parse("1A62", "dd:dd:dd:dd:dd:dd:dd:d1", "", &q));
    q.channel = 19;
    radio(0, 0); kvset = 0;
    CHECK(zb_network_request(&q) && zb_network_start(&a, 11, false) == ESP_OK && formed == 1);
    CHECK(r.ch == 19 && r.pan == 0x1a62 && r.ext == 0xddddddddddddddd1ULL && r.key[0] && r.key[15]);
    radio(15, 0x3a49);
    CHECK(zb_network_request(&q) && zb_network_start(&a, 11, false) == ESP_OK && !formed && r.pan == 0x3a49 && kv().pan == 0x3a49 && kv().key[0] == 0xAB);
    // 11) overwrite with a full own identity; the info of the saved network
    CHECK(!zb_net_req_parse("0x2b3c", "0102030405060708", "00112233-44556677-8899aabb-ccddeeff", &q));
    q.channel = 0; // auto: the channel of the settings
    q.overwrite = true;
    CHECK(zb_network_request(&q));
    zb_net_info_t in;
    CHECK(zb_network_info(&in) && !in.exists);
    CHECK(zb_network_start(&a, 21, false) == ESP_OK && formed == 1 && r.ch == 21 && r.pan == 0x2b3c && r.ext == 0x0102030405060708ULL && r.key[1] == 0x11 && r.key[15] == 0xff);
    CHECK(zb_network_info(&in) && in.exists && in.key_known && in.channel == 21 && in.pan_id == 0x2b3c && in.net_key[15] == 0xff);
    // 12) adopted from an NCP that hides the key, then erased: same identity, but never an all-zero key
    radio(15, 0x3a49); kvset = 0; hide_key = 1;
    CHECK(zb_network_start(&a, 11, false) == ESP_OK && zb_network_info(&in) && in.exists && !in.key_known);
    radio(0, 0);
    CHECK(zb_network_start(&a, 11, false) == ESP_OK && formed == 1 && r.pan == 0x3a49 && r.ch == 15 && r.key[0]);
    CHECK(zb_network_info(&in) && in.key_known);
    hide_key = 0;
    // 13) input check
    struct { const char *p, *e, *k, *err; } t[] = {
        {"", "", "", NULL}, {NULL, NULL, NULL, NULL}, {"1", "", "", NULL}, {"fffd", "", "", NULL}, {"0", "", "", "badPanId"},
        {"FFFF", "", "", "badPanId"}, {"fffe", "", "", "badPanId"}, {"12345", "", "", "badPanId"}, {"12g4", "", "", "badPanId"},
        {"", "010203040506070", "", "badExtPanId"}, {"", "0000000000000000", "", "badExtPanId"}, {"", "ffffffffffffffff", "", "badExtPanId"},
        {"", "01020304050607080", "", "badExtPanId"}, {"", "", "00112233445566778899aabbccddeef", "badNetKey"},
        {"", "", "00112233445566778899aabbccddeeff0", "badNetKey"}, {"", "", "zz112233445566778899aabbccddeeff", "badNetKey"},
        {"", "", "00000000000000000000000000000000", "badNetKey"}, {"", "", "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", "badNetKey"}};
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        const char *x = zb_net_req_parse(t[i].p, t[i].e, t[i].k, &q);
        if (t[i].err ? !x || strcmp(x, t[i].err) : x != NULL) { printf("FAIL parse case %d: %s\n", (int)i, x ? x : "ok"); fails++; }
    }
    printf("test_network: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}

// Network parameters (NVS "zbNet") + adapter start. Rule: a network the radio holds is never replaced on its own. A new
// one is formed only on request (zb_core_request_new_network / force_new) or when the radio answers that it has none.
#include <string.h>
#include "zb_core_int.h"

static const char *TAG = "zb_net";
#define NET_MAGIC 0x5B      // parameters of the network that was up
#define NET_MAGIC_NEW 0x5C  // the user asked for a new network on p.channel (survives the restart)
#define NET_MAGIC_FORM 0x5D // formation / restore with these parameters started, not finished yet

static bool chan_ok(uint8_t ch) { return ch >= 11 && ch <= 26; }

static bool net_save(const zb_net_params_t *p)
{
    bool ok = zb_kv_set("zbNet", p, sizeof(*p));
    if (!ok)
        ZB_LOGE(TAG, "saving zbNet failed");
    return ok;
}

bool zb_network_request_new(uint8_t channel)
{
    if (!chan_ok(channel))
        return false;
    zb_net_params_t p;
    memset(&p, 0, sizeof(p));
    p.magic = NET_MAGIC_NEW;
    p.channel = channel;
    return net_save(&p);
}

// The network is up: zbNet takes what the radio really runs
static void net_learn(const zb_adapter_ops_t *a, zb_net_params_t *p)
{
    static const uint8_t no_key[16];
    zb_adapter_info_t i = {0};
    if (a->get_info(&i) != ESP_OK || !i.pan_id || !i.ext_pan_id || !chan_ok(i.channel)) {
        if (p->magic == NET_MAGIC_FORM && p->pan) { // formed, but not readable: keep the requested parameters
            p->magic = NET_MAGIC;
            net_save(p);
        }
        return;
    }
    zb_net_params_t q;
    memset(&q, 0, sizeof(q));
    q.magic = NET_MAGIC;
    q.channel = i.channel;
    q.pan = i.pan_id;
    q.ext = i.ext_pan_id;
    // some NCPs (ESP32-H2 ZBOSS) do not tell the key: keep the one this network was formed with
    memcpy(q.key, !memcmp(i.net_key, no_key, 16) && p->pan == q.pan && p->ext == q.ext ? p->key : i.net_key, 16);
    if (p->magic == NET_MAGIC && (p->pan != q.pan || p->ext != q.ext))
        ZB_LOGW(TAG, "the radio holds another network than the saved one: channel %u pan %04x (saved %u %04x), kept", q.channel, q.pan, p->channel, p->pan);
    if (memcmp(p, &q, sizeof(q)))
        net_save(&q);
    *p = q;
}

esp_err_t zb_network_start(const zb_adapter_ops_t *a, uint8_t channel, bool force_new)
{
    zb_net_params_t p;
    memset(&p, 0, sizeof(p));
    if (!zb_kv_get("zbNet", &p, sizeof(p)) || p.magic < NET_MAGIC || p.magic > NET_MAGIC_FORM)
        memset(&p, 0, sizeof(p));
    uint8_t ch = chan_ok(channel) ? channel : 11;
    bool fresh = force_new;
    if (p.magic == NET_MAGIC_NEW) {
        fresh = true;
        if (chan_ok(p.channel))
            ch = p.channel;
    }
    if (!fresh && p.magic != NET_MAGIC_FORM) {
        // resume whatever network the radio holds; its channel and PAN win over the saved ones and the settings
        zb_network_cfg_t n = {0};
        esp_err_t e = a->start(&n);
        if (e == ESP_OK) {
            bool known = p.magic == NET_MAGIC;
            net_learn(a, &p);
            ZB_LOGI(TAG, "%s radio network: channel %u pan %04x", known ? "resumed" : "adopted existing", p.channel, p.pan);
            return ESP_OK;
        }
        if (e != ESP_ERR_NOT_FOUND)
            return e; // radio problem: retry later, do not form
        if (p.magic == NET_MAGIC) { // erased or replaced radio: the same network again (devices keep PAN and key)
            ZB_LOGW(TAG, "radio has no network: restoring the saved one, channel %u pan %04x", p.channel, p.pan);
            p.magic = NET_MAGIC_FORM;
            net_save(&p);
        } else {
            ZB_LOGW(TAG, "radio has no network: forming a new one");
            fresh = true;
        }
    }
    if (fresh) {
        ZB_LOGW(TAG, "new network on channel %u", ch);
        memset(&p, 0, sizeof(p));
        p.magic = NET_MAGIC_FORM;
        p.channel = ch;
        p.pan = (uint16_t)(1 + zb_rand() % 0xFFF0);
        p.ext = ((uint64_t)zb_rand() << 32) | zb_rand();
        for (int i = 0; i < 16; i += 4) {
            uint32_t r = zb_rand();
            memcpy(p.key + i, &r, 4);
        }
        // save before start: a retry after a partial formation must reuse the same params (match -> resume)
        net_save(&p);
    }
    zb_network_cfg_t n = {.channel = p.channel, .pan_id = p.pan, .ext_pan_id = p.ext, .reset_nwk = fresh};
    memcpy(n.net_key, p.key, 16);
    esp_err_t e = a->start(&n);
    ZB_LOGI(TAG, "start (%s): %s", fresh ? "form" : "restore", e == ESP_OK ? "ok" : "failed");
    if (e == ESP_OK)
        net_learn(a, &p);
    return e;
}

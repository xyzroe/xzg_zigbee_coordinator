// Network parameters (NVS "zbNet") + adapter start. Rule: a network the radio holds is never replaced on its own. A new
// one is formed only on request (zb_core_request_network with overwrite / force_new) or when the radio answers that it has
// none. The identity (channel, PAN ID, extended PAN ID, network key) comes from the user where given, else it is random.
#include <string.h>
#include "zb_core_int.h"

static const char *TAG = "zb_net";
#define NET_MAGIC 0x5B      // parameters of the network that was up
#define NET_MAGIC_NEW 0x5C  // request: overwrite the network of the radio (survives the restart); 0 fields = generate
#define NET_MAGIC_FORM 0x5D // formation / restore with these parameters started, not finished yet

#define NET_MAGIC_WANT 0x5E // request: use these parameters if the radio has no network; 0 fields = generate

static bool chan_ok(uint8_t ch) { return ch >= 11 && ch <= 26; }

static bool net_save(const zb_net_params_t *p)
{
    bool ok = zb_kv_set("zbNet", p, sizeof(*p));
    if (!ok)
        ZB_LOGE(TAG, "saving zbNet failed");
    return ok;
}

static bool net_load(zb_net_params_t *p)
{
    if (zb_kv_get("zbNet", p, sizeof(*p)) && p->magic >= NET_MAGIC && p->magic <= NET_MAGIC_WANT)
        return true;
    memset(p, 0, sizeof(*p));
    return false;
}

// all bytes v
static bool filled(const uint8_t *d, uint8_t v, size_t n)
{
    while (n--)
        if (*d++ != v)
            return false;
    return true;
}

// Hex digits, optional 0x, separators ':' '-' ' '. Returns the number of digits written (as nibbles to o), -1 = bad text
static int hex_text(const char *s, uint8_t *o, int max)
{
    int n = 0;
    while (*s == ' ')
        s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (; *s; s++) {
        if (*s == ':' || *s == '-' || *s == ' ')
            continue;
        int v = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
        if (v < 0 || n >= max)
            return -1;
        o[n++] = (uint8_t)v;
    }
    return n;
}

const char *zb_net_req_parse(const char *pan, const char *ext, const char *key, zb_net_req_t *r)
{
    uint8_t h[32];
    int n = hex_text(pan ? pan : "", h, 4);
    r->pan_id = 0;
    for (int i = 0; i < n; i++)
        r->pan_id = (uint16_t)(r->pan_id << 4 | h[i]);
    if (n < 0 || (n && (!r->pan_id || r->pan_id >= 0xFFFE))) // 0xFFFF broadcast, 0xFFFE reserved, 0 = "not set" here
        return "badPanId";
    n = hex_text(ext ? ext : "", h, 16);
    r->ext_pan_id = 0;
    for (int i = 0; i < n; i++)
        r->ext_pan_id = r->ext_pan_id << 4 | h[i];
    if (n && (n != 16 || !r->ext_pan_id || r->ext_pan_id == UINT64_MAX))
        return "badExtPanId";
    n = hex_text(key ? key : "", h, 32);
    memset(r->net_key, 0, 16);
    if (n && n != 32)
        return "badNetKey";
    for (int i = 0; i < n; i++)
        r->net_key[i / 2] = (uint8_t)(r->net_key[i / 2] << 4 | h[i]);
    if (n && (filled(r->net_key, 0, 16) || filled(r->net_key, 0xFF, 16)))
        return "badNetKey";
    return NULL;
}

bool zb_network_request(const zb_net_req_t *r)
{
    if ((r->channel && !chan_ok(r->channel)) || r->pan_id >= 0xFFFE || r->ext_pan_id == UINT64_MAX)
        return false;
    zb_net_params_t p;
    memset(&p, 0, sizeof(p));
    p.magic = r->overwrite ? NET_MAGIC_NEW : NET_MAGIC_WANT;
    p.channel = r->channel;
    p.pan = r->pan_id;
    p.ext = r->ext_pan_id;
    memcpy(p.key, r->net_key, 16);
    return net_save(&p);
}

bool zb_network_info(zb_net_info_t *o)
{
    zb_net_params_t p;
    memset(o, 0, sizeof(*o));
    if (!net_load(&p))
        return false;
    o->exists = p.magic == NET_MAGIC;
    o->channel = p.channel;
    o->pan_id = p.pan;
    o->ext_pan_id = p.ext;
    o->key_known = !filled(p.key, 0, 16);
    memcpy(o->net_key, p.key, 16);
    return true;
}

static void random_key(uint8_t *key)
{
    for (int i = 0; i < 16; i += 4) {
        uint32_t r = zb_rand();
        memcpy(key + i, &r, 4);
    }
}

// The network is up: zbNet takes what the radio really runs
static void net_learn(const zb_adapter_ops_t *a, zb_net_params_t *p)
{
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
    memcpy(q.key, filled(i.net_key, 0, 16) && p->pan == q.pan && p->ext == q.ext ? p->key : i.net_key, 16);
    if (p->magic == NET_MAGIC && (p->pan != q.pan || p->ext != q.ext))
        ZB_LOGW(TAG, "the radio holds another network than the saved one: channel %u pan %04x (saved %u %04x), kept", q.channel, q.pan, p->channel, p->pan);
    if (memcmp(p, &q, sizeof(q)))
        net_save(&q);
    *p = q;
}

esp_err_t zb_network_start(const zb_adapter_ops_t *a, uint8_t channel, bool force_new)
{
    zb_net_params_t p;
    net_load(&p);
    bool fresh = force_new || p.magic == NET_MAGIC_NEW;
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
            if (filled(p.key, 0, 16)) { // adopted from an NCP that does not tell it: never form with an all-zero key
                ZB_LOGW(TAG, "its key is not known: new key, the devices have to be paired again");
                random_key(p.key);
            }
            net_save(&p);
        } else {
            ZB_LOGW(TAG, "radio has no network: forming a new one");
            fresh = true;
        }
    }
    if (fresh) {
        if (p.magic != NET_MAGIC_NEW && p.magic != NET_MAGIC_WANT)
            memset(&p, 0, sizeof(p)); // nothing of an earlier network
        p.magic = NET_MAGIC_FORM;
        if (!chan_ok(p.channel))
            p.channel = chan_ok(channel) ? channel : 11;
        if (!p.pan)
            p.pan = (uint16_t)(1 + zb_rand() % 0xFFF0);
        while (!p.ext || p.ext == UINT64_MAX)
            p.ext = ((uint64_t)zb_rand() << 32) | zb_rand();
        if (filled(p.key, 0, 16))
            random_key(p.key);
        ZB_LOGW(TAG, "new network: channel %u pan %04x", p.channel, p.pan);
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

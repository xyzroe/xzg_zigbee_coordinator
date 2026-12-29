// ZBOSS NCP driver (DSR ZBOSS NCP Serial Protocol v1.5), e.g. ESP32-H2/C6 with tostmann/esp-coordinator.
// Contract: docs/ZIGBEE_INTERFACES.md §1. Mechanism ported from homed-service-zigbee zboss.cpp (GPL-3), written
// from scratch in C: LL ACK per frame (2-bit sequence), one request at a time; requests wait for the NCP
// response, except ZDO (0x02xx without permit join) and APSDE-DATA requests, which wait for the LL ACK only and
// whose responses arrive later (converted to ZB_EVT_ZDO_RX / ZB_EVT_TX_STATUS). Startup = homed startCoordinator:
// TC policies, compare role / channel / PAN with the configuration, factory reset + formation on a mismatch,
// NWK_START_WITHOUT_FORMATION otherwise, then endpoints and NCP settings. Frame codec: zboss_frame.c.
#include <stdio.h>
#include <string.h>
#include "mt.h"
#include "zb_adapter.h"
#include "zb_port.h"
#include "zb_trace.h"
#include "zb_transport.h"
#include "zboss_frame.h"

static const char *TAG = "zboss";
#ifndef ZBS_GET_TX_POWER
#define ZBS_GET_TX_POWER 0x0010 // -> int8 dBm (zigbee-herdsman zboss enums.ts / commands.ts)
#endif

#define ACK_TIMEOUT 1000   // LL ACK; then retransmit (spec: retransmit flag, same sequence)
#define REQ_TIMEOUT 5000   // response of an ordinary request (homed ADAPTER_REQUEST_TIMEOUT)
#define FORM_TIMEOUT 30000 // NWK_FORMATION / NWK_START_WITHOUT_FORMATION (delayed responses)
#define BOOT_TIMEOUT 10000 // NCP_RESET -> boot-ready frame (ESP reboot + ZBOSS start)
#define RETRIES 3
#define ZB_EP_HA 1
#define ZB_EP_GP 242
#define ROLE_COORDINATOR 0
#define RSP_MAX 128
#define ZDO_PENDING 8
#define MANUF_LUMI 0x115F   // homed MANUFACTURER_CODE_LUMI
#define MANUF_NORDIC 0x127F // homed MANUFACTURER_CODE_NORDIC
#define LUMI_HOLD_MS 20000

static const uint8_t NO_KEY[16] = {'E', 'S', 'P', '-', 'Z', 'B', 'O', 'S', 'S', '-', 'N', 'O', '-', 'K', 'E', 'Y'};

typedef struct {
    uint16_t cmd, nwk;
    uint8_t tsn;
    bool used;
} zdo_pend_t;

typedef struct {
    const zb_transport_t *tr;
    zb_transport_cfg_t cfg;
    char url[96];
    zbs_parser_t parser;
    zb_mutex_t *req_mtx; // one request at a time
    zb_mutex_t *tx_mtx;  // raw writes (requests + ACKs from the rx task)
    zb_sem_t *ack_sem, *rsp_sem, *boot_sem;
    uint8_t seq;                 // LL sequence of our next data frame
    volatile int want_ack;       // sequence awaited in an ACK, -1 none
    volatile int32_t want_cmd;   // response awaited (command id), -1 none
    volatile uint8_t want_tsn;
    volatile bool resetting;
    uint8_t rsp[RSP_MAX];
    uint16_t rsp_len;
    uint8_t rsp_status;
    uint8_t tsn;                 // tsn of our own requests (ZDO, configuration)
    zdo_pend_t pend[ZDO_PENDING];
    volatile bool rx_run, rx_alive, link_up;
    bool esp;                    // ESP32 NCP (boot banner seen): homed skips the remote permit join request
    volatile uint32_t lumi_until; // manufacturer code switched to Lumi until this time (0 = not)
    volatile bool lumi_set;
    uint32_t esp_rom;
    zb_adapter_info_t info;
    uint32_t rx_frames, tx_frames, retx;
} state_t;
static state_t *s_z; // from zbs_alloc(), then kept: the adapters that are not used take no RAM
#define z (*s_z)
static bool zbs_alloc(void) { return s_z || (s_z = zb_calloc(1, sizeof(*s_z))); }

static esp_err_t zbs_send_zdo(uint16_t dst, uint16_t cluster, const uint8_t *data, uint16_t len);

// ---------------------------------------------------------------- low level
static int write_wire(const uint8_t *buf, size_t n)
{
    zb_mutex_lock(z.tx_mtx);
    int w = z.tr->write(buf, n);
    zb_mutex_unlock(z.tx_mtx);
    return w == (int)n ? 0 : -1;
}

// Request -> LL ACK (retransmitted with the same sequence) -> response when wait_rsp.
// rsp copied into z.rsp / z.rsp_len / z.rsp_status. NCP_RESET is answered by the boot frame (tsn 0xFF, no ACK).
static esp_err_t request_to(uint16_t cmd, uint8_t tsn, const uint8_t *d, size_t len, bool wait_rsp, uint32_t to)
{
    if (!z.link_up)
        return ESP_ERR_INVALID_STATE;
    uint8_t wire[ZBS_LL_HDR + 2 + 5 + 64 + ZBS_MAX_DATA];
    esp_err_t e = ESP_ERR_TIMEOUT;
    zb_mutex_lock(z.req_mtx);
    zb_sem_reset(z.rsp_sem);
    z.want_tsn = tsn;
    z.want_cmd = wait_rsp ? cmd : -1;
    bool acked = false;
    for (int i = 0; i < RETRIES && !acked; i++) {
        size_t n = zbs_build_request(z.seq, i > 0, cmd, tsn, d, len, wire, sizeof(wire));
        if (!n) {
            e = ESP_ERR_INVALID_SIZE;
            break;
        }
        zb_sem_reset(z.ack_sem);
        z.want_ack = z.seq;
        if (i)
            z.retx++;
        zb_trace_frame('>', cmd, d, (uint8_t)(len > 255 ? 255 : len));
        if (write_wire(wire, n) != 0) {
            e = ESP_FAIL;
            break;
        }
        z.tx_frames++;
        if (cmd == ZBS_NCP_RESET) { // the NCP reboots: the boot-ready frame is the answer
            acked = true;
            break;
        }
        acked = zb_sem_take(z.ack_sem, ACK_TIMEOUT);
    }
    z.want_ack = -1;
    if (acked) {
        z.seq = (uint8_t)((z.seq + 1) & 3);
        e = ESP_OK;
        if (wait_rsp)
            e = zb_sem_take(z.rsp_sem, to) ? ESP_OK : ESP_ERR_TIMEOUT;
    }
    z.want_cmd = -1;
    zb_mutex_unlock(z.req_mtx);
    if (e == ESP_ERR_TIMEOUT) {
        ZB_LOGW(TAG, "request %04x: %s", cmd, acked ? "no response" : "no ACK");
        zb_trace_ev("timeout ZBOSS %04x (%s)", cmd, acked ? "rsp" : "ack");
    }
    return e;
}

static uint8_t next_tsn(void)
{
    z.tsn = (uint8_t)(z.tsn + 1);
    if (z.tsn == 0xFF) // 0xFF = unsolicited boot frame
        z.tsn = 0;
    return z.tsn;
}

// configuration request answered with a status (+ data in z.rsp)
static esp_err_t req_to(uint16_t cmd, const uint8_t *d, size_t len, uint32_t to)
{
    esp_err_t e = request_to(cmd, next_tsn(), d, len, true, to);
    if (e == ESP_OK && z.rsp_status) {
        ZB_LOGW(TAG, "request %04x: status 0x%02x", cmd, z.rsp_status);
        return ESP_FAIL;
    }
    return e;
}

static esp_err_t req(uint16_t cmd, const uint8_t *d, size_t len) { return req_to(cmd, d, len, REQ_TIMEOUT); }

static esp_err_t req_u8(uint16_t cmd, uint8_t v) { return req(cmd, &v, 1); }

static void post(zb_evt_t *e) { zb_core_post(e); }

static void post_data(zb_evt_t *e, const uint8_t *d, uint16_t len)
{
    e->len = len;
    e->data = NULL;
    if (len) {
        e->data = zb_malloc(len);
        if (!e->data)
            return;
        memcpy(e->data, d, len);
    }
    if (zb_core_post(e) != ESP_OK && e->data)
        zb_free(e->data); // core did not take ownership
}

// ---------------------------------------------------------------- rx task
static zdo_pend_t *pend_take(uint16_t cmd, uint8_t tsn)
{
    for (int i = 0; i < ZDO_PENDING; i++)
        if (z.pend[i].used && z.pend[i].cmd == cmd && z.pend[i].tsn == tsn) {
            z.pend[i].used = false;
            return &z.pend[i];
        }
    return NULL;
}

static void on_zdo_response(const zbs_hl_t *h)
{
    zdo_pend_t *p = pend_take(h->cmd, h->tsn);
    uint8_t out[ZBS_MAX_FRAME];
    uint16_t cluster = 0;
    size_t n = zbs_zdo_response(h->cmd, h->status, h->data, h->len, p ? p->nwk : 0, &cluster, out, sizeof(out));
    if (!n || !p)
        return;
    zb_evt_t e = {.type = ZB_EVT_ZDO_RX, .nwk = p->nwk, .cluster = cluster, .tsn = h->tsn};
    zb_trace_ev("zdo rx %04x cl %04x status %02x len %u", e.nwk, cluster, h->status, (unsigned)n - 1);
    post_data(&e, out, (uint16_t)n);
}

static void on_data_ind(const zbs_hl_t *h)
{
    zbs_data_ind_t d;
    if (!zbs_parse_data_ind(h->data, h->len, &d))
        return;
    zb_evt_t e = {.profile = d.profile, .cluster = d.cluster, .src_ep = d.src_ep, .dst_ep = d.dst_ep, .lqi = d.lqi,
                  .nwk = d.src};
    const uint8_t *m = d.msg;
    if (d.src_ep == 0 && d.profile == 0) { // ZDO (the esp-coordinator keeps them; other NCPs may forward)
        if (!d.len)
            return;
        e.tsn = m[0];
        e.type = ZB_EVT_ZDO_RX;
        post_data(&e, m + 1, (uint16_t)(d.len - 1));
        return;
    }
    e.type = ZB_EVT_APS_RX;
    e.status = ((d.fc >> 2) & 3) != 0; // APS delivery mode: broadcast / group
    zb_trace_ev("zcl rx %04x ep %u->%u cl %04x lqi %u rssi %d %s cmd %02x len %u", e.nwk, e.src_ep, e.dst_ep, e.cluster,
                e.lqi, d.rssi, d.len >= 3 && (m[0] & 1) ? "spec" : "glob",
                d.len >= 5 ? m[(m[0] & 4) ? 4 : 2] : 0xFF, d.len);
    post_data(&e, m, d.len);
}

static void on_reboot(void)
{
    z.seq = 0;
    if (z.resetting)
        return;
    ZB_LOGW(TAG, "NCP rebooted unexpectedly");
    if (z.info.up) { // the stack is gone with its settings: restart the adapter (homed handleReset)
        z.info.up = false;
        zb_evt_t e = {.type = ZB_EVT_ADAPTER_ERR, .status = 2};
        post(&e);
    }
}

static void on_hl(const zbs_hl_t *h)
{
    zb_evt_t e = {0};
    if (h->type == ZBS_TYPE_RESPONSE) {
        if (h->cmd == ZBS_NCP_RESET) {
            zb_sem_give(z.boot_sem);
            if (h->tsn == 0xFF)
                on_reboot();
        }
        if (z.want_cmd == (int32_t)h->cmd && (h->tsn == z.want_tsn || h->cmd == ZBS_NCP_RESET)) {
            z.rsp_status = h->status;
            z.rsp_len = h->len > RSP_MAX ? RSP_MAX : h->len;
            memcpy(z.rsp, h->data, z.rsp_len);
            z.want_cmd = -1;
            zb_sem_give(z.rsp_sem);
            return;
        }
        if ((h->cmd & 0xFF00) == 0x0200) {
            on_zdo_response(h);
        } else if (h->cmd == ZBS_APSDE_DATA_REQ) { // confirm: tsn = ZCL tsn of the request
            e.type = ZB_EVT_TX_STATUS;
            e.tsn = h->tsn;
            e.status = h->status;
            e.src_ep = h->len >= 10 ? h->data[9] : ZB_EP_HA;
            if (h->status)
                zb_trace_ev("tx error tsn %u: category %u status 0x%02x", h->tsn, h->category, h->status);
            post(&e);
        }
        return;
    }
    if (h->type != ZBS_TYPE_INDICATION)
        return;
    switch (h->cmd) {
    case ZBS_NCP_RESET_IND:
        zb_sem_give(z.boot_sem);
        on_reboot();
        break;
    case ZBS_ZDO_DEV_ANNCE_IND: // nwk2 ieee8 capabilities
        if (h->len < 11)
            break;
        e.type = ZB_EVT_DEV_ANNCE;
        e.nwk = mt_le16(h->data);
        e.ieee = mt_le64(h->data + 2);
        e.status = h->data[10];
        zb_trace_ev("annce %016llx nwk %04x cap %02x", (unsigned long long)e.ieee, e.nwk, e.status);
        // Lumi devices interview only with the Lumi manufacturer code in our node descriptor (homed parsePacket);
        // the request is sent before the next one of the core (rx task must not block)
        if ((e.ieee >> 40) == 0x04cffc || (e.ieee >> 40) == 0x54ef44)
            z.lumi_until = zb_ms() + LUMI_HOLD_MS;
        post(&e);
        break;
    case ZBS_NWK_LEAVE_IND: // ieee8 rejoin
        if (h->len < 8)
            break;
        e.type = ZB_EVT_DEV_LEAVE;
        e.ieee = mt_le64(h->data);
        e.nwk = 0xFFFF;
        zb_trace_ev("leave %016llx rejoin %u", (unsigned long long)e.ieee, h->len > 8 ? h->data[8] : 0);
        post(&e);
        break;
    case ZBS_APSDE_DATA_IND:
        on_data_ind(h);
        break;
    default:
        ZB_LOGD(TAG, "indication %04x len %u", h->cmd, h->len);
        break;
    }
}

static void on_frame(const zbs_ll_t *f, void *arg)
{
    (void)arg;
    if (f->flags & ZBS_FLAG_ACK) { // retransmit bit = NAK: our timeout retransmits anyway
        if (!(f->flags & ZBS_FLAG_RETRANSMIT) && z.want_ack >= 0 && ((f->flags >> 4) & 3) == z.want_ack)
            zb_sem_give(z.ack_sem);
        return;
    }
    uint8_t ack[ZBS_LL_HDR];
    write_wire(ack, zbs_build_ack((uint8_t)((f->flags >> 2) & 3), ack));
    zbs_hl_t h;
    if (!f->len || !zbs_hl_parse(f->body, f->len, &h))
        return;
    z.rx_frames++;
    zb_trace_frame('<', h.cmd, h.data, (uint8_t)(h.len > 255 ? 255 : h.len));
    on_hl(&h);
}

static void rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[256];
    z.rx_alive = true;
    while (z.rx_run) {
        if (!z.link_up) {
            zb_sleep(3000);
            if (!z.rx_run)
                break;
            if (z.tr->open(&z.cfg) == ESP_OK) {
                zbs_parser_reset(&z.parser);
                z.link_up = true;
                ZB_LOGI(TAG, "transport reconnected");
            }
            continue;
        }
        int n = z.tr->read(buf, sizeof(buf), 200);
        if (n > 0) {
            zbs_parser_feed(&z.parser, buf, (size_t)n, on_frame, NULL);
            if (z.parser.esp_rom != z.esp_rom) { // ESP32 boot banner (homed parseData "ESP-ROM")
                z.esp_rom = z.parser.esp_rom;
                z.esp = true;
                ZB_LOGI(TAG, "ESP32 NCP boot banner");
            }
        } else if (n < 0) {
            ZB_LOGW(TAG, "transport lost");
            z.link_up = false;
            z.tr->close();
            zb_evt_t e = {.type = ZB_EVT_ADAPTER_ERR, .status = 1};
            post(&e);
        }
    }
    z.rx_alive = false;
    zb_task_exit();
}

// ---------------------------------------------------------------- reset + identity
// hard: RST line pulse (UART); soft: NCP_RESET with options (0 reboot, 2 factory reset = erase the network).
static esp_err_t reset_opt(bool hard, uint8_t opt)
{
    z.resetting = true;
    zb_sem_reset(z.boot_sem);
    esp_err_t e;
    if (hard && z.cfg.hw_reset) {
        z.cfg.hw_reset();
        e = zb_sem_take(z.boot_sem, BOOT_TIMEOUT) ? ESP_OK : ESP_ERR_TIMEOUT;
    } else {
        e = request_to(ZBS_NCP_RESET, next_tsn(), &opt, 1, true, BOOT_TIMEOUT);
    }
    z.seq = 0;
    zb_sleep(100); // the NCP finishes its own startup frames
    z.resetting = false;
    ZB_LOGI(TAG, "%s reset (opt %u): %s", hard && z.cfg.hw_reset ? "hard" : "ncp", opt,
            e == ESP_OK ? "boot frame" : "no boot frame");
    return e;
}

static esp_err_t zbs_reset(bool hard)
{
    esp_err_t e = reset_opt(hard, 0);
    if (e != ESP_OK && hard && z.cfg.hw_reset)
        e = reset_opt(false, 0);
    return e;
}

static esp_err_t read_ieee(void)
{
    if (req_u8(ZBS_GET_LOCAL_IEEE_ADDR, 0) != ESP_OK || z.rsp_len < 9) // interface, ieee8
        return ESP_FAIL;
    z.info.ieee = mt_le64(z.rsp + 1);
    return ESP_OK;
}

static esp_err_t identify(void)
{
    if (req(ZBS_GET_MODULE_VERSION, NULL, 0) != ESP_OK || z.rsp_len < 12) // fw32 stack32 protocol32
        return ESP_FAIL;
    const uint8_t *v = z.rsp;
    snprintf(z.info.name, sizeof(z.info.name), "zboss");
    snprintf(z.info.fw, sizeof(z.info.fw), "ZBOSS %u.%u.%u.%u/%u.%u", v[3], v[2], v[1], v[0], v[7], v[6]);
    ZB_LOGI(TAG, "NCP: %s, protocol %lu", z.info.fw, (unsigned long)mt_le32(v + 8));
    return read_ieee();
}

// ---------------------------------------------------------------- ops
static esp_err_t zbs_init(const zb_transport_cfg_t *t)
{
    if (!zbs_alloc())
        return ESP_ERR_NO_MEM;
    zb_mutex_t *m1 = z.req_mtx, *m2 = z.tx_mtx; // re-init after a failed start: keep the OS objects
    zb_sem_t *s1 = z.ack_sem, *s2 = z.rsp_sem, *s3 = z.boot_sem;
    zb_transport_stats_t tr = z.info.tr;
    memset(&z, 0, sizeof(z));
    z.req_mtx = m1 ? m1 : zb_mutex_new();
    z.tx_mtx = m2 ? m2 : zb_mutex_new();
    z.ack_sem = s1 ? s1 : zb_sem_new();
    z.rsp_sem = s2 ? s2 : zb_sem_new();
    z.boot_sem = s3 ? s3 : zb_sem_new();
    if (!z.req_mtx || !z.tx_mtx || !z.ack_sem || !z.rsp_sem || !z.boot_sem)
        return ESP_ERR_NO_MEM;
    z.info.tr = tr;
    z.want_ack = -1;
    z.want_cmd = -1;
    z.cfg = *t;
    snprintf(z.url, sizeof(z.url), "%s", t->url ? t->url : "");
    z.cfg.url = z.url;
    z.tr = zb_transport_for(&z.cfg);
    if (!z.tr)
        return ESP_ERR_NOT_SUPPORTED;
    zbs_parser_reset(&z.parser);
    esp_err_t e = z.tr->open(&z.cfg);
    if (e != ESP_OK)
        return e;
    z.link_up = true;
    z.rx_run = true;
    if (!zb_task("zb_rx", rx_task, NULL, 4096, 6))
        return ESP_ERR_NO_MEM;
    e = zbs_reset(true);
    if (e == ESP_OK)
        e = identify();
    if (e != ESP_OK) {
        ZB_LOGE(TAG, "adapter does not answer (reset/version)");
        return e;
    }
    return ESP_OK;
}

// TC policies of homed (ZBoss constructor): no TC link keys / install codes required, TC rejoin enabled
static void set_policies(void)
{
    static const uint8_t pol[][3] = {{0, 0, 0}, {1, 0, 0}, {2, 0, 1}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}};
    for (size_t i = 0; i < sizeof(pol) / sizeof(pol[0]); i++)
        if (req(ZBS_SET_TC_POLICY, pol[i], 3) != ESP_OK)
            ZB_LOGW(TAG, "TC policy %u not set", pol[i][0]);
}

typedef struct {
    uint8_t role, channel;
    uint16_t pan;
    uint32_t mask;
    uint64_t ext;
    bool joined;
    bool lost; // a request had no answer: the state is unknown, not "no network"
} ncp_net_t;

static void read_net(ncp_net_t *n)
{
    memset(n, 0, sizeof(*n));
    n->role = 0xFF;
    esp_err_t e = req(ZBS_GET_ZIGBEE_ROLE, NULL, 0);
    n->lost = e == ESP_ERR_TIMEOUT;
    if (e == ESP_OK && z.rsp_len >= 1)
        n->role = z.rsp[0];
    if (req(ZBS_GET_ZIGBEE_CHANNEL_MASK, NULL, 0) == ESP_OK && z.rsp_len >= 6) // count page mask32
        n->mask = mt_le32(z.rsp + 2);
    e = req(ZBS_GET_PAN_ID, NULL, 0);
    n->lost |= e == ESP_ERR_TIMEOUT;
    if (e == ESP_OK && z.rsp_len >= 2)
        n->pan = mt_le16(z.rsp);
    // the NCP answers the extended PAN ID most significant byte first (NWK_FORMATION takes it LSB first): checked
    // on the ESP32-H2 NCP 1.5.0.83, formation with LE bytes eb1c..eefa read back as fa ee .. 1c eb
    if (req(ZBS_GET_EXTENDED_PAN_ID, NULL, 0) == ESP_OK && z.rsp_len >= 8)
        for (int i = 0; i < 8; i++)
            n->ext = (n->ext << 8) | z.rsp[i];
    if (req(ZBS_GET_JOINED, NULL, 0) == ESP_OK && z.rsp_len >= 1)
        n->joined = z.rsp[0] != 0;
    // current channel (page, channel): the channel mask is only the formation input; the ESP32-H2 NCP answers
    // the default all-channel mask (0x07FFF800) after a reboot, which read as "channel 11" and re-formed the
    // network on every start. The mask is the fallback only when it holds exactly one channel.
    if (req(ZBS_GET_ZIGBEE_CHANNEL, NULL, 0) == ESP_OK && z.rsp_len >= 2 && z.rsp[1] >= 11 && z.rsp[1] <= 26)
        n->channel = z.rsp[1];
    else if (n->mask && !(n->mask & (n->mask - 1)))
        for (int c = 11; c <= 26; c++)
            if (n->mask == (1UL << c))
                n->channel = (uint8_t)c;
}

static void read_key(uint8_t *key)
{
    memset(key, 0, 16);
    // NWK keys: key1 idx1 key2 idx2 key3 idx3; the esp-coordinator answers a fixed placeholder (key not readable)
    if (req(ZBS_GET_NWK_KEYS, NULL, 0) == ESP_OK && z.rsp_len >= 16 && memcmp(z.rsp, NO_KEY, 16))
        memcpy(key, z.rsp, 16);
}

// homed startCoordinator "clear" branch: factory reset, role / channel / PAN / key, formation, reboot
static esp_err_t form_net(const zb_network_cfg_t *n)
{
    ZB_LOGW(TAG, "forming new network: channel %u pan %04x", n->channel, n->pan_id);
    if (reset_opt(false, 2) != ESP_OK) // erase the stored network
        return ESP_FAIL;
    read_ieee();
    set_policies();
    uint8_t d[24], *p = d;
    uint32_t mask = 1UL << n->channel;
    if (req_u8(ZBS_SET_ZIGBEE_ROLE, ROLE_COORDINATOR) != ESP_OK)
        return ESP_FAIL;
    d[0] = 0; // page
    mt_put32(d + 1, mask);
    if (req(ZBS_SET_ZIGBEE_CHANNEL_MASK, d, 5) != ESP_OK)
        return ESP_FAIL;
    mt_put16(d, n->pan_id);
    if (req(ZBS_SET_PAN_ID, d, 2) != ESP_OK)
        return ESP_FAIL;
    memcpy(d, n->net_key, 16);
    d[16] = 0; // key index
    if (req(ZBS_SET_NWK_KEY, d, 17) != ESP_OK)
        return ESP_FAIL;
    *p++ = 1; // channel list: one entry, page 0
    *p++ = 0;
    p = mt_put32(p, mask);
    *p++ = 5; // scan duration
    *p++ = 0; // distributed
    p = mt_put16(p, 0);
    p = mt_put64(p, n->ext_pan_id ? n->ext_pan_id : z.info.ieee); // homed: extended PAN = coordinator IEEE
    if (req_to(ZBS_NWK_FORMATION, d, (size_t)(p - d), FORM_TIMEOUT) != ESP_OK)
        return ESP_FAIL;
    return reset_opt(false, 0); // homed: reboot after the formation, then check the PAN and start
}

static void ncp_setup(void)
{
    // endpoint 1: HA gateway, the same clusters as ezsp.c / zstack.c; 242: green power proxy
    static const uint16_t in[] = {0x0000, 0x0003, 0x000A, 0x0019, 0x0501};
    static const uint16_t out[] = {0x0000, 0x0001, 0x0003, 0x0004, 0x0005, 0x0006, 0x0008, 0x0020, 0x0101, 0x0102, 0x0201,
                                   0x0300, 0x0400, 0x0402, 0x0405, 0x0406, 0x0500, 0x0702, 0x0B04};
    static const uint16_t gp = 0x0021;
    static const struct { uint8_t ep; uint16_t profile, device; const uint16_t *in, *out; uint8_t n_in, n_out; } eps[] = {
        {ZB_EP_HA, 0x0104, 0x0005, in, out, sizeof(in) / 2, sizeof(out) / 2},
        {ZB_EP_GP, 0xA1E0, 0x0061, &gp, &gp, 1, 1},
    };
    for (size_t i = 0; i < sizeof(eps) / sizeof(eps[0]); i++) {
        uint8_t d[80], *p = d;
        *p++ = eps[i].ep;
        p = mt_put16(p, eps[i].profile);
        p = mt_put16(p, eps[i].device);
        *p++ = 0; // version
        *p++ = eps[i].n_in;
        *p++ = eps[i].n_out;
        for (uint8_t k = 0; k < eps[i].n_in; k++)
            p = mt_put16(p, eps[i].in[k]);
        for (uint8_t k = 0; k < eps[i].n_out; k++)
            p = mt_put16(p, eps[i].out[k]);
        if (req(ZBS_AF_SET_SIMPLE_DESC, d, (size_t)(p - d)) != ESP_OK)
            ZB_LOGW(TAG, "endpoint %u not registered", eps[i].ep);
    }
    if (req_u8(ZBS_SET_RX_ON_WHEN_IDLE, 1) != ESP_OK)
        ZB_LOGW(TAG, "rx on when idle not set");
    if (req_u8(ZBS_SET_ED_TIMEOUT, 0x08) != ESP_OK) // 256 min (homed)
        ZB_LOGW(TAG, "end device timeout not set"); // homed: warning only (esp-coordinator answers 0x1f)
    if (req_u8(ZBS_SET_MAX_CHILDREN, 0x64) != ESP_OK)
        ZB_LOGW(TAG, "max children not set");
}

// NWK_START_WITHOUT_FORMATION unless the NCP already runs the stored network
static bool start_stored(ncp_net_t *cur)
{
    if (!cur->joined) {
        esp_err_t e = req_to(ZBS_NWK_START_WITHOUT_FORMATION, NULL, 0, FORM_TIMEOUT);
        if (e != ESP_OK) {
            cur->lost = e == ESP_ERR_TIMEOUT;
            return false;
        }
        read_net(cur);
    }
    return cur->joined && cur->role == ROLE_COORDINATOR;
}

static void read_power(void)
{
    z.info.tx_power_known = req(ZBS_GET_TX_POWER, NULL, 0) == ESP_OK && z.rsp_len >= 1;
    if (z.info.tx_power_known)
        z.info.tx_power = (int8_t)z.rsp[0];
}

static esp_err_t zbs_start(const zb_network_cfg_t *n)
{
    ncp_net_t cur;
    uint8_t key[16];
    read_ieee();
    set_policies();
    read_net(&cur);
    bool adopt = !n->pan_id && !n->ext_pan_id && !n->reset_nwk;
    bool have = cur.role == ROLE_COORDINATOR && cur.pan && cur.pan != 0xFFFF;
    // homed startCoordinator compares role, channel and PAN ID only (the extended PAN ID is not checked)
    bool match = have && !adopt && !n->reset_nwk && (!n->channel || cur.channel == n->channel) &&
                 (!n->pan_id || cur.pan == n->pan_id);
    ZB_LOGI(TAG, "NCP network: role %u channel %u pan %04x ext %016llx joined %u -> %s", cur.role, cur.channel, cur.pan,
            (unsigned long long)cur.ext, cur.joined, adopt ? "adopt" : match ? "resume" : "re-form");
    if (cur.lost) {
        ZB_LOGE(TAG, "network state not readable, retry later");
        return ESP_FAIL; // never form because of a lost answer
    }
    bool formed = false;
    if (adopt) {
        bool started = have && start_stored(&cur);
        if (!started && cur.lost)
            return ESP_FAIL;
        if (!started) {
            ZB_LOGW(TAG, "adopt: NCP has no network");
            return ESP_ERR_NOT_FOUND;
        }
    } else if (!match || !start_stored(&cur)) {
        if (cur.lost)
            return ESP_FAIL;
        if (form_net(n) != ESP_OK)
            return ESP_FAIL;
        formed = true;
        set_policies();
        read_net(&cur);
        if (cur.pan != n->pan_id) { // homed m_check: PAN ID collision, the NCP picked another one
            ZB_LOGE(TAG, "network not started: pan %04x instead of %04x", cur.pan, n->pan_id);
            return ESP_FAIL;
        }
        if (!start_stored(&cur))
            return ESP_FAIL;
    }
    ncp_setup();
    read_key(key);
    if (formed && !key[0] && !memcmp(key, key + 1, 15))
        memcpy(key, n->net_key, 16); // not readable from the NCP: the key we set
    read_ieee();
    z.info.channel = cur.channel;
    z.info.pan_id = cur.pan;
    z.info.ext_pan_id = cur.ext;
    memcpy(z.info.net_key, key, 16);
    read_power();
    z.info.up = true;
    ZB_LOGI(TAG, "network up: channel %u pan %04x ext %016llx", cur.channel, cur.pan, (unsigned long long)cur.ext);
    zb_evt_t ev = {.type = ZB_EVT_NET_UP, .ieee = cur.ext, .nwk = cur.pan, .status = formed};
    post(&ev);
    return ESP_OK;
}

// manufacturer code of our node descriptor: Lumi for 20 s after a Lumi announce (homed setManufacturerCode)
static void lumi_manuf(void)
{
    bool want = z.lumi_until && (int32_t)(z.lumi_until - zb_ms()) > 0;
    if (want == z.lumi_set)
        return;
    if (!want)
        z.lumi_until = 0;
    uint8_t d[2];
    mt_put16(d, want ? MANUF_LUMI : MANUF_NORDIC);
    if (req(ZBS_ZDO_SET_NODE_DESC_MANUF_CODE, d, 2) == ESP_OK)
        z.lumi_set = want;
}

// Permit join: for a broadcast the coordinator itself (dst 0x0000), then the Mgmt_Permit_Joining_req to the routers
// (0xFFFC) or to one router. Also on an ESP32 NCP (homed skips it there): without the broadcast a close leaves open
// the routers that a joining router reopened by its own steering broadcast (#43). esp-coordinator before its
// response_body_is_synthetic() fix answers a broadcast with the duration byte as "status" (no ZDP response exists
// for a broadcast): that echo is a success, not an error.
static esp_err_t zbs_permit(uint8_t seconds, uint16_t nwk)
{
    uint8_t d[4] = {0, 0, seconds, 1}; // dst2 duration tc_significance
    esp_err_t e = ESP_OK;
    if (nwk >= 0xFFF8 || nwk == 0) {
        e = req(ZBS_ZDO_PERMIT_JOINING_REQ, d, 4);
        if (e != ESP_OK) {
            ZB_LOGW(TAG, "local permit join failed");
            return e;
        }
    }
    if (!nwk)
        return e;
    mt_put16(d, nwk);
    e = request_to(ZBS_ZDO_PERMIT_JOINING_REQ, next_tsn(), d, 4, true, REQ_TIMEOUT);
    if (e != ESP_OK || !z.rsp_status)
        return e;
    if (nwk >= 0xFFF8 && z.rsp_status == (seconds == 0xFF ? 0xFE : seconds))
        return ESP_OK; // the duration echo of an older esp-coordinator
    ZB_LOGW(TAG, "permit join %04x: status 0x%02x", nwk, z.rsp_status);
    return ESP_FAIL;
}

static esp_err_t zbs_send_aps(const zb_aps_tx_t *tx)
{
    uint8_t d[24 + ZBS_MAX_DATA];
    lumi_manuf();
    bool bcast = !tx->group && tx->dst_nwk >= 0xFFF8;
    uint8_t mode = tx->group ? 1 : 2, opt = tx->group || bcast ? 0 : 0x04; // APS ACK for unicast
    size_t n = zbs_aps_request(tx->dst_nwk, mode, tx->profile, tx->cluster, tx->dst_ep,
                               tx->src_ep ? tx->src_ep : ZB_EP_HA, tx->radius /* 0 = NWK default */, opt, tx->data, tx->len,
                               d, sizeof(d));
    if (!n)
        return ESP_ERR_INVALID_SIZE;
    return request_to(ZBS_APSDE_DATA_REQ, tx->tsn, d, n, false, 0); // confirm -> ZB_EVT_TX_STATUS
}

static esp_err_t zbs_send_zdo(uint16_t dst, uint16_t cluster, const uint8_t *data, uint16_t len)
{
    uint8_t a[32];
    uint16_t cmd = 0;
    size_t n = zbs_zdo_request(dst, cluster, data, len, &cmd, a, sizeof(a));
    if (!n)
        return ESP_ERR_NOT_SUPPORTED; // no ZBOSS command for it (homed zdoRequest)
    lumi_manuf();
    if (cmd == ZBS_ZDO_PERMIT_JOINING_REQ)
        return req(cmd, a, n);
    uint8_t tsn = next_tsn();
    zdo_pend_t *p = NULL; // free slot, else the oldest request (its answer is lost)
    for (int i = 0; i < ZDO_PENDING && (!p || p->used); i++)
        if (!z.pend[i].used || !p || (uint8_t)(tsn - z.pend[i].tsn) > (uint8_t)(tsn - p->tsn))
            p = &z.pend[i];
    *p = (zdo_pend_t){.cmd = cmd, .nwk = cluster == 0x0002 || cluster == 0x0004 || cluster == 0x0005 ? mt_le16(data) : dst,
                      .tsn = tsn, .used = true};
    esp_err_t e = request_to(cmd, tsn, a, n, false, 0);
    if (e != ESP_OK)
        p->used = false;
    return e;
}

// SET_TX_POWER answers with the power in effect
static esp_err_t zbs_set_tx_power(int8_t dbm)
{
    esp_err_t e = req_u8(ZBS_SET_TX_POWER, (uint8_t)dbm);
    if (e == ESP_OK && z.rsp_len >= 1) {
        z.info.tx_power = (int8_t)z.rsp[0];
        z.info.tx_power_known = true;
    } else
        read_power();
    return e == ESP_FAIL ? ESP_ERR_INVALID_ARG : e;
}

static esp_err_t zbs_get_info(zb_adapter_info_t *out)
{
    *out = z.info;
    if (z.tr && z.tr->stats)
        z.tr->stats(&out->tr);
    return ESP_OK;
}

static esp_err_t zbs_leave(uint64_t ieee, uint16_t nwk, bool rejoin)
{
    uint8_t d[9];
    mt_put64(d, ieee);
    d[8] = rejoin ? 0x80 : 0x00; // Mgmt_Leave_req flags (homed leaveRequest: 0)
    return zbs_send_zdo(nwk, 0x0034, d, 9);
}

static void zbs_deinit(void)
{
    z.rx_run = false;
    for (int i = 0; i < 20 && z.rx_alive; i++)
        zb_sleep(50);
    z.link_up = false;
    z.info.up = false;
    if (z.tr)
        z.tr->close();
}

const zb_adapter_ops_t zb_adapter_zboss = {
    .name = "zboss",
    .alloc = zbs_alloc,
    .init = zbs_init,
    .reset = zbs_reset,
    .start = zbs_start,
    .permit_join = zbs_permit,
    .send_aps = zbs_send_aps,
    .send_zdo = zbs_send_zdo,
    .get_info = zbs_get_info,
    .leave = zbs_leave,
    .deinit = zbs_deinit,
    .set_tx_power = zbs_set_tx_power,
};

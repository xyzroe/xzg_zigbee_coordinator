// Host test of adapter/zboss.c against a simulated ZBOSS NCP (esp-coordinator behaviour: boot banner + boot ACK +
// NCP_RESET boot frame, LL ACK per frame, NOT_IMPLEMENTED for unknown commands, ZDO answers with the NWK at the end).
// Covers: init (hard reset, version, IEEE), formation, resume, adopt, reset_nwk, permit join, APS confirm ->
// TX_STATUS, ZDO request/response conversion, data / announce / leave indications, unexpected NCP reboot.
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "mt.h"
#include "zb_adapter.h"
#include "zb_port.h"
#include "zb_transport.h"
#include "zboss_frame.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

// ---------------------------------------------------------------- byte pipes
typedef struct {
    uint8_t b[16384];
    size_t n;
    pthread_mutex_t m;
    pthread_cond_t c;
} pipe_t;
static pipe_t to_ncp = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};
static pipe_t to_host = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

static void pipe_put(pipe_t *p, const uint8_t *d, size_t n)
{
    pthread_mutex_lock(&p->m);
    if (p->n + n <= sizeof(p->b)) {
        memcpy(p->b + p->n, d, n);
        p->n += n;
    }
    pthread_cond_signal(&p->c);
    pthread_mutex_unlock(&p->m);
}

static int pipe_get(pipe_t *p, uint8_t *d, size_t max, uint32_t ms)
{
    pthread_mutex_lock(&p->m);
    if (!p->n) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)ms * 1000000L;
        ts.tv_sec += ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&p->c, &p->m, &ts);
    }
    size_t n = p->n < max ? p->n : max;
    memcpy(d, p->b, n);
    memmove(p->b, p->b + n, p->n - n);
    p->n -= n;
    pthread_mutex_unlock(&p->m);
    return (int)n;
}

// ---------------------------------------------------------------- fake transport
static esp_err_t t_open(const zb_transport_cfg_t *c) { return ESP_OK; }
static int t_read(uint8_t *b, size_t n, uint32_t ms) { return pipe_get(&to_host, b, n, ms); }
static int t_write(const uint8_t *b, size_t n)
{
    pipe_put(&to_ncp, b, n);
    return (int)n;
}
static void t_close(void) {}
static void t_stats(zb_transport_stats_t *o) { memset(o, 0, sizeof(*o)); }
static const zb_transport_t fake = {"fake", t_open, t_read, t_write, t_close, t_stats};
const zb_transport_t *zb_transport_for(const zb_transport_cfg_t *c) { return &fake; }

// ---------------------------------------------------------------- core / trace stubs
static zb_evt_t evs[64];
static int n_evs;
static pthread_mutex_t ev_m = PTHREAD_MUTEX_INITIALIZER;
esp_err_t zb_core_post(const zb_evt_t *e)
{
    pthread_mutex_lock(&ev_m);
    if (n_evs < 64)
        evs[n_evs++] = *e;
    pthread_mutex_unlock(&ev_m);
    return ESP_OK;
}
void zb_trace_ev(const char *fmt, ...) {}
void zb_trace_frame(char dir, uint16_t cmd, const uint8_t *d, uint8_t len) {}

static zb_evt_t *wait_ev(zb_evt_type_t t, int from)
{
    for (int k = 0; k < 100; k++) {
        pthread_mutex_lock(&ev_m);
        for (int i = from; i < n_evs; i++)
            if (evs[i].type == t) {
                pthread_mutex_unlock(&ev_m);
                return &evs[i];
            }
        pthread_mutex_unlock(&ev_m);
        zb_sleep(20);
    }
    return NULL;
}

// ---------------------------------------------------------------- NCP simulator
static struct {
    uint16_t mute; // request without an answer (one command)
    uint8_t seq, role, joined, channel; // channel: current (GET_ZIGBEE_CHANNEL), mask: formation input only
    uint16_t pan;
    uint32_t mask;
    uint64_t ext, ieee;
    uint16_t manuf;
    int resets, factory, forms, starts, permits, lost_acks;
    int npj;                   // permit join requests: dst + duration of each (bytes as sent)
    uint16_t pj_dst[8];
    uint8_t pj_dur[8], pj_tc[8];
    bool pj_echo;              // esp-coordinator before the fix: broadcast answered with status = duration
    uint16_t last_cmd;
    uint8_t last_args[64];
    size_t last_len;
    zbs_parser_t p;
} ncp;

static void ncp_send(uint8_t type, uint16_t cmd, int tsn, const uint8_t *cat_st, const uint8_t *d, size_t n)
{
    uint8_t body[512], w[600];
    size_t k = 0;
    body[k++] = 0;
    body[k++] = type;
    body[k++] = (uint8_t)cmd;
    body[k++] = (uint8_t)(cmd >> 8);
    if (tsn >= 0)
        body[k++] = (uint8_t)tsn;
    if (cat_st) {
        body[k++] = cat_st[0];
        body[k++] = cat_st[1];
    }
    if (n)
        memcpy(body + k, d, n);
    k += n;
    w[0] = 0xDE;
    w[1] = 0xAD;
    mt_put16(w + 2, (uint16_t)(k + 7));
    w[4] = 6;
    w[5] = (uint8_t)(0xC0 | (ncp.seq << 2));
    ncp.seq = (uint8_t)((ncp.seq % 3) + 1);
    w[6] = zbs_crc8(w + 2, 4);
    mt_put16(w + 7, zbs_crc16(body, k));
    memcpy(w + 9, body, k);
    pipe_put(&to_host, w, k + 9);
}

static void rsp(uint16_t cmd, uint8_t tsn, uint8_t status, const uint8_t *d, size_t n)
{
    uint8_t cs[2] = {(uint8_t)((cmd & 0xFF00) == 0x0200 ? 3 : 0), status};
    ncp_send(1, cmd, tsn, cs, d, n);
}

static void boot(void)
{
    const char *banner = "ESP-ROM:esp32h2-20221101\r\nBuild:Nov  1 2022\r\n";
    static const uint8_t ack[] = {0xDE, 0xAD, 0x05, 0x00, 0x06, 0x01, 0x8F};
    static const uint8_t ready[] = {0xDE, 0xAD, 0x0E, 0x00, 0x06, 0xC0, 0x5D, 0x50,
                                    0xD4, 0x00, 0x01, 0x02, 0x00, 0xFF, 0x00, 0x00};
    pipe_put(&to_host, (const uint8_t *)banner, strlen(banner));
    pipe_put(&to_host, ack, sizeof(ack));
    pipe_put(&to_host, ready, sizeof(ready));
    ncp.seq = 1;
    ncp.resets++;
    ncp.mask = 0x07FFF800; // as the ESP32-H2 NCP: the channel mask is not kept over a reboot
}

static void hw_reset(void) { boot(); }

static void on_req(const zbs_hl_t *h)
{
    uint8_t d[64];
    ncp.last_cmd = h->cmd;
    ncp.last_len = h->len < sizeof(ncp.last_args) ? h->len : sizeof(ncp.last_args);
    memcpy(ncp.last_args, h->data, ncp.last_len);
    if (ncp.mute && ncp.mute == h->cmd)
        return;
    switch (h->cmd) {
    case ZBS_NCP_RESET:
        if (h->len && h->data[0] == 2) {
            ncp.factory++;
            ncp.joined = 0;
            ncp.pan = 0xFFFF;
            ncp.ext = 0;
            ncp.channel = 0;
        }
        boot();
        return;
    case ZBS_GET_MODULE_VERSION:
        mt_put32(d, 0x01030005);
        mt_put32(d + 4, 0x05010000);
        mt_put32(d + 8, 0x0103);
        rsp(h->cmd, h->tsn, 0, d, 12);
        return;
    case ZBS_GET_LOCAL_IEEE_ADDR:
        d[0] = 0;
        mt_put64(d + 1, ncp.ieee);
        rsp(h->cmd, h->tsn, 0, d, 9);
        return;
    case ZBS_GET_ZIGBEE_ROLE:
        rsp(h->cmd, h->tsn, 0, &ncp.role, 1);
        return;
    case ZBS_SET_ZIGBEE_ROLE:
        ncp.role = h->data[0];
        break;
    case ZBS_GET_ZIGBEE_CHANNEL_MASK:
        d[0] = 1;
        d[1] = 0;
        mt_put32(d + 2, ncp.mask);
        rsp(h->cmd, h->tsn, 0, d, 6);
        return;
    case ZBS_GET_ZIGBEE_CHANNEL:
        d[0] = 0;
        d[1] = ncp.channel;
        rsp(h->cmd, h->tsn, 0, d, 2);
        return;
    case ZBS_SET_ZIGBEE_CHANNEL_MASK:
        ncp.mask = mt_le32(h->data + 1);
        break;
    case ZBS_GET_PAN_ID:
        mt_put16(d, ncp.pan);
        rsp(h->cmd, h->tsn, 0, d, 2);
        return;
    case ZBS_SET_PAN_ID:
        ncp.pan = mt_le16(h->data);
        break;
    case ZBS_GET_EXTENDED_PAN_ID:
        for (int i = 0; i < 8; i++) // MSB first, as the ESP32-H2 NCP (NWK_FORMATION takes it LSB first)
            d[i] = (uint8_t)(ncp.ext >> (56 - 8 * i));
        rsp(h->cmd, h->tsn, 0, d, 8);
        return;
    case ZBS_GET_JOINED:
        rsp(h->cmd, h->tsn, 0, &ncp.joined, 1);
        return;
    case ZBS_GET_NWK_KEYS: {
        uint8_t k[51] = {'E', 'S', 'P', '-', 'Z', 'B', 'O', 'S', 'S', '-', 'N', 'O', '-', 'K', 'E', 'Y'};
        rsp(h->cmd, h->tsn, 0, k, sizeof(k));
        return;
    }
    case ZBS_NWK_FORMATION:
        ncp.forms++;
        ncp.ext = mt_le64(h->data + 10);
        for (int c = 11; c <= 26; c++)
            if (mt_le32(h->data + 2) & (1UL << c))
                ncp.channel = (uint8_t)c;
        ncp.joined = 1;
        d[0] = 0, d[1] = 0;
        mt_put16(d + 2, ncp.pan);
        d[4] = 0;
        d[5] = 20;
        ncp_send(1, h->cmd, h->tsn, (const uint8_t *)"\x04\x00", d, 6);
        return;
    case ZBS_NWK_START_WITHOUT_FORMATION:
        ncp.starts++;
        if (ncp.pan == 0xFFFF) {
            rsp(h->cmd, h->tsn, 1, NULL, 0);
            return;
        }
        ncp.joined = 1;
        break;
    case ZBS_SET_TC_POLICY:
    case ZBS_AF_SET_SIMPLE_DESC:
    case ZBS_SET_RX_ON_WHEN_IDLE:
    case ZBS_SET_MAX_CHILDREN:
    case ZBS_SET_NWK_KEY:
        break;
    case ZBS_ZDO_SET_NODE_DESC_MANUF_CODE:
        ncp.manuf = mt_le16(h->data);
        break;
    case ZBS_ZDO_PERMIT_JOINING_REQ:
        ncp.permits++;
        if (ncp.npj < 8 && h->len >= 4) {
            ncp.pj_dst[ncp.npj] = mt_le16(h->data);
            ncp.pj_dur[ncp.npj] = h->data[2];
            ncp.pj_tc[ncp.npj++] = h->data[3];
        }
        if (ncp.pj_echo && h->len >= 4 && mt_le16(h->data) >= 0xFFF8) {
            rsp(h->cmd, h->tsn, h->data[2] == 0xFF ? 0xFE : h->data[2], NULL, 0);
            return;
        }
        break;
    case ZBS_APSDE_DATA_REQ: { // confirm: ieee8 dst_ep src_ep tx_time4 ...; nwk 0x0bad fails
        uint16_t dst = mt_le16(h->data + 3);
        memset(d, 0, 16);
        d[8] = h->data[15];
        d[9] = h->data[16];
        rsp(h->cmd, h->tsn, dst == 0x0bad ? 0xA7 : 0, d, dst == 0x0bad ? 0 : 16);
        return;
    }
    case ZBS_ZDO_ACTIVE_EP_REQ: { // cnt eps nwk
        uint8_t a[] = {2, 1, 0xF2, h->data[0], h->data[1]};
        rsp(h->cmd, h->tsn, 0, a, sizeof(a));
        return;
    }
    case ZBS_ZDO_MGMT_LQI_REQ: { // total start cnt + 22-byte record
        uint8_t a[3 + 22] = {1, 0, 1};
        a[3 + 16] = 0x34;
        a[3 + 17] = 0x12;
        a[3 + 21] = 0xFE;
        rsp(h->cmd, h->tsn, 0, a, sizeof(a));
        return;
    }
    default:
        rsp(h->cmd, h->tsn, 0xFF, NULL, 0); // NOT_IMPLEMENTED
        return;
    }
    rsp(h->cmd, h->tsn, 0, NULL, 0);
}

static void ncp_frame(const zbs_ll_t *f, void *arg)
{
    if (f->flags & ZBS_FLAG_ACK)
        return;
    if (ncp.lost_acks) { // drop the frame: the host must retransmit with the same sequence
        ncp.lost_acks--;
        return;
    }
    uint8_t a[7];
    pipe_put(&to_host, a, zbs_build_ack((uint8_t)((f->flags >> 2) & 3), a));
    zbs_hl_t h;
    if (zbs_hl_parse(f->body, f->len, &h) && h.type == ZBS_TYPE_REQUEST)
        on_req(&h);
}

static volatile bool ncp_run = true;
static void *ncp_task(void *arg)
{
    uint8_t b[512];
    while (ncp_run) {
        int n = pipe_get(&to_ncp, b, sizeof(b), 50);
        if (n > 0)
            zbs_parser_feed(&ncp.p, b, (size_t)n, ncp_frame, NULL);
    }
    return NULL;
}

int main(void)
{
    pthread_t th;
    ncp.ieee = 0x7c2c67fffe123456ULL;
    ncp.role = 0;
    ncp.pan = 0xFFFF;
    ncp.mask = 1UL << 11;
    pthread_create(&th, NULL, ncp_task, NULL);
    const zb_adapter_ops_t *a = &zb_adapter_zboss;
    zb_transport_cfg_t t = {.url = "uart", .baud = 115200, .hw_reset = hw_reset};
    zb_adapter_info_t info;

    // init: hard reset -> boot frame, version, IEEE
    CHECK(a->init(&t) == ESP_OK);
    a->get_info(&info);
    CHECK(!strcmp(info.name, "zboss") && !strncmp(info.fw, "ZBOSS 1.3.0.5", 13) && info.ieee == ncp.ieee);
    CHECK(ncp.resets == 1);

    // adopt with an empty NCP -> NOT_FOUND
    zb_network_cfg_t adopt = {0};
    CHECK(a->start(&adopt) == ESP_ERR_NOT_FOUND);

    // configured network on channel 20: factory reset, formation, reboot, start
    zb_network_cfg_t n = {.channel = 20, .pan_id = 0x1a62, .ext_pan_id = 0xdddddddddddddddd};
    for (int i = 0; i < 16; i++)
        n.net_key[i] = (uint8_t)(i + 1);
    int e0 = n_evs;
    CHECK(a->start(&n) == ESP_OK);
    CHECK(ncp.factory == 1 && ncp.forms == 1 && ncp.pan == 0x1a62 && ncp.channel == 20 && ncp.ext == n.ext_pan_id);
    a->get_info(&info);
    CHECK(info.up && info.channel == 20 && info.pan_id == 0x1a62 && info.ext_pan_id == n.ext_pan_id &&
          info.net_key[0] == 1 && info.net_key[15] == 16);
    zb_evt_t *ev = wait_ev(ZB_EVT_NET_UP, e0);
    CHECK(ev && ev->status == 1 && ev->nwk == 0x1a62);

    // same configuration again (reboot: all-channel mask, ext PAN read MSB first): resume, no formation
    a->deinit();
    CHECK(a->init(&t) == ESP_OK);
    e0 = n_evs;
    CHECK(a->start(&n) == ESP_OK && ncp.forms == 1 && ncp.factory == 1);
    ev = wait_ev(ZB_EVT_NET_UP, e0);
    CHECK(ev && ev->status == 0);
    a->get_info(&info);
    CHECK(info.channel == 20 && info.ext_pan_id == n.ext_pan_id);

    // adopt the stored network
    CHECK(a->start(&adopt) == ESP_OK && ncp.forms == 1);
    a->get_info(&info);
    CHECK(info.pan_id == 0x1a62 && info.channel == 20);

    // a lost answer is not "no network": error (retry), nothing formed
    ncp.mute = ZBS_GET_PAN_ID;
    CHECK(a->start(&adopt) == ESP_FAIL && a->start(&n) == ESP_FAIL && ncp.forms == 1 && ncp.factory == 1);
    ncp.mute = 0;

    // reset_nwk: re-form although everything matches
    n.reset_nwk = true;
    CHECK(a->start(&n) == ESP_OK && ncp.forms == 2 && ncp.factory == 2);
    n.reset_nwk = false;

    // permit join (broadcast) on the ESP32 NCP: the coordinator (0x0000), then Mgmt_Permit_Joining to 0xFFFC so the
    // routers open and, above all, close too (#43). Bytes: dst16 LE, duration, tc_significance 1.
    ncp.npj = 0;
    CHECK(a->permit_join(180, 0xFFFC) == ESP_OK && ncp.npj == 2);
    CHECK(ncp.pj_dst[0] == 0x0000 && ncp.pj_dur[0] == 180 && ncp.pj_tc[0] == 1);
    CHECK(ncp.pj_dst[1] == 0xFFFC && ncp.pj_dur[1] == 180 && ncp.pj_tc[1] == 1);
    CHECK(ncp.last_cmd == ZBS_ZDO_PERMIT_JOINING_REQ && ncp.last_args[0] == 0xFC && ncp.last_args[1] == 0xFF && ncp.last_args[2] == 180);
    ncp.npj = 0;
    CHECK(a->permit_join(0, 0xFFFC) == ESP_OK && ncp.npj == 2 && ncp.pj_dst[0] == 0 && ncp.pj_dur[0] == 0 &&
          ncp.pj_dst[1] == 0xFFFC && ncp.pj_dur[1] == 0); // close reaches the routers
    // older esp-coordinator: the broadcast answer carries the duration as "status" -> still a success
    ncp.pj_echo = true;
    ncp.npj = 0;
    CHECK(a->permit_join(180, 0xFFFC) == ESP_OK && ncp.npj == 2);
    CHECK(a->permit_join(255, 0xFFFC) == ESP_OK); // ZBOSS clamps 255 to 254
    CHECK(a->permit_join(0, 0xFFFC) == ESP_OK);
    ncp.pj_echo = false;
    // one router: unicast only, no local request
    ncp.npj = 0;
    CHECK(a->permit_join(60, 0x1234) == ESP_OK && ncp.npj == 1 && ncp.pj_dst[0] == 0x1234 && ncp.pj_dur[0] == 60);

    // APS unicast -> confirm -> TX_STATUS(tsn, status); failure status passes through
    const uint8_t zcl[] = {0x10, 0x42, 0x00, 0x05, 0x00};
    zb_aps_tx_t tx = {.dst_nwk = 0x1234, .dst_ep = 1, .src_ep = 1, .profile = 0x0104, .cluster = 0, .data = zcl,
                      .len = 5, .tsn = 0x42};
    e0 = n_evs;
    CHECK(a->send_aps(&tx) == ESP_OK);
    ev = wait_ev(ZB_EVT_TX_STATUS, e0);
    CHECK(ev && ev->tsn == 0x42 && ev->status == 0 && ev->src_ep == 1);
    CHECK(ncp.last_cmd == ZBS_APSDE_DATA_REQ && ncp.last_args[18] == 2 && ncp.last_args[19] == 4);
    tx.dst_nwk = 0x0bad;
    tx.tsn = 0x43;
    e0 = n_evs;
    CHECK(a->send_aps(&tx) == ESP_OK);
    ev = wait_ev(ZB_EVT_TX_STATUS, e0);
    CHECK(ev && ev->tsn == 0x43 && ev->status == 0xA7);
    tx.group = true; // group: mode 1, no APS ACK
    tx.dst_nwk = 5;
    CHECK(a->send_aps(&tx) == ESP_OK && ncp.last_args[18] == 1 && ncp.last_args[19] == 0);

    // lost frame: retransmitted with the same sequence + retransmit flag, then answered
    ncp.lost_acks = 1;
    tx.group = false;
    tx.dst_nwk = 0x1234;
    CHECK(a->send_aps(&tx) == ESP_OK);

    // ZDO: Active_EP_req -> standard Active_EP_rsp (status nwk cnt eps)
    e0 = n_evs;
    CHECK(a->send_zdo(0x1234, 0x0005, (const uint8_t *)"\x34\x12", 2) == ESP_OK);
    ev = wait_ev(ZB_EVT_ZDO_RX, e0);
    CHECK(ev && ev->cluster == 0x8005 && ev->nwk == 0x1234 && ev->len == 6 && ev->data[3] == 2 && ev->data[5] == 0xF2);
    // Mgmt_Lqi_req to the coordinator: the answer carries no address, the pending table supplies it
    e0 = n_evs;
    CHECK(a->send_zdo(0x0000, 0x0031, (const uint8_t *)"\x00", 1) == ESP_OK);
    ev = wait_ev(ZB_EVT_ZDO_RX, e0);
    CHECK(ev && ev->cluster == 0x8031 && ev->nwk == 0 && ev->len == 26 && ev->data[3] == 1 && ev->data[25] == 0xFE);
    CHECK(a->send_zdo(0x1234, 0x0038, (const uint8_t *)"\x00", 1) == ESP_ERR_NOT_SUPPORTED);
    // leave
    CHECK(a->leave(0x0011223344556677ULL, 0x1234, false) == ESP_OK && ncp.last_cmd == ZBS_ZDO_MGMT_LEAVE_REQ &&
          ncp.last_args[0] == 0x34 && ncp.last_args[2] == 0x77 && ncp.last_args[10] == 0);

    // indications: Lumi announce -> DEV_ANNCE + manufacturer code switch before the next request
    uint8_t an[11] = {0x78, 0x56};
    mt_put64(an + 2, 0x54ef441000abcdefULL);
    an[10] = 0x80;
    e0 = n_evs;
    ncp_send(2, ZBS_ZDO_DEV_ANNCE_IND, -1, NULL, an, sizeof(an));
    ev = wait_ev(ZB_EVT_DEV_ANNCE, e0);
    CHECK(ev && ev->nwk == 0x5678 && ev->ieee == 0x54ef441000abcdefULL && ev->status == 0x80);
    CHECK(a->send_zdo(0x5678, 0x0002, (const uint8_t *)"\x78\x56", 2) == ESP_OK && ncp.manuf == 0x115F);
    // data indication: attribute report
    uint8_t ind[24 + 5] = {0, 5, 0, 0x00, 0x78, 0x56, 0, 0, 0, 0, 1, 1, 0x06, 0x00, 0x04, 0x01,
                           7, 0x78, 0x56, 0, 0, 180, 0xC4, 0, 0x18, 0x01, 0x0A, 0x00, 0x00};
    e0 = n_evs;
    ncp_send(2, ZBS_APSDE_DATA_IND, -1, NULL, ind, sizeof(ind));
    ev = wait_ev(ZB_EVT_APS_RX, e0);
    CHECK(ev && ev->nwk == 0x5678 && ev->cluster == 6 && ev->lqi == 180 && ev->len == 5 && ev->data[0] == 0x18 &&
          ev->status == 0);
    // leave indication
    uint8_t lv[9];
    mt_put64(lv, 0x54ef441000abcdefULL);
    lv[8] = 0;
    e0 = n_evs;
    ncp_send(2, ZBS_NWK_LEAVE_IND, -1, NULL, lv, sizeof(lv));
    ev = wait_ev(ZB_EVT_DEV_LEAVE, e0);
    CHECK(ev && ev->ieee == 0x54ef441000abcdefULL);

    // NCP reboots on its own -> ADAPTER_ERR (the core restarts the adapter)
    e0 = n_evs;
    boot();
    ev = wait_ev(ZB_EVT_ADAPTER_ERR, e0);
    CHECK(ev && ev->status == 2);

    a->deinit();
    ncp_run = false;
    pthread_join(th, NULL);
    for (int i = 0; i < n_evs; i++)
        free(evs[i].data);
    printf("test_zboss_drv: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}

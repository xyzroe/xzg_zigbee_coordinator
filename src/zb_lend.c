// Command-level radio loan (include/zb_lend.h): SPSC ring from the adapter rx path to the borrower.
#include "zb_lend.h"
#include <string.h>
#include "zb_adapter.h"
#include "zb_core.h"
#include "zb_port.h"

#define LQ 24
static struct {
    uint16_t id;
    uint8_t n, d[48];
} s_q[LQ];
static volatile uint32_t s_head, s_tail; // written by the borrower / by the rx path
static volatile bool s_on;

static zb_radio_proto_t proto_of(const zb_adapter_ops_t *a)
{
    return a == &zb_adapter_ezsp ? ZB_RADIO_EZSP : a == &zb_adapter_zstack ? ZB_RADIO_ZSTACK
         : a == &zb_adapter_zboss ? ZB_RADIO_ZBOSS : ZB_RADIO_ANY;
}

void zb_lend_info(zb_lend_info_t *o)
{
    const zb_adapter_ops_t *a = zb_core_adapter();
    zb_adapter_info_t i = {0};
    *o = (zb_lend_info_t){.proto = proto_of(a), .lendable = a && a->cmd};
    if (a && a->get_info && a->get_info(&i) == ESP_OK) {
        o->net_up = i.up;
        o->channel = i.up ? i.channel : 0;
    }
}

void zb_lend_feed(uint16_t id, const uint8_t *d, size_t n)
{
    uint32_t t = s_tail;
    if (!s_on || t - s_head >= LQ)
        return;
    s_q[t % LQ].id = id;
    s_q[t % LQ].n = (uint8_t)(n > sizeof(s_q[0].d) ? sizeof(s_q[0].d) : n);
    memcpy(s_q[t % LQ].d, d, s_q[t % LQ].n);
    __atomic_store_n(&s_tail, t + 1, __ATOMIC_RELEASE);
}

static int l_req(void *c, uint16_t id, const uint8_t *pl, size_t n, uint8_t *rsp, size_t max, int tmo)
{
    const zb_adapter_ops_t *a = zb_core_adapter();
    (void)c;
    return a && a->cmd && n <= 255 ? a->cmd(id, pl, (uint8_t)n, rsp, max, tmo) : -1;
}

static int l_next(void *c, uint16_t *id, uint8_t *d, size_t max, int tmo)
{
    (void)c;
    for (uint32_t t0 = zb_ms(); __atomic_load_n(&s_tail, __ATOMIC_ACQUIRE) == s_head;) {
        if ((int)(zb_ms() - t0) >= tmo)
            return 0;
        zb_sleep(10);
    }
    uint32_t h = s_head;
    size_t n = s_q[h % LQ].n > max ? max : s_q[h % LQ].n;
    memcpy(d, s_q[h % LQ].d, n);
    *id = s_q[h % LQ].id;
    s_head = h + 1;
    return (int)n;
}

int zb_lend_begin(zb_radio_cmd_t *out)
{
    const zb_adapter_ops_t *a = zb_core_adapter();
    if (!a || !a->cmd)
        return -1;
    if (__atomic_exchange_n(&s_on, true, __ATOMIC_ACQ_REL))
        return -2;
    s_head = s_tail;
    *out = (zb_radio_cmd_t){.request = l_req, .next = l_next, .ctx = NULL};
    // EZSP radio tools need the negotiated version (status width, frame args) and refuse without it
    if (proto_of(a) == ZB_RADIO_EZSP && a->proto_ver)
        out->ezsp_ver = a->proto_ver();
    return 0;
}

void zb_lend_end(void) { __atomic_store_n(&s_on, false, __ATOMIC_RELEASE); }

bool zb_lend_active(void) { return __atomic_load_n(&s_on, __ATOMIC_ACQUIRE); }

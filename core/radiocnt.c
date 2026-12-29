#include "radiocnt.h"
#include <string.h>

// EmberCounterType indices (bellows types/named.py, zigbee-herdsman ember/enums.ts)
enum { MAC_RX_BC = 0, MAC_TX_BC = 1, MAC_RX_UC = 2, MAC_TX_UC_OK = 3, MAC_TX_UC_RETRY = 4, MAC_TX_UC_FAIL = 5,
       APS_TX_UC_RETRY = 10, APS_TX_UC_FAIL = 11, ASH_OVERFLOW = 18, ASH_FRAMING = 19, ASH_OVERRUN = 20, PHY_CCA_FAIL = 32 };

void zb_rc_init(zb_radio_counters_t *c, bool znp, bool ezsp)
{
    memset(c, 0xFF, sizeof(*c));
    c->tx_ok = c->tx_fail = 0;
    if (znp)
        c->no_ack = c->cca_fail = c->no_route = 0;
    if (ezsp)
        c->cca_fail = c->mac_rx = c->mac_tx = c->mac_tx_fail = c->mac_retry = c->aps_retry = c->aps_fail = c->ash_err = 0;
}

void zb_rc_zero(zb_radio_counters_t *c)
{
    uint32_t *f = (uint32_t *)c;
    for (size_t i = 0; i < sizeof(*c) / sizeof(uint32_t); i++)
        if (f[i] != ZB_RC_NA)
            f[i] = 0;
}

static void add(uint32_t *f, uint32_t v)
{
    if (*f != ZB_RC_NA)
        *f = *f + v >= ZB_RC_NA ? ZB_RC_NA - 1 : *f + v; // saturate below the n/a marker
}

void zb_rc_tx(zb_radio_counters_t *c, bool znp, uint8_t status)
{
    add(status ? &c->tx_fail : &c->tx_ok, 1);
    if (!znp)
        return;
    if (status == 0xE9) // MAC_NO_ACK
        add(&c->no_ack, 1);
    else if (status == 0xE1) // MAC_CHANNEL_ACCESS_FAILURE
        add(&c->cca_fail, 1);
    else if (status == 0xCD) // NWK_NO_ROUTE
        add(&c->no_route, 1);
}

void zb_rc_ember(zb_radio_counters_t *c, const uint8_t *b, size_t len)
{
    size_t n = len / 2;
#define V(i) ((i) < n ? (uint32_t)(b[2 * (i)] | (b[2 * (i) + 1] << 8)) : 0u)
    add(&c->mac_rx, V(MAC_RX_BC) + V(MAC_RX_UC));
    add(&c->mac_tx, V(MAC_TX_BC) + V(MAC_TX_UC_OK));
    add(&c->mac_tx_fail, V(MAC_TX_UC_FAIL));
    add(&c->mac_retry, V(MAC_TX_UC_RETRY));
    add(&c->aps_retry, V(APS_TX_UC_RETRY));
    add(&c->aps_fail, V(APS_TX_UC_FAIL));
    add(&c->ash_err, V(ASH_OVERFLOW) + V(ASH_FRAMING) + V(ASH_OVERRUN));
    if (n > PHY_CCA_FAIL)
        add(&c->cca_fail, V(PHY_CCA_FAIL));
    else // older NCPs send fewer counters: no CCA counter
        c->cca_fail = ZB_RC_NA;
#undef V
}

bool zb_txp_znp(uint8_t product, int8_t req, const uint8_t *rsp, int n, int8_t *actual)
{
    if (n < 1)
        return false;
    if (product == 1) { // 3.x.0: SUCCESS or INVALID_PARAMETER, no read back
        if (rsp[0])
            return false;
        *actual = req;
        return true;
    }
    *actual = (int8_t)rsp[0]; // 1.2 / 3.0.x: the closest supported setting
    return true;
}

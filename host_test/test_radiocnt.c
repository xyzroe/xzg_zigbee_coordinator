// core/radiocnt.c: SYS_SET_TX_POWER answers per Z-Stack product, send-confirm buckets, EZSP counter lists
#include <stdio.h>
#include <string.h>
#include "radiocnt.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static void put16(uint8_t *b, int i, uint16_t v) { b[2 * i] = v & 0xFF; b[2 * i + 1] = v >> 8; }

int main(void)
{
    int8_t a = 0;
    // Z-Stack 3.x.0 (product 1): status byte (zigpy-znp: SUCCESS or INVALID_PARAMETER)
    uint8_t ok = 0x00, bad = 0x02;
    CHECK(zb_txp_znp(1, 5, &ok, 1, &a) && a == 5);
    CHECK(!zb_txp_znp(1, 25, &bad, 1, &a));
    CHECK(!zb_txp_znp(1, 5, &ok, 0, &a));
    // 1.2 / 3.0.x: the applied power, negative values too
    uint8_t clamp = 4, neg = 0xF6; // +4, -10
    CHECK(zb_txp_znp(2, 9, &clamp, 1, &a) && a == 4);
    CHECK(zb_txp_znp(0, -10, &neg, 1, &a) && a == -10);

    zb_radio_counters_t c;
    zb_rc_init(&c, true, false); // Z-Stack: confirm buckets, no chip counters
    CHECK(c.tx_ok == 0 && c.no_ack == 0 && c.mac_rx == ZB_RC_NA && c.ash_err == ZB_RC_NA);
    zb_rc_tx(&c, true, 0x00);
    zb_rc_tx(&c, true, 0x00);
    zb_rc_tx(&c, true, 0xE9);
    zb_rc_tx(&c, true, 0xE1);
    zb_rc_tx(&c, true, 0xCD);
    zb_rc_tx(&c, true, 0xB7); // APS_NO_ACK: only a failure
    CHECK(c.tx_ok == 2 && c.tx_fail == 4 && c.no_ack == 1 && c.cca_fail == 1 && c.no_route == 1);
    CHECK(c.mac_rx == ZB_RC_NA); // never touched

    zb_rc_init(&c, false, true); // EZSP
    CHECK(c.no_ack == ZB_RC_NA && c.no_route == ZB_RC_NA && c.cca_fail == 0 && c.mac_retry == 0);
    zb_rc_tx(&c, false, 0xE9); // ember status: no Z-Stack buckets
    CHECK(c.tx_fail == 1 && c.no_ack == ZB_RC_NA && c.cca_fail == 0);
    uint8_t b[42 * 2] = {0};
    put16(b, 0, 10); put16(b, 2, 20);  // rx bc + uc
    put16(b, 1, 3); put16(b, 3, 7);    // tx bc + uc ok
    put16(b, 4, 5); put16(b, 5, 2);    // mac retry / fail
    put16(b, 10, 1); put16(b, 11, 4);  // aps retry / fail
    put16(b, 18, 1); put16(b, 19, 1); put16(b, 20, 1); // ash errors
    put16(b, 32, 9);                   // PHY CCA fail
    zb_rc_ember(&c, b, sizeof(b));
    zb_rc_ember(&c, b, sizeof(b));     // read-and-clear twice: sums
    CHECK(c.mac_rx == 60 && c.mac_tx == 20 && c.mac_retry == 10 && c.mac_tx_fail == 4);
    CHECK(c.aps_retry == 2 && c.aps_fail == 8 && c.ash_err == 6 && c.cca_fail == 18);
    put16(b, 0, 0xFFFF);
    zb_rc_ember(&c, b, sizeof(b));     // full 16-bit values add up, no wrap
    CHECK(c.mac_rx == 60 + 0xFFFF + 20);
    zb_rc_ember(&c, b, 21 * 2);        // old NCP: 21 counters, no CCA one
    CHECK(c.cca_fail == ZB_RC_NA && c.ash_err == 12);
    zb_rc_ember(&c, b, 3);             // odd length: only whole values
    CHECK(c.mac_rx == 60 + 0xFFFF + 20 + 0xFFFF + 20 + 0xFFFF);
    c.tx_ok = ZB_RC_NA - 1;
    zb_rc_tx(&c, false, 0);
    CHECK(c.tx_ok == ZB_RC_NA - 1); // saturates, never turns into "n/a"
    zb_rc_zero(&c);
    CHECK(c.tx_ok == 0 && c.mac_rx == 0 && c.cca_fail == ZB_RC_NA && c.no_ack == ZB_RC_NA);
    printf("test_radiocnt: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

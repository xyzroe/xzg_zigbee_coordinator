#pragma once
// Pure helpers for TX power answers and radio counters (no I/O; host-tested in host_test/test_radiocnt.c).
#include <stddef.h>
#include <stdint.h>
#include "zb_adapter.h"

void zb_rc_init(zb_radio_counters_t *c, bool znp, bool ezsp); // all ZB_RC_NA except what this radio type delivers
void zb_rc_zero(zb_radio_counters_t *c);                      // reset: available fields to 0, ZB_RC_NA ones stay
// one send confirmation; znp: status is a Z-Stack status (no-ack / CCA / no-route buckets)
void zb_rc_tx(zb_radio_counters_t *c, bool znp, uint8_t status);
// EZSP readCounters / readAndClearCounters answer: uint16 LE per EmberCounterType, as many as the NCP sends
void zb_rc_ember(zb_radio_counters_t *c, const uint8_t *body, size_t len);
// MT SYS_SET_TX_POWER SRSP. product 1 (Z-Stack 3.x.0): status byte; 1.2 / 3.0.x: the applied dBm.
// true = accepted, *actual = dBm in effect
bool zb_txp_znp(uint8_t product, int8_t req, const uint8_t *rsp, int n, int8_t *actual);

#pragma once
// Command-level loan of the running local coordinator's radio to host code, as a zb_radio_cmd_t of
// xzg_radio_component (which holds all chip knowledge). Requests go through the adapter's own request path;
// unsolicited frames (EZSP callbacks / ZNP AREQs) are copied to the borrower while the loan lasts, their normal
// processing continues. No protocol knowledge here. One borrower at a time.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "zb_radio.h"

typedef struct {
    zb_radio_proto_t proto; // ANY = no running adapter
    bool lendable;          // the adapter supports command-level access
    bool net_up;
    uint8_t channel;        // 0 = unknown
} zb_lend_info_t;
void zb_lend_info(zb_lend_info_t *o);
int zb_lend_begin(zb_radio_cmd_t *out); // 0 = lent, -1 = not lendable / no adapter, -2 = already lent
void zb_lend_end(void);
bool zb_lend_active(void); // a borrower holds the radio now (core: no adapter restart meanwhile)
void zb_lend_feed(uint16_t id, const uint8_t *d, size_t n); // adapters, rx path: unsolicited frame

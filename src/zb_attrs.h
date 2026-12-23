#pragma once
// Per-attribute read status for the web UI (task 3): which attributes answered, which the device reports as
// unsupported, which timed out and which were never read. Pure logic (cJSON + ZCL parser), host-testable.
#include <stdint.h>
#include <stddef.h>
#include "cJSON.h"
// Standard attributes worth reading for an in-cluster (as used by homed properties). Returns count (<= max).
int zb_attrs_known(uint16_t cluster, uint16_t *out, int max);
// One entry: 32 bytes. (As a cJSON tree an entry took about 350 bytes, a mains device with 20-24 attributes 7-8 KB.)
typedef struct {
    uint16_t cluster, attr;
    uint8_t ep, st, status, type, vk; // st: index of the names below; vk: which value is set
    uint32_t sent, ts;                // ms of the request; unix time of the answer
    union { double num; char *str; } v;
} zb_attr_ent_t;
#define ZB_ATTRS_MAX 128 // entries per device; further attributes are not listed
typedef struct { zb_attr_ent_t *e; uint8_t n, cap; } zb_attrs_t; // {0} = empty
// Entry for (ep, cluster, attr): created as "notRead" when missing; NULL = no memory / list full. Valid until the next call.
zb_attr_ent_t *zb_attrs_entry(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint16_t attr);
// Mark entry as sent at time `now_ms` (st "pending").
void zb_attrs_pending(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint16_t attr, uint32_t now_ms);
// Read Attributes Response / Report payload (after ZCL header): kind = 0x01 or 0x0A. ts = unix time.
// Status 0 -> "ok" + type + value, 0x86 -> "unsupported", other -> "error" + status. Returns attributes parsed or -1.
int zb_attrs_apply(zb_attrs_t *l, uint8_t ep, uint16_t cluster, uint8_t kind, const uint8_t *p, size_t n, uint32_t ts);
// "pending" entries older than timeout_ms -> "timeout". Returns number changed.
int zb_attrs_expire(zb_attrs_t *l, uint32_t now_ms, uint32_t timeout_ms);
cJSON *zb_attrs_json(const zb_attrs_t *l); // [{"ep","cluster","attr","st","sent","ts","status","type","value"}..], l may be NULL
void zb_attrs_free(zb_attrs_t *l);

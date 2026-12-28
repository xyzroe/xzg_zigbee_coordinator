#pragma once
// Change ring of the application hook (xzg_zigbee_config_t.change). Producers run in the core task with the core lock held
// (or in another task that holds it); zb_change_flush() hands the records to the subscriber after the lock is released.
#include "xzg_zigbee.h"
#include "zb_types.h"
#include "cJSON.h"
#define ZB_CHANGE_RING 16
bool zb_change_init(void (*cb)(const zb_change_t *c)); // NULL = off (no heap); false = no memory (hook off)
bool zb_change_on(void);
// One record. d may be NULL (network); ieee is used then. key/val/old may be NULL. val/old: cJSON values, copied as JSON text.
void zb_change_add(zb_change_kind_t kind, const zb_device_t *d, uint64_t ieee, uint8_t ep, const char *key, const cJSON *val,
                   const cJSON *old, int status);
void zb_change_flush(void); // core task, NO lock held: calls the subscriber once per record
uint32_t zb_change_drops(void);
size_t zb_change_heap(void); // bytes of the ring (0 when the hook is off)

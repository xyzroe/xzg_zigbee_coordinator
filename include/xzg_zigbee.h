#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"
#include "zb_adapter.h"

// ---- change hook (automations; IR `received` / BLE `change` style) ----
typedef enum {
    ZB_CH_VALUE = 1,    // state key changed: val = new, old = previous (NULL = the key is new)
    ZB_CH_ACTION,       // event key (action*, event*, scene*): val, old = NULL; sent every time, also when equal to the last one
    ZB_CH_JOINED,       // device joined (announce of a new device)
    ZB_CH_LEFT,         // device left or was removed
    ZB_CH_INTERVIEW,    // interview done: status 0 = finished, 1 = failed
    ZB_CH_ONLINE,       // heard again after being offline (or first time active after the start)
    ZB_CH_OFFLINE,      // availability timeout expired
    ZB_CH_SET_RESULT,   // status 0 = the device reported back after a set, 1 = no answer after the retry; key = first key of the set
    ZB_CH_GROUP_RESULT, // ieee = group pseudo-IEEE, status = ZCL status of the group request (0 = success)
    ZB_CH_NETWORK,      // coordinator state or permit join changed (ieee 0); read xzg_zigbee_status_json() outside the callback
} zb_change_kind_t;

// One change. All pointers are borrowed for the length of the call (copy what you keep).
typedef struct {
    zb_change_kind_t kind;
    uint64_t ieee;          // device, group pseudo-IEEE, or 0 (network)
    const char *id, *name;  // "0x00124b..." or "group_3" ("" for the network); friendly name ("" when none)
    uint8_t ep;             // endpoint of a multi-endpoint key ("_<ep>" suffix), 0 = none
    const char *key;        // state key with "_<ep>" as in MQTT (VALUE, ACTION, SET_RESULT); NULL otherwise
    const char *val, *old;  // JSON literal text: 21.5  true  "on"; NULL = none. Long strings are cut (still valid JSON)
    int status;
} zb_change_t;

// Public entry of the component. fs_root: directory (a mounted filesystem) for the device database and the library
// cache, copied; NULL = Kconfig XZG_ZIGBEE_FS_ROOT ("/zigbee"). Point it at a filesystem that survives app and web FS
// updates (device records are saved there atomically and finished after a power cut). fs_free: free bytes of that filesystem (called before each file is written, from
// several tasks), NULL = not checked; with it the component never fills the filesystem to the last block.
// channel: used only to form a network when the radio has none. A network the radio holds is always kept, whatever its
// channel is; on_network (may be NULL, core task) reports the real channel at each start, so the settings can follow it.
// A new network on another channel: zb_core_request_network() + restart.
// change (may be NULL = off, no RAM used): every changed value, event, availability change, set result and network change,
// also without MQTT (automations). Runs in the zb_core task AFTER the core lock is released; must not block or wait for the
// core (no zb_core_lock(), no xzg_zigbee_get()); xzg_zigbee_set() / zb_cmd_post() are fine (they only queue). 16 records are
// buffered per core step; when the ring is full the oldest is dropped and counted ("changeDrops" in the status).
typedef struct { zb_adapter_type_t adapter; zb_transport_cfg_t transport; uint8_t channel; const char *lib_url; uint16_t max_devices; const char *fs_root; size_t (*fs_free)(void);
    void (*on_network)(uint8_t channel, uint16_t pan_id);
    void (*change)(const zb_change_t *c);
    // TX power: tx_power_set = false (zero-initialised) leaves the radio at its firmware default; else tx_power dBm is
    // sent after every network start. The radio clamps or refuses it; the status shows the value in effect.
    bool tx_power_set; int8_t tx_power; } xzg_zigbee_config_t;
esp_err_t xzg_zigbee_start(const xzg_zigbee_config_t *cfg);
// New TX power, any task; applied by the core task when the network is up. set = false: back to the firmware default,
// which the radio takes only at its next reset (none of the radios has a "default" command); the status says so.
esp_err_t xzg_zigbee_set_tx_power(bool set, int8_t dbm);
// Radio counters since start / the last reset (ZB_RC_NA = not available on this radio); any task.
// Chip counters (EZSP) are collected every 60 s. since_s may be NULL. false = coordinator not started.
bool xzg_zigbee_counters(zb_radio_counters_t *out, uint32_t *since_s);
void xzg_zigbee_counters_reset(void);
cJSON *xzg_zigbee_status_json(void); // §4 status object, caller frees
// Last value of a state key, any task except inside `change` (short core lock). out gets the JSON literal text (cut to n).
// age_s (may be NULL): seconds since the device was last heard. false = unknown device or key.
bool xzg_zigbee_get(uint64_t ieee, const char *key, char *out, size_t n, uint32_t *age_s);
int xzg_zigbee_online(void); // active devices that are not offline (any task except inside `change`)
// Set for a device or a group pseudo-IEEE (zb_group_ieee()), ep 0 = default; json = object as on MQTT .../set.
// Any task (also `change`): only queues; ESP_ERR_NO_MEM / ESP_FAIL when the queue is full.
esp_err_t xzg_zigbee_set(uint64_t ieee, uint8_t ep, const char *json);

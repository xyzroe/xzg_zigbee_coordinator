#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"
#include "zb_adapter.h"
// Public entry of the component. fs_root: directory (a mounted filesystem) for the device database and the library
// cache, copied; NULL = Kconfig XZG_ZIGBEE_FS_ROOT ("/zigbee"). Point it at a filesystem that survives app and web FS
// updates (device records are saved there atomically and finished after a power cut). fs_free: free bytes of that filesystem (called before each file is written, from
// several tasks), NULL = not checked; with it the component never fills the filesystem to the last block.
// channel: used only to form a network when the radio has none. A network the radio holds is always kept, whatever its
// channel is; on_network (may be NULL, core task) reports the real channel at each start, so the settings can follow it.
// A new network on another channel: zb_core_request_new_network() + restart.
typedef struct { zb_adapter_type_t adapter; zb_transport_cfg_t transport; uint8_t channel; const char *lib_url; uint16_t max_devices; const char *fs_root; size_t (*fs_free)(void);
    void (*on_network)(uint8_t channel, uint16_t pan_id); } xzg_zigbee_config_t;
esp_err_t xzg_zigbee_start(const xzg_zigbee_config_t *cfg);
cJSON *xzg_zigbee_status_json(void); // §4 status object, caller frees

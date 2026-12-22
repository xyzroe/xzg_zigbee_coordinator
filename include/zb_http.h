#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "cJSON.h"
// REST /api/zigbee/*, see docs/ZIGBEE_INTERFACES.md §4

// Services of the main component that the handlers need; main sets them before zb_http_register().
typedef struct
{
    esp_err_t (*register_uri)(httpd_handle_t server, const httpd_uri_t *uri); // login + IP check (access.c); NULL = plain registration
    cJSON *(*cfg_get)(void);                                     // full ZCFG object (§6), caller frees
} zb_http_hooks_t;

void zb_http_set_hooks(const zb_http_hooks_t *hooks);
esp_err_t zb_http_register(httpd_handle_t server);

// Core API used by the REST layer. Implemented by the core task; until then weak fallbacks in api/zb_http.c
// answer "not supported" (status comes from xzg_zigbee.h). Device objects follow DEV of §4.
esp_err_t zb_core_permit_join(uint8_t seconds, uint64_t ieee); // ieee 0 = whole network, else via that router
esp_err_t zb_core_rename(uint64_t ieee, const char *name);
esp_err_t zb_core_remove(uint64_t ieee, bool force);
esp_err_t zb_core_reinterview(uint64_t ieee);
esp_err_t zb_core_set_values(uint64_t ieee, uint8_t ep, const cJSON *values);
cJSON *xzg_zigbee_devices_json(void);                                   // {"devices":[DEV,...]}, NULL = not available
int xzg_zigbee_device_ids(uint64_t **ids);                              // addresses of the list (zb_free()), -1 = not available
bool xzg_zigbee_device_item_json(uint64_t ieee, char **txt);            // one DEV as text (cJSON_free()), NULL = no memory; false = gone
esp_err_t xzg_zigbee_device_json(uint64_t ieee, cJSON **out);           // DEV + ep/state/options/desc; exposes only in generic mode
// "exposes" and "descOptions" of a device with a description: held (zb_lib_release()), NULL = none; written without a tree
struct zb_desc;
struct zb_out;
const struct zb_desc *zb_api_device_desc(uint64_t ieee);
void zb_api_desc_write(const struct zb_desc *ds, struct zb_out *o);

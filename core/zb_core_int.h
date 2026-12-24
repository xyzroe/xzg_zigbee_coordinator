#pragma once
// Internal core interfaces
#include "zb_core.h"
#include "zb_port.h"
#include "zb_lib.h"
#include "zb_groups.h"

// devdb.c
void zb_devdb_init(const char *dir, uint16_t max_devices);
int zb_devdb_load(void);
zb_device_t *zb_devdb_add(uint64_t ieee, uint16_t nwk); // NULL = limit reached
int zb_devdb_skipped(void);                             // records left on the flash at load: more than max_devices
bool zb_devdb_on_flash(uint64_t ieee);                  // a record file exists (loaded or not)
void zb_devdb_remove(zb_device_t *d);                   // frees + deletes file
esp_err_t zb_devdb_save(const zb_device_t *d);
bool zb_devdb_from_json(zb_device_t *d, const cJSON *j);
cJSON *zb_devdb_to_json(const zb_device_t *d);
// atomic save of a record file (device records, groups.json): <path>.tmp, fsync, rename over <path>; recovery at load
enum { ZB_CUT_NONE = 0, ZB_CUT_CREATED, ZB_CUT_PARTIAL, ZB_CUT_SYNCED };
extern int zb_file_cut; // host tests only: step where the next zb_file_save() stops as after a power cut
esp_err_t zb_file_save(const char *path, const char *data, size_t len);
int zb_file_recover(const char *path, bool (*valid)(const char *data, size_t len)); // 1 finished / 0 none / -1 discarded / -2 error
zb_endpoint_t *zb_dev_set_ep(zb_device_t *d, uint8_t ep, uint16_t profile, uint16_t dev_id, const uint16_t *in, uint8_t n_in, const uint16_t *out, uint8_t n_out);
#include "zb_groups.h"
void zb_dev_free_eps(zb_device_t *d);

// zdo.c: ZDP payload builders (without TSN) / parsers (payload after TSN)
uint16_t zdo_build_nwk(uint8_t *out, uint16_t nwk);                // node desc / active ep
uint16_t zdo_build_simple(uint8_t *out, uint16_t nwk, uint8_t ep); // simple desc
uint16_t zdo_build_bind(uint8_t *out, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster, uint64_t dst_ieee, uint8_t dst_ep);
uint16_t zdo_build_bind_group(uint8_t *out, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster, uint16_t group);
typedef struct { uint8_t status; uint16_t nwk; uint8_t logical_type; uint8_t mac_cap; uint16_t manuf; } zdo_node_desc_t;
typedef struct { uint8_t status; uint16_t nwk; uint8_t n; uint8_t ep[32]; } zdo_active_ep_t;
typedef struct { uint8_t status; uint16_t nwk; uint8_t ep; uint16_t profile, dev_id; uint8_t n_in, n_out; uint16_t in[32], out[32]; } zdo_simple_t;
bool zdo_parse_node_desc(const uint8_t *p, uint16_t n, zdo_node_desc_t *o);
bool zdo_parse_active_ep(const uint8_t *p, uint16_t n, zdo_active_ep_t *o);
bool zdo_parse_simple(const uint8_t *p, uint16_t n, zdo_simple_t *o);

// interview.c (core task)
void zb_iv_start(zb_device_t *d);
void zb_iv_on_zdo(zb_device_t *d, const zb_evt_t *e);
bool zb_iv_on_zcl(zb_device_t *d, const zb_evt_t *e); // true = consumed
void zb_iv_tick(void);
void zb_iv_on_rx(zb_device_t *d); // any message of a device: resumes a lost Basic step
// ota.c: OTA Upgrade server (cluster 0x0019), core task only; frame builders exported for the host test
bool zb_ota_on_zcl(zb_device_t *d, const zb_evt_t *e); // true = consumed
void zb_ota_tick(void);
size_t zb_ota_build_notify(uint8_t *out, uint8_t tsn);
size_t zb_ota_build_qni_rsp(uint8_t *out, uint8_t tsn, uint8_t status, uint16_t manuf, uint16_t type, uint32_t ver, uint32_t size);
size_t zb_ota_build_block_rsp(uint8_t *out, uint8_t tsn, uint8_t status, uint16_t manuf, uint16_t type, uint32_t ver, uint32_t off, const uint8_t *data, uint8_t n);
size_t zb_ota_build_end_rsp(uint8_t *out, uint8_t tsn, uint16_t manuf, uint16_t type, uint32_t ver);
size_t zb_ota_build_read_attrs(uint8_t *out, uint8_t tsn);
void zb_iv_forget(zb_device_t *d);

// network.c
typedef struct { uint8_t magic, channel; uint16_t pan; uint64_t ext; uint8_t key[16]; } zb_net_params_t;
esp_err_t zb_network_start(const zb_adapter_ops_t *a, uint8_t channel, bool force_new);
bool zb_network_request(const zb_net_req_t *r); // see zb_core_request_network()
bool zb_network_info(zb_net_info_t *o);

void zb_core_notify(const zb_device_t *d, const char *event);

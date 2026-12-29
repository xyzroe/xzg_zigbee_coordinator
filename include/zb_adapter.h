#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
// Radio driver interface, see docs/ZIGBEE_INTERFACES.md §1
typedef enum { ZB_ADP_ZSTACK = 0, ZB_ADP_EZSP, ZB_ADP_ZBOSS, ZB_ADP_ZIGATE, ZB_ADP_ESPZB } zb_adapter_type_t;
// url "tcp://host:port" = TCP transport; anything else = local UART uart_num on tx/rx (-1 = pins already set).
// hw_reset (optional, UART only): pulse the radio RST line; the adapter uses it for a hard reset.
typedef struct { const char *url; uint32_t baud; bool rtscts; int uart_num; int tx_pin, rx_pin; void (*hw_reset)(void); } zb_transport_cfg_t;
typedef struct { uint32_t rx_bytes, tx_bytes; uint32_t connects, errors; } zb_transport_stats_t; // rx: radio->host, tx: host->radio; survives adapter re-init
// pan_id == 0 && ext_pan_id == 0 && !reset_nwk = ADOPT: resume whatever network the radio holds, never form;
// start() returns ESP_ERR_NOT_FOUND if the radio has no network.
typedef struct { uint8_t channel; uint16_t pan_id; uint64_t ext_pan_id; uint8_t net_key[16]; bool reset_nwk; } zb_network_cfg_t;
typedef struct { char name[16]; char fw[32]; uint64_t ieee; uint16_t pan_id; uint8_t channel; int8_t tx_power; bool tx_power_known; bool up; zb_transport_stats_t tr;
                 uint64_t ext_pan_id; uint8_t net_key[16]; } zb_adapter_info_t; // ext/key: read back from the radio (adopt)
// tx_power (only when tx_power_known): dBm the radio reports, or where it has no getter (Z-Stack 3.x.0) the value it accepted.
// Radio counters, see docs/ZIGBEE_INTERFACES.md §1.1. ZB_RC_NA = this radio does not tell it.
#define ZB_RC_NA UINT32_MAX
typedef struct {
    uint32_t tx_ok, tx_fail;           // host: send confirmations (AF_DATA_CONFIRM / messageSentHandler / APSDE confirm)
    uint32_t no_ack, cca_fail, no_route; // Z-Stack: confirm statuses 0xE9 / 0xE1 / 0xCD; EZSP: cca_fail from the chip
    uint32_t mac_rx, mac_tx, mac_tx_fail, mac_retry, aps_retry, aps_fail, ash_err; // chip counters (EZSP)
} zb_radio_counters_t;
typedef struct { uint16_t dst_nwk; uint8_t dst_ep, src_ep; uint16_t profile, cluster; uint8_t radius; bool group; const uint8_t *data; uint16_t len; uint8_t tsn; } zb_aps_tx_t;
typedef struct zb_adapter_ops {
  const char *name;
  bool (*alloc)(void); // memory of the adapter, once, before anything else is called; init() does it too
  esp_err_t (*init)(const zb_transport_cfg_t *t);
  esp_err_t (*reset)(bool hard);
  esp_err_t (*start)(const zb_network_cfg_t *n);
  esp_err_t (*permit_join)(uint8_t seconds, uint16_t nwk);
  esp_err_t (*send_aps)(const zb_aps_tx_t *tx);
  esp_err_t (*send_zdo)(uint16_t dst_nwk, uint16_t cluster, const uint8_t *data, uint16_t len);
  esp_err_t (*get_info)(zb_adapter_info_t *out);
  esp_err_t (*leave)(uint64_t ieee, uint16_t nwk, bool rejoin);
  void (*deinit)(void);
  // optional, zb_lend.h: one raw command (EZSP frame id / ZNP cmd0<<8|cmd1) through the adapter's request path;
  // response payload length (EZSP: body after the frame id, ZNP: SRSP data) or -1
  int (*cmd)(uint16_t id, const uint8_t *pl, uint8_t n, uint8_t *rsp, size_t max, int timeout_ms);
  // optional: TX power in dBm, network up; updates info.tx_power. ESP_ERR_INVALID_ARG = the radio refused the value.
  esp_err_t (*set_tx_power)(int8_t dbm);
  // optional: read AND clear the chip counters, add them to *acc (fields the chip does not have are left alone)
  esp_err_t (*read_counters)(zb_radio_counters_t *acc);
  // optional: negotiated protocol version (EZSP), 0 = unknown; zb_lend_begin() hands it to the borrower
  uint8_t (*proto_ver)(void);
} zb_adapter_ops_t;
extern const zb_adapter_ops_t zb_adapter_zstack;
extern const zb_adapter_ops_t zb_adapter_ezsp;
extern const zb_adapter_ops_t zb_adapter_zboss;

typedef enum { ZB_EVT_NET_UP, ZB_EVT_NET_DOWN, ZB_EVT_DEV_ANNCE, ZB_EVT_DEV_LEAVE, ZB_EVT_APS_RX, ZB_EVT_ZDO_RX,
               ZB_EVT_TX_STATUS, ZB_EVT_PERMIT, ZB_EVT_ADAPTER_ERR, ZB_EVT_CMD } zb_evt_type_t;
typedef struct { zb_evt_type_t type; uint64_t ieee; uint16_t nwk; uint8_t src_ep, dst_ep, lqi, tsn, status;
                 uint16_t cluster, profile; uint16_t len; uint8_t *data; } zb_evt_t; // data: PSRAM, freed by core
esp_err_t zb_core_post(const zb_evt_t *e); // copy; never blocks > 50 ms

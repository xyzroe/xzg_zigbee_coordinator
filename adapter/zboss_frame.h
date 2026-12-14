#pragma once
// ZBOSS NCP Serial Protocol v1.5 (DSR) framing + payload helpers. Pure C, no ESP-IDF: host-testable.
// Low level (LL) frame: DE AD | len16 (LE, bytes after the signature) | type 0x06 | flags | crc8(len,type,flags)
//                       [ | crc16 (LE, of the body) | body ]
// flags: bit0 ACK, bit1 retransmit, bits2-3 packet seq, bits4-5 ack seq, bit6 first, bit7 last fragment.
// Body (high level): version 0 | type (0 request, 1 response, 2 indication) | command id16 (LE)
//                    | tsn (requests/responses only) | [status category | status] (responses) | data
// Mechanism ported from homed-service-zigbee zboss.cpp (GPL-3); layouts checked against tostmann/esp-coordinator.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ZBS_SIG0 0xDE
#define ZBS_SIG1 0xAD
#define ZBS_LL_HDR 7            // signature + len + type + flags + crc8
#define ZBS_API_HL 0x06
#define ZBS_FLAG_ACK 0x01
#define ZBS_FLAG_RETRANSMIT 0x02
#define ZBS_FLAG_FIRST 0x40
#define ZBS_FLAG_LAST 0x80
#define ZBS_MAX_FRAME 1024      // a whole LL frame; bigger ones are dropped (NCP sends up to ~1.5 KB only for 64-entry tables)
#define ZBS_MAX_DATA 200        // our requests: APS payload limit

#define ZBS_TYPE_REQUEST 0
#define ZBS_TYPE_RESPONSE 1
#define ZBS_TYPE_INDICATION 2

// commands (homed zboss.h, protocol v1.5)
#define ZBS_GET_MODULE_VERSION 0x0001
#define ZBS_NCP_RESET 0x0002
#define ZBS_GET_ZIGBEE_ROLE 0x0004
#define ZBS_SET_ZIGBEE_ROLE 0x0005
#define ZBS_GET_ZIGBEE_CHANNEL_MASK 0x0006
#define ZBS_SET_ZIGBEE_CHANNEL_MASK 0x0007
#define ZBS_GET_ZIGBEE_CHANNEL 0x0008
#define ZBS_GET_PAN_ID 0x0009
#define ZBS_SET_PAN_ID 0x000a
#define ZBS_GET_LOCAL_IEEE_ADDR 0x000b
#define ZBS_SET_TX_POWER 0x0011
#define ZBS_SET_RX_ON_WHEN_IDLE 0x0013
#define ZBS_GET_JOINED 0x0014
#define ZBS_SET_ED_TIMEOUT 0x0017
#define ZBS_SET_NWK_KEY 0x001b
#define ZBS_GET_NWK_KEYS 0x001e
#define ZBS_GET_EXTENDED_PAN_ID 0x0023
#define ZBS_NCP_RESET_IND 0x002b
#define ZBS_SET_TC_POLICY 0x0032
#define ZBS_SET_MAX_CHILDREN 0x0034
#define ZBS_AF_SET_SIMPLE_DESC 0x0101
#define ZBS_ZDO_NWK_ADDR_REQ 0x0201
#define ZBS_ZDO_IEEE_ADDR_REQ 0x0202
#define ZBS_ZDO_NODE_DESC_REQ 0x0204
#define ZBS_ZDO_SIMPLE_DESC_REQ 0x0205
#define ZBS_ZDO_ACTIVE_EP_REQ 0x0206
#define ZBS_ZDO_BIND_REQ 0x0208
#define ZBS_ZDO_UNBIND_REQ 0x0209
#define ZBS_ZDO_MGMT_LEAVE_REQ 0x020a
#define ZBS_ZDO_PERMIT_JOINING_REQ 0x020b
#define ZBS_ZDO_DEV_ANNCE_IND 0x020c
#define ZBS_ZDO_MGMT_BIND_REQ 0x020f
#define ZBS_ZDO_MGMT_LQI_REQ 0x0210
#define ZBS_ZDO_SET_NODE_DESC_MANUF_CODE 0x0216
#define ZBS_APSDE_DATA_REQ 0x0301
#define ZBS_APSDE_DATA_IND 0x0306
#define ZBS_NWK_FORMATION 0x0401
#define ZBS_NWK_LEAVE_IND 0x040b
#define ZBS_NWK_START_WITHOUT_FORMATION 0x041d

uint8_t zbs_crc8(const uint8_t *d, size_t n);   // LL header (len, type, flags)
uint16_t zbs_crc16(const uint8_t *d, size_t n); // body (CRC-16/KERMIT table)

// LL frame with a high-level request: returns the wire length or 0 if `out` is too small.
size_t zbs_build_request(uint8_t seq, bool retransmit, uint16_t cmd, uint8_t tsn, const uint8_t *data, size_t len,
                         uint8_t *out, size_t max);
// LL ACK for a received packet sequence (7 bytes).
size_t zbs_build_ack(uint8_t ack_seq, uint8_t *out);

// one received LL frame (body without the crc16; empty for ACKs)
typedef struct {
    uint8_t flags;
    uint16_t len;
    const uint8_t *body;
} zbs_ll_t;

typedef struct {
    uint8_t buf[ZBS_MAX_FRAME];
    size_t n;
    uint32_t hdr_crc_err, crc_err, oversize, junk, esp_rom; // esp_rom: "ESP-ROM" boot banner seen in junk (NCP rebooted)
    uint8_t rom_match;                                       // matcher state for the banner across chunks
} zbs_parser_t;

void zbs_parser_reset(zbs_parser_t *p);
// Feed raw bytes; calls cb for each complete, CRC-valid frame. Resyncs on garbage / partial frames.
void zbs_parser_feed(zbs_parser_t *p, const uint8_t *d, size_t n, void (*cb)(const zbs_ll_t *f, void *arg), void *arg);

// high-level split of a body
typedef struct {
    uint8_t type;
    uint16_t cmd;
    uint8_t tsn;        // requests/responses; 0 for indications
    uint8_t category;   // responses
    uint8_t status;     // responses
    const uint8_t *data; // after tsn+status (responses) / after the id (indications)
    uint16_t len;
} zbs_hl_t;
bool zbs_hl_parse(const uint8_t *body, uint16_t len, zbs_hl_t *out);

// ZDO request of the core (standard ZDP payload without the TSN) -> ZBOSS command + arguments.
// Returns the argument length, 0 if the cluster has no ZBOSS command (homed zdoRequest/bindRequest/leaveRequest).
size_t zbs_zdo_request(uint16_t dst, uint16_t cluster, const uint8_t *d, uint16_t len, uint16_t *cmd, uint8_t *out,
                       size_t max);
// ZBOSS ZDO response (status + data) -> standard ZDP response payload (after the TSN) and response cluster.
// nwk: address the request went to (the NCP drops it from some answers). Returns the length (0 = not a ZDO answer).
size_t zbs_zdo_response(uint16_t cmd, uint8_t status, const uint8_t *d, uint16_t len, uint16_t nwk, uint16_t *cluster,
                        uint8_t *out, size_t max);

// APSDE-DATA.request arguments (homed zbossDataRequestStruct): returns the length or 0.
// mode: 1 group, 2 nwk short (unicast + broadcast 0xFFFx); options: 0x04 APS ACK.
size_t zbs_aps_request(uint16_t dst, uint8_t mode, uint16_t profile, uint16_t cluster, uint8_t dst_ep, uint8_t src_ep,
                       uint8_t radius, uint8_t options, const uint8_t *data, uint16_t len, uint8_t *out, size_t max);

// APSDE-DATA.indication (24-byte header + payload)
typedef struct {
    uint8_t fc, dst_ep, src_ep, lqi;
    int8_t rssi;
    uint16_t src, dst, group, cluster, profile;
    const uint8_t *msg;
    uint16_t len;
} zbs_data_ind_t;
bool zbs_parse_data_ind(const uint8_t *d, uint16_t n, zbs_data_ind_t *out);

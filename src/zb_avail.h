// Device availability, same mechanism as homed-service-zigbee:
//  controller.cpp updateAvailability: offline when silent > options.availability s (default 600 mains / 86400 battery);
//  zigbee.cpp pingDevices: every PING_DEVICES_INTERVAL (300 s) mains devices silent >= 300 s get Read Basic 0x0000.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#define ZB_AVAIL_PING_MS (300u * 1000u)
#define ZB_AVAIL_MAINS_S 600u
#define ZB_AVAIL_BATT_S 86400u
// timeout in ms: option "availability" (homed name) or legacy "availTimeout", else default by power source
uint32_t zb_avail_timeout_ms(const cJSON *options, bool rx_on_idle);
// true = device is silent longer than the timeout
bool zb_avail_expired(uint32_t now, uint32_t seen, uint32_t timeout_ms);
// homed polls (device.cpp setupEndpoint/pollAttributes): option "pollInterval" (s, fractions allowed),
// "pollInterval_<ep>" for multi-endpoint descriptions; device options win over the description; 0 = no periodic poll
struct zb_desc;
uint32_t zb_poll_interval_ms(const cJSON *dev_opt, const struct zb_desc *desc, uint8_t ep);
// true = the endpoint polls are due (interval set and elapsed since the last poll)
bool zb_poll_due(uint32_t now, uint32_t last, uint32_t interval_ms);
// true = ping this device in the current ping round (mains, active, silent >= ping interval)
bool zb_avail_need_ping(uint32_t now, uint32_t seen, bool rx_on_idle, bool active, bool removed);

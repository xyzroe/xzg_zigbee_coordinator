#pragma once
// Power source: the raw Basic 0x0000 attr 0x0007 byte is stored as-is (bit7 = secondary battery backup).
// ZCL 0x00 unknown, 0x01 mains single phase, 0x02 mains 3 phase, 0x03 battery, 0x04 DC source,
// 0x05 emergency mains constantly powered, 0x06 emergency mains and transfer switch.
// homed (device.h batteryPowered) treats only 0x01/0x04 as not battery; 0x02/0x05/0x06 are mains as well (ZCL), so we
// count them as mains (deviation from homed, on purpose). 0x00 (not read) and values > 0x06 count as battery, as homed.
// No fallback by logical type, node descriptor or announce capability (homed does not use them).
#include <stdint.h>
#include <stdbool.h>
#define ZB_PS_UNKNOWN 0x00
#define ZB_PS_MAINS 0x01
#define ZB_PS_BATTERY 0x03
#define ZB_PS_DC 0x04
#define ZB_PS_BACKUP 0x80
static inline bool zb_ps_dc(uint8_t ps) { return (ps & 0x7F) == ZB_PS_DC; }
static inline bool zb_ps_mains(uint8_t ps) { ps &= 0x7F; return ps == 0x01 || ps == 0x02 || ps == 0x05 || ps == 0x06; }
static inline bool zb_ps_battery(uint8_t ps) { return !zb_ps_mains(ps) && !zb_ps_dc(ps); }
// API value "power": "unknown" while nothing was learned (0x00), else "mains", "dc" or "battery" (a DC source used to be
// shown as "mains", which hid what the device reports). "batteryBackup" in the API = bit7.
static inline const char *zb_ps_name(uint8_t ps) { return !ps ? "unknown" : zb_ps_dc(ps) ? "dc" : zb_ps_mains(ps) ? "mains" : "battery"; }

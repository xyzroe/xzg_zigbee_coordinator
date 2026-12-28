// Firmware type + version of radios that are not a coordinator NCP (CONFIG_XZG_ZIGBEE_RADIO):
//   OpenThread RCP (Spinel over HDLC-lite), Silabs multipan (CPC), Silabs / TI Zigbee router (no host protocol:
//   bootloader version only), plus the EFR32 series from strings (board / mfg tokens, board radio field).
// Read-only probes: no flash writes, no NVM changes. The caller owns the UART and sets its baud.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "zb_radio.h"
#include "zb_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    zb_fw_type_t type;
    int baud;        // baud the answer came at, 0 = none
    char ver[64];    // "OPENTHREAD/2.4.5..." (Spinel NCP_VERSION) / "CPC 4.3.1" / "" unknown
    char chip[24];   // when the protocol tells it ("EFR32" ...), "" otherwise
} zb_radio_fw_t;

// Spinel: PROP_VALUE_GET NCP_VERSION (+ PROTOCOL_VERSION) at the current baud. false = no Spinel answer.
bool zb_radio_spinel_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms);
// Silabs CPC (multipan RCP): system endpoint reset / version. false = no CPC answer.
bool zb_radio_cpc_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms);
// Silabs Zigbee router CLI: "version" -> "stack ver. [x.y.z ...]". false = no CLI answer.
bool zb_radio_cli_probe(const zb_radio_io_t *io, zb_radio_fw_t *out, int timeout_ms);
// Tries Spinel, CPC and the router CLI over the bauds in `bauds` (0-terminated; NULL = 460800, 115200) via io->set_baud.
// Leaves the UART at the baud that answered (or the last tried). false = nothing answered.
bool zb_radio_fw_probe(const zb_radio_io_t *io, const int *bauds, zb_radio_fw_t *out);

// EFR32 series from free text (board radio field, MFG board / string tokens, file names):
// "EFR32MG21" / "EFR32MG24" / NULL unknown. Same mapping as XZG-MT (SM-011, ZBDongle-E, ZB-GW04 -> MG21;
// ZBDongle-M, Dongle-PMG24, SLZB-07MG24 -> MG24).
const char *zb_radio_efr32_series(const char *text);
// GBL flash base for a series: MG21 0x00000000, MG24 0x08000000; UINT32_MAX unknown.
uint32_t zb_radio_efr32_flash_base(const char *series);

// EZSP launchStandaloneBootloader (0x008F): the NCP reboots into the Gecko bootloader. UART stays at the app
// baud on return; the caller switches to 115200 for the bootloader. false = command not accepted.
bool zb_radio_ezsp_launch_bootloader(const zb_radio_io_t *io);

#ifdef __cplusplus
}
#endif

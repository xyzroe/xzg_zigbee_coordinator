// Radio firmware flashing (CONFIG_XZG_ZIGBEE_RADIO_FLASH): streaming file checks + writers for
//   - TI ROM BSL      (CC2538 / CC26x2 / CC13x2 / CC2674), Intel HEX, CCFG backdoor check (BL pin, default DIO15)
//   - Silabs Gecko BL (EFR32 Series 2), GBL over XMODEM-CRC at 115200
//   - Espressif ROM   (ESP32-H2 / C6), .bin through SLIP FLASH_BEGIN/DATA/END + SPI_FLASH_MD5
// Same rules as zb_radio.h: no ESP-IDF types, UART + lines through zb_radio_io_t, host-testable.
// One job = zb_flash_begin -> zb_flash_feed (file bytes in order, any chunk size) ... -> zb_flash_end.
// The whole file is never held in RAM: state <= ~3 KB, allocated in begin, freed in end.
// dry_run = check only (no UART traffic): TI uses it as pass 1 (CCFG is at the end of the file, nothing may be
// erased before it is known to be good); pass 2 must give the same crc32 or the job is aborted before CCFG.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "zb_radio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ZB_FW_KIND_UNKNOWN = 0,
    ZB_FW_KIND_TI_HEX,  // Intel HEX for the TI ROM BSL
    ZB_FW_KIND_SL_GBL,  // Silabs GBL (Gecko bootloader upload)
    ZB_FW_KIND_ESP_BIN, // Espressif image (merged at 0x0, or app at app_offset)
} zb_fw_kind_t;

// Firmware type of a running radio or of a file (what the UI calls "coordinator / router / thread ...").
typedef enum {
    ZB_FW_TYPE_UNKNOWN = 0,
    ZB_FW_TYPE_COORDINATOR, // Z-Stack ZNP / EZSP NCP / ZBOSS NCP
    ZB_FW_TYPE_ROUTER,
    ZB_FW_TYPE_THREAD,      // OpenThread RCP (Spinel)
    ZB_FW_TYPE_MULTIPAN,    // Silabs CPC (RCP multiprotocol)
    ZB_FW_TYPE_BOOTLOADER,  // only the bootloader answers (no application)
} zb_fw_type_t;
const char *zb_fw_type_name(zb_fw_type_t t); // "unknown" "coordinator" "router" "thread" "multipan" "bootloader"
const char *zb_fw_kind_name(zb_fw_kind_t k); // "unknown" "hex" "gbl" "bin"
// From the first bytes of a file (>= 16): ':' = HEX, GBL header tag, 0xE9 = ESP image. UNKNOWN otherwise.
zb_fw_kind_t zb_fw_kind_sniff(const uint8_t *d, size_t n);

typedef enum {
    ZB_FLASH_IDLE = 0,
    ZB_FLASH_CHECK,   // dry run / header parsing
    ZB_FLASH_ENTER,   // bootloader entry
    ZB_FLASH_ERASE,
    ZB_FLASH_WRITE,
    ZB_FLASH_VERIFY,
    ZB_FLASH_DONE,
    ZB_FLASH_ERROR,
} zb_flash_phase_t;
const char *zb_flash_phase_name(zb_flash_phase_t p); // "idle" "check" "enter" "erase" "write" "verify" "done" "error"

// What the file says about itself; filled while streaming (complete after zb_flash_end).
typedef struct {
    zb_fw_kind_t kind;
    char family[24];     // TI: "CC26X2-352K" "CC26X2-704K" "CC2674-1M" "CC2538"; SL: "EFR32S2@0x0" / "EFR32S2@0x08000000"; ESP: "ESP32-H2"
    uint32_t lo, hi;     // lowest / highest+1 written flash address
    uint32_t size;       // file bytes fed
    uint32_t crc32;      // CRC-32 (IEEE) over the file bytes fed
    // TI CCFG (bl_pin -1 = no CCFG in the file)
    int8_t bl_pin;       // BL_CONFIG backdoor DIO
    int8_t bl_level;     // 0 active low, 1 active high
    bool bl_enabled;     // BOOTLOADER_ENABLE == 0xC5 && BL_ENABLE == 0xC5
    // Silabs
    bool sl_signed, sl_encrypted, sl_has_bootloader;
    uint32_t sl_app_type; // GBL application properties type bits, 0 unknown
    // ESP
    uint16_t esp_chip_id; // image header chip id (0x10 = ESP32-H2)
    bool esp_merged;      // second-stage bootloader at offset 0
    char err[64];         // "" = acceptable; otherwise the reason (shown to the user)
    char warn[64];        // non-fatal remark ("type changes", "unknown board") 
} zb_fw_check_t;

typedef struct {
    const zb_radio_io_t *io; // NULL allowed only with dry_run
    zb_fw_kind_t kind;       // UNKNOWN = sniff from the first bytes
    bool dry_run;            // check only, no UART traffic
    bool force;              // accept a chip/family mismatch (never a disabled TI bootloader / wrong BL pin)
    const char *chip;        // identified chip ("CC2652P7", "EFR32MG21", "ESP32-H2"); NULL/"" = unknown
    uint32_t total;          // file size if known (progress), 0 unknown
    int8_t bl_pin;           // TI: required CCFG backdoor pin, -1 = default 15
    int8_t bl_level;         // TI: required level, -1 = do not check
    int app_baud;            // baud of the running application (Gecko entry via EZSP), 0 = unknown
    uint32_t app_offset;     // ESP: flash offset of a non-merged app image (0 = 0x10000)
    uint32_t expect_crc32;   // != 0: must match the crc32 of this pass (TI pass 2), checked before CCFG is written
    void (*progress)(void *ctx, zb_flash_phase_t ph, uint32_t done, uint32_t total);
    void *ctx;
} zb_flash_cfg_t;

typedef struct zb_flash zb_flash_t; // opaque job

// Starts a job. Not dry_run: stops nothing on its own (the caller owns the UART), enters the bootloader lazily
// on the first fed bytes that pass the header check. NULL: out of memory or bad cfg (chk->err says why).
zb_flash_t *zb_flash_begin(const zb_flash_cfg_t *cfg, zb_fw_check_t *chk);
// 0 = ok, < 0 = stop (chk->err set; call zb_flash_end(j, true) afterwards).
int zb_flash_feed(zb_flash_t *j, const uint8_t *d, size_t n);
// Finishes (verify + run the new application) or aborts (abort = true: stop writing, leave the radio in the
// bootloader if it was entered, recoverable by flashing again). Frees j. 0 = success.
int zb_flash_end(zb_flash_t *j, bool abort);

#ifdef __cplusplus
}
#endif

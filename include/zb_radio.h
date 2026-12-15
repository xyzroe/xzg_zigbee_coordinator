// Radio helpers ("mini part", CONFIG_XZG_ZIGBEE_RADIO): what is on the other end of a Zigbee UART and how to
// reset it / enter its bootloader. No coordinator, no tasks, no allocation: synchronous calls on a UART the caller
// owns, through the callbacks in zb_radio_io_t. Built without the full coordinator (normal partition table).
//   - control-line sequences per radio type (reset, bootloader entry / exit, TI router rejoin)
//   - Z-Stack ZNP: SYS_PING, SYS_VERSION, UTIL_GET_DEVICE_INFO (IEEE)
//   - Silabs EZSP over ASH: version, build, EUI64, MFG tokens, Gecko bootloader version, chip family; bootloader menu
//   - ZBOSS NCP: module version, IEEE
//   - TI ROM bootloader: chip model + factory IEEE (enters the BSL, always leaves it again)
//   - autodetect of protocol / baud / BSL polarity on a raw UART
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "zb_radio_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ZB_RADIO_ANY = 0, // autodetect: try every protocol
    ZB_RADIO_ZSTACK,  // TI Z-Stack ZNP (MT)
    ZB_RADIO_EZSP,    // Silabs EmberZNet NCP (ASH)
    ZB_RADIO_ZBOSS,   // ZBOSS NCP (Nordic / Espressif)
    ZB_RADIO_PROTO_MAX
} zb_radio_proto_t;

typedef enum {
    ZB_RADIO_SEQ_RESET = 0,
    ZB_RADIO_SEQ_BSL,    // enter the bootloader (TI ROM BSL / Gecko bootloader / serial DFU)
    ZB_RADIO_SEQ_RUN,    // leave the bootloader: BSL released + reset
    ZB_RADIO_SEQ_REJOIN, // TI router rejoin pulse on the BSL line
    ZB_RADIO_SEQ_MAX
} zb_radio_seq_t;

typedef enum { ZB_RADIO_LINE_RST = 0, ZB_RADIO_LINE_BSL = 1 } zb_radio_line_t;

// Line states passed to zb_radio_io_t.line: the HOST maps them to pad levels (active level / polarity is its business).
#define ZB_RADIO_IDLE 0     // inactive level, driven
#define ZB_RADIO_ASSERT 1   // active level, driven
#define ZB_RADIO_RELEASE -1 // not driven (input), end of a session

typedef struct {
    uint8_t line;     // zb_radio_line_t
    uint8_t asserted; // 1 = active level
    uint16_t ms;      // wait after the step
} zb_radio_step_t;

// The host side. read/write are mandatory; line / set_baud / delay_ms are optional (NULL = not available).
typedef struct {
    int (*write)(void *ctx, const uint8_t *d, size_t n);            // < 0 error
    int (*read)(void *ctx, uint8_t *d, size_t max, int timeout_ms); // bytes read, 0 timeout, < 0 error
    bool (*line)(void *ctx, zb_radio_line_t line, int state);       // ZB_RADIO_*; false = line not wired
    bool (*set_baud)(void *ctx, int baud);                          // re-open the UART at baud (autodetect)
    void (*delay_ms)(void *ctx, int ms);                            // NULL: vTaskDelay / usleep
    void (*log)(void *ctx, const char *msg);                        // optional trace (sequences, probe results)
    void *ctx;
} zb_radio_io_t;

// ---- control-line sequences (the one table for every button / probe / flasher) ----
// Steps of a sequence for a radio type; NULL + *n = 0 when there is none (ANY has none).
const zb_radio_step_t *zb_radio_seq(zb_radio_proto_t p, zb_radio_seq_t s, int *n);
// Bit mask of the lines a sequence touches (1 << ZB_RADIO_LINE_*); 0 = no such sequence.
unsigned zb_radio_seq_lines(zb_radio_proto_t p, zb_radio_seq_t s);
// Runs a sequence through io->line. false: no sequence, no line callback or a line reported "not wired".
bool zb_radio_seq_run(const zb_radio_io_t *io, zb_radio_proto_t p, zb_radio_seq_t s);
const char *zb_radio_seq_name(zb_radio_seq_t s); // "reset" "bsl" "run" "rejoin"
const char *zb_radio_proto_name(zb_radio_proto_t p); // "any" "zstack" "ezsp" "zboss"

// ---- Z-Stack ZNP (application running) ----
int zb_radio_znp_request(const zb_radio_io_t *io, uint8_t cmd0, uint8_t cmd1, const uint8_t *pl, uint8_t pn,
                         uint8_t *rsp, size_t max, int timeout_ms); // SRSP payload length, -1 timeout
bool zb_radio_znp_ping(const zb_radio_io_t *io, uint16_t *cap);
bool zb_radio_znp_version(const zb_radio_io_t *io, znp_version_t *v);
bool zb_radio_znp_ieee(const zb_radio_io_t *io, uint8_t ieee[8], uint8_t *dev_state); // UTIL_GET_DEVICE_INFO, LE

// ---- Silabs EZSP (application running) ----
typedef struct {
    uint8_t proto;      // EZSP protocol version
    uint8_t stack_type;
    uint16_t stack_ver; // BCD nibbles a.b.c.d
    int build;          // VERSION_INFO build, -1 unknown
    uint8_t eui64[8];   // LE, all zero = unknown
    char board[33];     // MFG_BOARD_NAME token, "" unknown
    char mfg[33];       // MFG_STRING token
    bool have_bl;       // getStandaloneBootloaderVersionPlatMicroPhy answered
    uint16_t bl_ver;    // Gecko bootloader version word (0xFFFF none)
    uint8_t plat, micro, phy;
    char chip[24];      // "EFR32MG24", "" unknown
} zb_radio_ezsp_info_t;
bool zb_radio_ezsp_ping(const zb_radio_io_t *io, int wait_ms); // ASH RST -> RSTACK
bool zb_radio_ezsp_probe(const zb_radio_io_t *io, zb_radio_ezsp_info_t *out);
// Gecko bootloader menu (sends CR, parses "Gecko Bootloader vX.Y.Z"). UART at 115200.
bool zb_radio_gecko_menu(const zb_radio_io_t *io, char *ver, size_t vsize);

// ---- ZBOSS NCP (application running) ----
typedef struct {
    uint8_t fw[4], stack[4]; // as sent (LE: fw[3] is the major)
    uint32_t protocol;
    uint8_t ieee[8];         // LE, all zero = unknown
} zb_radio_zboss_info_t;
bool zb_radio_zboss_probe(const zb_radio_io_t *io, zb_radio_zboss_info_t *out, int timeout_ms);

// ---- TI ROM bootloader: chip model + factory IEEE. Runs ZSTACK "bsl", identifies, ALWAYS runs "run" afterwards.
// Disruptive (radio reboots, ~2 s). ieee LE (all zero = unknown). false: no lines or the BSL did not answer.
bool zb_radio_ti_identify(const zb_radio_io_t *io, char *model, size_t msize, uint8_t ieee[8]);

// ---- Espressif ROM loader (ZBOSS NCP on ESP32-H2/C6): chip model. Runs ZBOSS "bsl", switches the host UART to 115200
// (ROM loader), SLIP SYNC + GET_SECURITY_INFO (chip id), restores run_baud (if > 0) and ALWAYS runs "run" afterwards.
// Disruptive (radio reboots). false: no lines or the ROM did not answer.
#define ZB_RADIO_ZBOSS_BAUD 460800 // usual ZBOSS NCP baud
bool zb_radio_esp_identify(const zb_radio_io_t *io, char *model, size_t msize, int run_baud);
const char *zb_radio_esp_chip_name(uint32_t chip_id); // esptool IMAGE_CHIP_ID: 16 -> "ESP32-H2", NULL unknown

// ---- one call per radio type: firmware string, IEEE, chip (what the UI shows) ----
typedef struct {
    zb_radio_proto_t proto;
    char fw[64];    // "Z-Stack 3.x.0 20240710", "EmberZNet 7.4.1.0 build 0 (EZSP v13)", "ZBOSS 1.0.1.0/..."
    char chip[40];  // "CC2652P2" / "EFR32MG24" / "" (ZNP: only with bsl_ok, see zb_radio_probe)
    char bl[16];    // Gecko bootloader version, ""
    uint8_t ieee[8];// LE, all zero = unknown
    znp_version_t znp;
    zb_radio_ezsp_info_t ezsp;
    zb_radio_zboss_info_t zboss;
} zb_radio_info_t;
// Queries the running application of radio type p (not ANY). ti_bsl: also read the chip model through the ROM
// bootloader (disruptive, needs io->line): ZSTACK = TI BSL, ZBOSS = Espressif ROM (NCP baud ZB_RADIO_ZBOSS_BAUD). false = no answer.
bool zb_radio_probe(const zb_radio_io_t *io, zb_radio_proto_t p, bool ti_bsl, zb_radio_info_t *out);
// "aa:bb:..": IEEE LE bytes -> text MSB first ("" when all zero). size >= 24.
void zb_radio_ieee_str(const uint8_t ieee[8], char *out, size_t size);

// ---- autodetect on a raw UART (before the bridges start). Needs io->set_baud; io->line optional.
//   1. lines idle, scan (protocol x baud: pref_baud first, then 115200 460800 921600 230400 57600);
//   2. nothing and may_reset: one reset pulse, scan again;
//   3. Gecko bootloader seen: reset with BSL asserted vs idle - an application answering then means the board's BSL
//      polarity is inverted (bsl_inverted); nothing -> bootloader only (no application image);
//   4. still nothing (not ZSTACK): bootloader entry, look for the Gecko menu at 115200.
// The lines are released at the end.
typedef struct {
    zb_radio_proto_t want; // ANY = every protocol
    int pref_baud;         // 0 = none
    bool may_reset;        // reset / bootloader entry allowed (lines verified to belong to this radio)
} zb_radio_detect_cfg_t;
typedef struct {
    zb_radio_proto_t proto; // ANY = nothing answered
    int baud;               // 0 unknown
    bool bsl_inverted;      // the BSL line works with the opposite of the configured polarity
    bool boot_only;         // only the Gecko bootloader menu answered
    bool boot_seen;
    char bl_ver[16];
} zb_radio_detect_t;
void zb_radio_detect(const zb_radio_io_t *io, const zb_radio_detect_cfg_t *c, zb_radio_detect_t *out);

#ifdef __cplusplus
}
#endif

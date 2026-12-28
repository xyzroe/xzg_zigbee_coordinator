<div align="center">

# xzg_radio_component

**Zigbee / Thread radio component for ESP-IDF: tells what radio chip and firmware sit on a UART, flashes new radio firmware (TI, Silicon Labs, Espressif), and optionally runs a full local Zigbee coordinator on the ESP32.**

<a href="https://github.com/xyzroe/xzg_radio_component/releases"><img src="https://img.shields.io/github/v/release/xyzroe/xzg_radio_component" alt="GitHub version"></img></a>
<a href="https://github.com/xyzroe/xzg_radio_component/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/xyzroe/xzg_radio_component/ci.yml?label=ci" alt="CI"></img></a>
<a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-orange" alt="License"></img></a>
<a href="https://github.com/espressif/esp-idf"><img src="https://img.shields.io/badge/ESP--IDF-%E2%89%A5%206.1-red" alt="ESP-IDF"></img></a>
<a href="#-supported-hardware"><img src="https://img.shields.io/badge/targets-ESP32%20%7C%20ESP32--S3-blue" alt="Targets"></img></a>
<a href="https://github.com/xyzroe/xzg_radio_component/issues"><img src="https://img.shields.io/github/issues/xyzroe/xzg_radio_component" alt="GitHub Issues"></img></a>

</div>

## 📖 About

`xzg_radio_component` (formerly `xzg_zigbee_coordinator`; the old GitHub URLs redirect here) has two layers:

- **Radio tools** (`CONFIG_XZG_ZIGBEE_RADIO`, about 24 KB of flash): detect the chip and the running firmware on a UART
  (Z-Stack, EmberZNet EZSP, ZBOSS, OpenThread RCP, Silabs multipan, router images, bootloaders), drive the reset /
  bootloader lines, and **flash new radio firmware** (TI ROM BSL `.hex`, Silabs Gecko bootloader `.gbl`, Espressif ROM `.bin`).
  No coordinator, no MQTT; fits a normal partition table.
- **Local Zigbee coordinator** (`CONFIG_XZG_ZIGBEE`, selects the radio tools): the radio (a CC26x2 / CC1352 running Z-Stack 3.x.0,
  a Silicon Labs EmberZNet NCP speaking EZSP over ASH, or a DSR ZBOSS NCP speaking the ZBOSS NCP Serial Protocol v1.5) is attached
  over a UART or a TCP socket; the component drives it, keeps the device database, interviews devices, translates ZCL into
  homed-style properties/actions and publishes them over MQTT with Home Assistant and HOMEd discovery. A small REST API lets a web UI
  manage the network.

The name is "radio component", not "RCP": in Zigbee / Thread an RCP is radio-only firmware, while this component mostly works with NCP
firmware (the stack on the radio chip).

It is written from scratch in C and modelled on [u236/homed-service-zigbee](https://github.com/u236/homed-service-zigbee) (GPL-3.0);
names of properties, actions and exposes follow homed. Device descriptions are not compiled in: they are downloaded on demand from a
device library (see [docs/ZIGBEE_LIBRARY.md](docs/ZIGBEE_LIBRARY.md)).

The component has **no dependency on the application**. The application passes a config struct and a few hook tables, see
[Integration API](#-integration-api).

## ⭐ Features

- Radio detection: protocol, baud and BSL polarity autodetect; firmware type and version (coordinator, router, Thread RCP, multipan,
  bootloader only); chip model (TI ROM bootloader, EFR32 series, ESP32-H2 / C6 ROM); IEEE address
- Radio firmware flashing, streamed (the file is never held in RAM, about 3 KB state): TI CC2538 / CC26x2 / CC13x2 / CC2674 over the
  ROM BSL, Silabs EFR32 Series 2 over the Gecko bootloader (XMODEM), ESP32-H2 / C6 over the Espressif ROM loader; file checks
  before anything is erased (chip / flash size / EFR32 flash base, TI CCFG bootloader pin), verify and restart
- Radio drivers: **Z-Stack (MT)**, **EZSP v8+ (ASH)** and **ZBOSS NCP (Serial Protocol v1.5)**, selected at run time
- Transports: **UART** (optionally RTS/CTS) and **TCP** (`tcp://host:port`), with hardware-reset callback
- Network formation, permit join, device interview, rename / remove / re-interview, groups, binding and reporting setup
- ZCL codec and all HOMEd property/action handlers (common, Tuya, LUMI, ptvo, other; parity checked in CI) with homed names
- Device library client with file cache, LRU table and negative cache (library format v2)
- MQTT state / set / cmd / event / availability topics
- Home Assistant MQTT discovery and HOMEd custom device definitions
- REST `/api/zigbee/*` for `esp_http_server`, diagnostics and network map
- IDF-free parts are covered by host tests (no hardware needed)

## 🧩 Supported hardware

| Adapter | Status |
|---|---|
| TI Z-Stack 3.x.0 (CC2652 / CC1352), `ZB_ADP_ZSTACK` | implemented (`adapter/zstack.c`, `mt.c`) |
| Silicon Labs EmberZNet, EZSP v8+ over ASH, `ZB_ADP_EZSP` | implemented (`adapter/ezsp.c`, `ash.c`); checked with EZSP v13 and v19 NCPs |
| DSR ZBOSS NCP, Serial Protocol v1.5, `ZB_ADP_ZBOSS` | implemented (`adapter/zboss.c`, `zboss_frame.c`); checked with an ESP32-H2 running tostmann/esp-coordinator v1.5.83 (UART 460800 8N1, no flow control); ESP32-C6 with the same firmware should behave the same (not tested); other ZBOSS NCPs (e.g. Nordic nRF52) need testing |
| Zigate, ESP Zigbee | enum values reserved, no driver |

| Radio firmware flashing | File | Checked on hardware |
|---|---|---|
| TI CC2538 / CC26x2 / CC13x2 / CC2674, ROM BSL | Intel HEX | CC2652P2 (Z-Stack coordinator and router images, 115200 / 460800) |
| Silicon Labs EFR32 Series 2, Gecko bootloader | GBL | EFR32MG24 (EmberZNet NCP, router, OpenThread RCP, multipan) |
| Espressif ESP32-H2 / C6, ROM loader | merged or app `.bin` | ESP32-H2 (ZBOSS NCP, OpenThread RCP) |

Supported chips: **ESP32-S3** (device records in PSRAM when available) and **ESP32** (internal heap, needs a large app partition,
see the Kconfig help).

## 🚀 Quick start

Use the component as a git dependency in the `idf_component.yml` of your main component (it is not published to the ESP Component Registry):

```yaml
dependencies:
  xyzroe/xzg_radio_component:
    git: https://github.com/xyzroe/xzg_radio_component.git
    version: v0.8.0   # tag, branch or commit
```

Enable the coordinator with `CONFIG_XZG_ZIGBEE=y`, or only the radio tools with `CONFIG_XZG_ZIGBEE_RADIO=y` (the component compiles nothing
otherwise). Kconfig option names and the public API (`zb_*`, `xzg_zigbee_*`) did not change with the rename.

### Radio tools only (no coordinator)

`CONFIG_XZG_ZIGBEE_RADIO=y` (+ `CONFIG_XZG_ZIGBEE_RADIO_FLASH=y`, default) with `CONFIG_XZG_ZIGBEE=n` builds only `radio/` and two
codecs. Everything for detection and flashing is in this build; the host passes its UART and RST/BSL lines as callbacks
(`zb_radio_io_t`), see [examples/radio_only](examples/radio_only).

- `zb_radio.h`: `zb_radio_detect()` (protocol / baud / BSL polarity), `zb_radio_probe()` (firmware version, chip, IEEE),
  TI `zb_radio_ti_identify()`, ESP `zb_radio_esp_identify()`, Gecko `zb_radio_gecko_menu()`, reset / bootloader sequences
  (`zb_radio_seq_run()`).
- `zb_radio_fw.h`: firmware type of non-NCP radios: `zb_radio_fw_probe()` (Spinel / CPC / router CLI), EFR32 series helpers.
- `zb_flash.h`: one job = `zb_flash_begin()` -> `zb_flash_feed()` (file bytes in order, any chunk size) -> `zb_flash_end()`.
  `dry_run` checks a file without UART traffic; TI files are checked in a first pass and written in a second pass with the same
  CRC-32, so a bad CCFG never reaches the chip. `force` accepts an unknown chip, never an image for another chip family or flash
  size or a TI image with a disabled / different bootloader pin. Progress through a callback.

The [XZG firmware](https://github.com/xyzroe/XZG) uses this layer for its UART page (radio card: detect, firmware from the
XZG-MT repository, a link or a file) and `/api/radiofw/*`; a build with `CONFIG_XZG_ZIGBEE=n` keeps all of it (checked on hardware:
EFR32MG24 detection and a Gecko flash from the web UI).

### Full coordinator


```c
#include "xzg_zigbee.h"

xzg_zigbee_config_t cfg = {
    .adapter = ZB_ADP_ZSTACK,   // or ZB_ADP_EZSP, ZB_ADP_ZBOSS (esp-coordinator: .baud = 460800)
    .transport = {.url = "uart", .baud = 115200, .uart_num = 1, .tx_pin = 17, .rx_pin = 18},
    .channel = 11,
    .lib_url = NULL,            // device library base URL; NULL = generic devices only
    .max_devices = 64,
    .fs_root = "/zigbee",       // mounted filesystem for the device DB and library cache (NULL = Kconfig XZG_ZIGBEE_FS_ROOT)
                                 // Device records and groups.json are saved there atomically (fsync + rename), so a power cut
                                 // leaves the old or the new record. Use a partition that is not rewritten by updates.
    .fs_free = my_fs_free,      // optional: its free bytes (esp_littlefs_info() ...), so that it is never filled up
};
ESP_ERROR_CHECK(xzg_zigbee_start(&cfg));
```

A complete minimal project is in [examples/minimal](examples/minimal):

```sh
cd examples/minimal && idf.py set-target esp32s3 && idf.py build
```

## 🏗️ Architecture

```text
 application (Wi-Fi / Ethernet, HTTP server, MQTT client, settings)
      |  xzg_zigbee_start(cfg) + hook tables (zb_http_hooks_t, zb_mqtt_io_t, zb_disc_io_t, ...)
 +----+------------------------------------------------------------------+
 | api/      REST            mqtt/   state, set/cmd, HA + HOMEd discovery |
 | handlers/ + zcl/  properties / actions       library/  device library  |
 | src/ + core/  zb_core task, device DB, interview, ZDO, groups, network |
 | adapter/  Z-Stack MT | EZSP+ASH | ZBOSS   transport/  UART | TCP       |
 +-----------------------------------------------------------------------+
      radio: CC26x2 / CC1352 (Z-Stack), EFR32 (EZSP) or ESP32-H2 / C6 (ZBOSS)
```

Everything above `adapter/` runs in one task (`zb_core`); other tasks only post to its queue. Details and contracts:
[docs/ZIGBEE_INTERFACES.md](docs/ZIGBEE_INTERFACES.md), debugging: [docs/ZIGBEE_DEBUG.md](docs/ZIGBEE_DEBUG.md).

### 📚 Devices database (`ddb` branch) and own devices

The device descriptions come from HOMEd's `homed-service-zigbee` plus the own descriptions in [`custom/`](custom/) and
are **not stored in the firmware**. The workflow `.github/workflows/ddb.yml` (nightly, manual dispatch, push to
`tools/**` / `custom/**` / `handlers/**`) builds them with `tools/dbci.py` (`dbgen.py` + `check_handlers.py`, upstream
pinned in `tools/upstream.env`) and publishes the result as static files to the orphan branch **`ddb`** (devices
database) of this repository (target repo/branch are configurable, see [docs/ZIGBEE_LIBRARY.md](docs/ZIGBEE_LIBRARY.md)).
The branch holds `index.json` -> `m/<manufacturer hash>.json` -> `d/<content hash>.json`, `meta.json`, `coverage.json`,
`report.md`.

The firmware downloads it on demand (setting `libUrl` / `zbLibUrl`, empty = generic devices only) from
`https://raw.githubusercontent.com/xyzroe/xzg_radio_component/ddb` (no trailing slash; the repository must be public) and caches
it. For local work: `sh tools/libserver.sh 8099` builds and serves the library, then `libUrl = http://<host>:8099`.

**Own devices:** a description in the HOMEd format can be added to ddb with a PR to `custom/`, or put on a device as an
**external converter** (`<fs root>/external/*.json`, e.g. `/fs_data/zb/external/`), which wins over ddb and needs no
library URL. Same file for both, checked with `python3 tools/dbgen.py --check <file>`: [docs/CUSTOM_DEVICES.md](docs/CUSTOM_DEVICES.md).

Tools: `dbgen.py` (also `--check` validator and `--c-tables` for `library/zb_homed_tab.c`), `dbci.py`, `check_handlers.py`, `libserver.py` / `libserver.sh` / `dbserve.py` (test server), `logrecv.py`
(+ launchd plist, UDP debug log receiver), `upstream.env` (pin).

## ⚙️ Configuration

| Symbol | Default | Meaning |
|---|---|---|
| `XZG_ZIGBEE` | n | build the component (selects `XZG_ZIGBEE_RADIO`) |
| `XZG_ZIGBEE_RADIO` | n | radio tools only (`zb_radio.h`, `zb_radio_fw.h`), e.g. for a firmware with the normal partition table |
| `XZG_ZIGBEE_RADIO_FLASH` | y | radio firmware flashing (`zb_flash.h`), about 12 KB of code |
| `XZG_ZIGBEE_QUEUE_LEN` | 32 | core event queue length |
| `XZG_ZIGBEE_MAX_DEVICES` | 400 with PSRAM, else 64 | upper bound of the configurable device count |

## 🔌 Integration API

- `xzg_zigbee.h`: `xzg_zigbee_start(const xzg_zigbee_config_t *)` (adapter, transport, channel, library URL, max devices),
  `xzg_zigbee_status_json()`
- `xzg_zigbee_port.h`: host-provided weak hooks (`zb_sse_send` for server-sent events)
- `zb_http.h`: `zb_http_set_hooks()` (access check, config getter) and `zb_http_register(httpd_handle_t)`
- `zb_mqtt.h`, `zb_disc.h`, `disc_homed.h`: MQTT transport, discovery and HOMEd settings are passed in as function tables
  (`zb_mqtt_set_io`, `zb_disc_set_io`, `zb_disc_homed_set_io`, ...), so the component never owns the MQTT client
- `zb_ash_codec.h`: ASH framing and EZSP split primitives (pure C, usable by the host for radio probing)

### Memory

Device records, parsed library descriptions and the library client's tables are allocated in PSRAM when it exists, else in internal
RAM. JSON trees (device state and options, API answers, discovery) come from cJSON, whose allocator is global to the firmware: call
`cJSON_InitHooks()` with a PSRAM-preferring `malloc_fn` as the first thing in `app_main()`, before any other cJSON use. The hooks'
`free_fn` must be `free` (or equivalent): printed strings are released with `free()`.

**Memory footprint:** with PSRAM the internal heap stays nearly flat with the device count (40 devices / 30 models: 131-136 KB
free on an ESP32 or ESP32-S3); without PSRAM about 1.5-2.5 KB internal per device, up to 24 devices (docs/memory.md). The component
needs 142 KB of flash code and 12.5 KB of rodata (radio tools with flashing only: 20 KB code + 3.3 KB rodata + 1 KB DRAM). Tables, what grows per device and
per model: [docs/memory.md](docs/memory.md).

## 🧪 Tests

Host tests need only a C compiler and a cJSON source tree (`managed_components/espressif__cjson` or `CJSON_DIR` / `CJSON`):

```sh
sh host_test/run.sh        # codec, EZSP/ASH, ZBOSS, interview, groups, handlers, HOMEd parity, discovery goldens, library
```

`run_dbci.sh` and `run_libclient.sh` use the tools in `tools/` and need a clone of
[u236/homed-service-zigbee](https://github.com/u236/homed-service-zigbee) (`HOMED_SRC`, default `~/scratch/homed-zigbee-src`)
and of `u236/homed-common` (`HOMED_COMMON`); without the clone they print SKIP.

## 🤝 Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Changes are listed in [CHANGELOG.md](CHANGELOG.md); security issues: [SECURITY.md](SECURITY.md).

## 📄 License

GPL-3.0, see [LICENSE](LICENSE).

## 💖 Support

If you find this project useful and want to support further development, you can sponsor or donate to the author:

<p align="center">
  <a href="https://github.com/sponsors/xyzroe" title="GitHub Sponsors"><img alt="GitHub Sponsors" src="https://img.shields.io/github/sponsors/xyzroe" style="margin:6px;"/></a>
  <a href="https://www.buymeacoffee.com/xyzroe" title="Buy Me a Coffee"><img alt="Buy Me a Coffee" src="https://img.shields.io/badge/Buy%20me%20a%20coffee-%23FFDD00.svg?logo=buy-me-a-coffee&logoColor=black" style="margin:6px;"/></a>
  <a href="https://www.paypal.com/paypalme/xyzroe" title="PayPal Me"><img alt="PayPal" src="https://img.shields.io/badge/PayPal-Donate-blue.svg?logo=paypal" style="margin:6px;"/></a>
  <a href="https://nowpayments.io/donation/xyzroe" title="Crypto donation via NOWPayments"><img alt="NOWPayments" src="https://img.shields.io/badge/Crypto-NOWPayments-purple.svg?logo=bitcoin" style="margin:6px;"/></a>
</p>

## 🤖 Made with AI

This component was designed, written and tested with AI agents running on [OpenClaw](https://github.com/openclaw/openclaw).
Models: Claude Opus 5.5, Claude Sonnet 5.5 (main model and subagent workhorse) and Claude Haiku 5.5 (Anthropic); GLM 5.4 and GLM 5.3 Flash (Z.ai). Maintained by [xyzroe](https://github.com/xyzroe); provided as is, use at your own risk.

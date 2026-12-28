<div align="center">

# xzg_zigbee_coordinator

**Local Zigbee coordinator for ESP-IDF: the Zigbee stack runs on a TI Z-Stack, Silicon Labs EZSP or DSR ZBOSS radio, everything above it runs on the ESP32.**

<a href="https://github.com/xyzroe/xzg_zigbee_coordinator/releases"><img src="https://img.shields.io/github/v/release/xyzroe/xzg_zigbee_coordinator" alt="GitHub version"></img></a>
<a href="https://github.com/xyzroe/xzg_zigbee_coordinator/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/xyzroe/xzg_zigbee_coordinator/ci.yml?label=ci" alt="CI"></img></a>
<a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-orange" alt="License"></img></a>
<a href="https://github.com/espressif/esp-idf"><img src="https://img.shields.io/badge/ESP--IDF-%E2%89%A5%206.1-red" alt="ESP-IDF"></img></a>
<a href="#-supported-hardware"><img src="https://img.shields.io/badge/targets-ESP32%20%7C%20ESP32--S3-blue" alt="Targets"></img></a>
<a href="https://github.com/xyzroe/xzg_zigbee_coordinator/issues"><img src="https://img.shields.io/github/issues/xyzroe/xzg_zigbee_coordinator" alt="GitHub Issues"></img></a>

</div>

## 📖 About

`xzg_zigbee_coordinator` turns an ESP32 / ESP32-S3 into the brain of a Zigbee network. The radio (a CC26x2 / CC1352 running Z-Stack 3.x.0, or a
Silicon Labs EmberZNet NCP speaking EZSP over ASH, or a DSR ZBOSS NCP speaking the ZBOSS NCP Serial Protocol v1.5) is attached over a UART or a TCP socket (serial-to-network bridge); the component
drives it, keeps the device database, interviews devices, translates ZCL into homed-style properties/actions and publishes them over
MQTT with Home Assistant and HOMEd discovery. A small REST API lets a web UI manage the network.

It is written from scratch in C and modelled on [u236/homed-service-zigbee](https://github.com/u236/homed-service-zigbee) (GPL-3.0);
names of properties, actions and exposes follow homed. Device descriptions are not compiled in: they are downloaded on demand from a
device library (see [docs/ZIGBEE_LIBRARY.md](docs/ZIGBEE_LIBRARY.md)).

The component has **no dependency on the application**. The application passes a config struct and a few hook tables, see
[Integration API](#-integration-api).

## ⭐ Features

- Radio drivers: **Z-Stack (MT)**, **EZSP v8+ (ASH)** and **ZBOSS NCP (Serial Protocol v1.5)**, selected at run time
- Transports: **UART** (optionally RTS/CTS) and **TCP** (`tcp://host:port`), with hardware-reset callback
- Network formation, permit join, device interview, rename / remove / re-interview, groups, binding and reporting setup
- ZCL codec and all HOMEd property/action handlers (common, Tuya, LUMI, ptvo, other; parity checked in CI) with homed names
- Device library client with file cache, LRU table and negative cache (library format v2)
- MQTT state / set / cmd / event / availability topics
- Home Assistant MQTT discovery and HOMEd custom device definitions
- REST `/api/zigbee/*` for `esp_http_server`, diagnostics and network map
- IDF-free parts are covered by host tests (no hardware needed)
- Radio chip detection and radio firmware flashing come from [xzg_radio_component](https://github.com/xyzroe/xzg_radio_component)
  (a dependency of this component); `zb_core_pause()` frees the radio UART for it

## 🧩 Supported hardware

| Adapter | Status |
|---|---|
| TI Z-Stack 3.x.0 (CC2652 / CC1352), `ZB_ADP_ZSTACK` | implemented (`adapter/zstack.c`, MT codec `mt.c` from xzg_radio_component) |
| Silicon Labs EmberZNet, EZSP v8+ over ASH, `ZB_ADP_EZSP` | implemented (`adapter/ezsp.c`, `ash.c`); checked with EZSP v13 and v19 NCPs |
| DSR ZBOSS NCP, Serial Protocol v1.5, `ZB_ADP_ZBOSS` | implemented (`adapter/zboss.c`, frame codec `zboss_frame.c` from xzg_radio_component); checked with an ESP32-H2 running tostmann/esp-coordinator v1.5.83 (UART 460800 8N1, no flow control); ESP32-C6 with the same firmware should behave the same (not tested); other ZBOSS NCPs (e.g. Nordic nRF52) need testing |
| Zigate, ESP Zigbee | enum values reserved, no driver |

Supported chips: **ESP32-S3** (device records in PSRAM when available) and **ESP32** (internal heap, needs a large app partition,
see the Kconfig help).

## 🚀 Quick start

Use the component as a git dependency in the `idf_component.yml` of your main component (it is not published to the ESP Component Registry):

```yaml
dependencies:
  xyzroe/xzg_zigbee_coordinator:
    git: https://github.com/xyzroe/xzg_zigbee_coordinator.git
    version: v0.8.0   # tag, branch or commit
```

The component manager also fetches [xyzroe/xzg_radio_component](https://github.com/xyzroe/xzg_radio_component) `v0.8.0`, a
dependency of this component (frame codecs `mt.h`, `zboss_frame.h`, `zb_ash_codec.h`; `CONFIG_XZG_ZIGBEE` selects its
`CONFIG_XZG_ZIGBEE_RADIO`).

Enable it with `CONFIG_XZG_ZIGBEE=y` (the component compiles nothing otherwise), then start it.

Radio tools without the coordinator (chip / firmware detection, reset and bootloader sequences, radio firmware flashing) are
the separate component [xzg_radio_component](https://github.com/xyzroe/xzg_radio_component): depend on it alone and leave
`CONFIG_XZG_ZIGBEE=n`.

Full coordinator:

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
    .change = my_change,        // optional: value / action / availability / set result hook (automations), see below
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
`https://raw.githubusercontent.com/xyzroe/xzg_zigbee_coordinator/ddb` (no trailing slash; the repository must be public) and caches
it. For local work: `sh tools/libserver.sh 8099` builds and serves the library, then `libUrl = http://<host>:8099`.

> [!WARNING]
> Gateways in the field download the library from this exact repository and branch. Never rename, transfer or make
> private the `xyzroe/xzg_zigbee_coordinator` repository, and never move or rename the `ddb` branch or its files
> (`index.json`, `m/`, `d/`, `b1/`): every installed firmware would lose its device descriptions.

**Own devices:** a description in the HOMEd format can be added to ddb with a PR to `custom/`, or put on a device as an
**external converter** (`<fs root>/external/*.json`, e.g. `/fs_data/zb/external/`), which wins over ddb and needs no
library URL. Same file for both, checked with `python3 tools/dbgen.py --check <file>`: [docs/CUSTOM_DEVICES.md](docs/CUSTOM_DEVICES.md).

Tools: `dbgen.py` (also `--check` validator and `--c-tables` for `library/zb_homed_tab.c`), `dbci.py`, `check_handlers.py`, `libserver.py` / `libserver.sh` / `dbserve.py` (test server), `logrecv.py`
(+ launchd plist, UDP debug log receiver), `upstream.env` (pin).

## ⚙️ Configuration

| Symbol | Default | Meaning |
|---|---|---|
| `XZG_ZIGBEE` | n | build the component (selects `XZG_ZIGBEE_RADIO` of xzg_radio_component) |
| `XZG_ZIGBEE_QUEUE_LEN` | 32 | core event queue length |
| `XZG_ZIGBEE_MAX_DEVICES` | 400 with PSRAM, else 64 | upper bound of the configurable device count |

## 🔌 Integration API

- `xzg_zigbee.h`: `xzg_zigbee_start(const xzg_zigbee_config_t *)` (adapter, transport, channel, library URL, max devices),
  `xzg_zigbee_status_json()`
- Automations (like `received` of xzg_ir_component and `change` of xzg_ble_component): `cfg.change` gets every changed
  value (`ZB_CH_VALUE`, key/new/old as JSON text), every action/event/scene (`ZB_CH_ACTION`, also when repeated), join, leave,
  interview, online/offline, set and group results and network changes, also without MQTT. It runs in the core task after the
  core lock is released and must not block; NULL = off, no RAM. `xzg_zigbee_get(ieee, key, out, n, &age_s)` reads one value,
  `xzg_zigbee_online()` counts reachable devices, `xzg_zigbee_set(ieee, ep, json)` queues a set for a device or a group.
  See [docs/ZIGBEE_INTERFACES.md §10](docs/ZIGBEE_INTERFACES.md#10-application-change-hook-automations).
- `xzg_zigbee_port.h`: host-provided weak hooks (`zb_sse_send` for server-sent events)
- `zb_http.h`: `zb_http_set_hooks()` (access check, config getter) and `zb_http_register(httpd_handle_t)`
- `zb_mqtt.h`, `zb_disc.h`, `disc_homed.h`: MQTT transport, discovery and HOMEd settings are passed in as function tables
  (`zb_mqtt_set_io`, `zb_disc_set_io`, `zb_disc_homed_set_io`, ...), so the component never owns the MQTT client
- `zb_core.h`: `zb_core_pause(on, wait_ms)` closes the coordinator transport (and reopens it with a full re-init), e.g. while the
  host flashes the radio with xzg_radio_component

### Memory

Device records, parsed library descriptions and the library client's tables are allocated in PSRAM when it exists, else in internal
RAM. JSON trees (device state and options, API answers, discovery) come from cJSON, whose allocator is global to the firmware: call
`cJSON_InitHooks()` with a PSRAM-preferring `malloc_fn` as the first thing in `app_main()`, before any other cJSON use. The hooks'
`free_fn` must be `free` (or equivalent): printed strings are released with `free()`.

**Memory footprint:** with PSRAM the internal heap stays nearly flat with the device count (40 devices / 30 models: 131-136 KB
free on an ESP32 or ESP32-S3); without PSRAM about 1.5-2.5 KB internal per device, up to 24 devices (docs/memory.md). The component
needs 142 KB of flash code and 12.5 KB of rodata; the radio tools it uses are counted in xzg_radio_component. Tables, what grows per device and
per model: [docs/memory.md](docs/memory.md).

## 🧪 Tests

Host tests need only a C compiler, a cJSON source tree (`managed_components/espressif__cjson` or `CJSON_DIR` / `CJSON`) and a
checkout of xzg_radio_component (`R`, absolute path or relative to `host_test/`; default: `xzg_radio_component` next to this repository):

```sh
R=$PWD/../xzg_radio_component sh host_test/run.sh        # codec, EZSP/ASH, ZBOSS driver, interview, groups, handlers, HOMEd parity, discovery goldens, library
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

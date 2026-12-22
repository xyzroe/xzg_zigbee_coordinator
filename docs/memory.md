# Memory usage (RAM, PSRAM, flash)

How much RAM and flash the coordinator needs, what grows with the device count, and how to measure it on your
own board. Numbers are for component **v0.4.2** (v0.4.1 where noted) in the XZG firmware
(`XZG_esp-idf` `835f4b3`, 2026-12-22).

Every number is tagged:

| Tag | Meaning |
|---|---|
| **M** | measured on a board (`/api?action=1&param=root`) or read from the linker map of a real firmware build |
| **C** | calculated from the code and data (struct sizes, 470 library descriptions, sample device states) |
| **E** | estimate: a range from the code, not measured |

## Modes

| Mode | Kconfig | Boards | RAM |
|---|---|---|---|
| Radio helpers only | `XZG_ZIGBEE_RADIO` | any, normal partition table | no tasks, no heap: 1.0 KB static data (**M**) |
| Full coordinator, with PSRAM | `XZG_ZIGBEE` | ESP32 + PSRAM (4 MB mapped), ESP32-S3 (2 MB) | device records, descriptions and JSON trees in PSRAM; internal RAM stays nearly flat with the device count |
| Full coordinator, no PSRAM | `XZG_ZIGBEE` | ESP32 4 MB (`sdkconfig.defaults.zb4mb`: one 3.1 MB app slot, the 1.56 MB OTA slots are too small) | everything in internal RAM: a few devices, small models only |

One ESP32 image runs on boards with and without PSRAM (`SPIRAM_IGNORE_NOTFOUND=y`): every allocation prefers
PSRAM and falls back to internal RAM (see [PSRAM fallback](#psram-fallback)).

Zigbee together with Wi-Fi or the BLE proxy needs a PSRAM board; a board without PSRAM is Ethernet-only coordinator.

## Internal RAM, measured

Free / used internal heap in KB, **no devices paired**, a few minutes after boot (**M**). `min` is the lowest free
value since boot (boot-time HTTPS update check and library root refresh).

| Board | Image | Internal used / total | Free | min | PSRAM used / total |
|---|---|---|---|---|---|
| ESP32-D0WD-V3, 4 MB PSRAM, Z-Stack (T-ETH-Lite) | v0.4.1, firmware without PSRAM hooks | 164 / 270 | 107 | 90 | 4 / 4096 |
| | v0.4.2 + firmware `835f4b3` | 152 / 270 | **132** | 114 | 21 / 4096 |
| ESP32-S3, 2 MB PSRAM, ZBOSS, BLE proxy + MQTT on | v0.4.1, firmware without PSRAM hooks | 230 / 324 | 95 | 38 | 10 / 2048 |
| | v0.4.2 + firmware `835f4b3` | 207 / 324 | **130** | 87 | 37 / 2048 |
| ESP32 4 MB, no PSRAM, Zigbee image (Olizig) | v0.4.1, firmware without PSRAM hooks | – | 93 | 68 | – |
| | v0.4.2 + firmware `835f4b3` | – | **103** | 78 | – |

- Compare **free**, not used: since v0.4.2 the library tables are allocated at start instead of being static data.
- Largest free block with v0.4.1 (other boot): 96 KB on the ESP32, 31 KB on the S3 (**M**). The S3 had only 38-40 KB
  free at its lowest point with no devices paired.
- The firmware itself takes most of the RAM: the no-PSRAM boards without Zigbee show 115-141 KB used of 260 KB (**M**).
- Not measured with v0.4.2: real device interviews while the BLE proxy has active connections, Wi-Fi station on.

### Library fetch: the largest description

Loading the largest description of the library (151 KB JSON, parse tree **C**) through `GET /api/zigbee/lib`:

| Board | Image | Internal used, idle -> after | min | PSRAM used, idle -> after |
|---|---|---|---|---|
| ESP32 + PSRAM | v0.4.1, no hooks | 164 -> 236 | **0** | 4 -> 50 |
| | v0.4.1 + firmware hooks | 152 -> 152 | 100 | 17 -> 133 |
| | v0.4.2 + firmware hooks | 152 -> 152 | 114 | 21 -> 138 |
| ESP32-S3 | v0.4.1, no hooks | 230 -> 288 | **0** | 10 -> 67 |
| | v0.4.1 + firmware hooks | 206 -> 206 | 74 -> 73 | 33 -> 149 |
| | v0.4.2 + firmware hooks | 207 -> 207 | 87 -> 87 | 37 -> 153 |

All **M**. Without the PSRAM hooks the internal heap was exhausted (`min` 0); now the description goes to PSRAM and
the internal heap does not move.

### Device count

**M**, free internal heap in KB:

| Scenario | Board | v0.4.1, no hooks | v0.4.2 + firmware hooks |
|---|---|---|---|
| 40 synthetic devices, 30 models | ESP32 + PSRAM | 459 **bytes** free (web connections reset) | 131 (7 descriptions loaded: small test file system) |
| | ESP32-S3 | hang, abort in the library task | 136, all 40 descriptions loaded |
| 6 devices, no PSRAM | ESP32 4 MB | – | 64, device list OK |
| 12 devices, no PSRAM | ESP32 4 MB | 20, `/api/zigbee/devices` HTTP 500 | 29, `/api/zigbee/devices` HTTP 500 |
| largest description, no PSRAM | ESP32 4 MB | fails, `min` 0 | fails, `min` 0 |

## Guidance

| Board | Devices | Notes |
|---|---|---|
| With PSRAM | up to `XZG_ZIGBEE_MAX_DEVICES` (400) | internal RAM barely grows: 40 devices / 30 models leave 131-136 KB free, the same as idle. The limit is PSRAM (about 3-4 KB per model, **C**) and the radio stack, not internal RAM |
| Without PSRAM | about 6-10 | about 6 KB internal per device at 6-12 devices (**C**, from 103 -> 64 -> 29 KB free). At 12 devices the device list API fails. The largest descriptions cannot be parsed at all |

The upper bound of 64 devices without PSRAM (`XZG_ZIGBEE_MAX_DEVICES`) is a cap, not a recommendation.

## Where the RAM goes

| What | Internal bytes | Grows | Tag |
|---|---|---|---|
| Component static data (v0.4.1: 23.2 KB incl. an 8.1 KB eviction table) | 9.1 KB since v0.4.2 | fixed | **M** (linker map) |
| Task stacks: `zb_core` 8192, `zb_lib` 6144, `zb_rx` 4096, plus about 0.8 KB for the task objects | 19 KB | fixed | **C** |
| Event queue (32 x 40 B) + UART ring buffers (2048 + 1024) | 4.4 KB | fixed | **C** |
| Library tables since v0.4.2: description table 48 -> 400 slots, 24 jobs, 400 pinned hashes | 3-5 KB (PSRAM first) | fixed | **C** |
| Interview state | 384 B in total | fixed | **C** |
| Device record + endpoint / cluster lists | about 190 B + lists | per device | **C** |
| Device `state` / `options` JSON tree | about 68 B per attribute key: 1.4-2.7 KB for 20-40 attributes | per device | **C** |
| Diagnostic caches (bindings, reporting, attributes, neighbours), kept until reboot | 0.3-0.4 KB per entry | per device | **E** |
| Parsed library description + its `options` | median 2.6 KB, p90 8.4 KB, max 110 KB | per **model** | **C** |
| HA discovery | 68 B per config | per entity | **C** |
| cJSON parse of a description (transient) | median 4.5 KB, p90 11.8 KB, max 151 KB | interview | **C** |
| HTTPS library fetch, up to 3 requests with a new TLS session each (transient) | 35-55 KB | interview | **E** |
| Device save, MQTT state, SSE, HA / HOMEd discovery (transient) | 1-10 KB each | interview, state change | **E** |
| `GET /api/zigbee/devices` tree | about 1.2 KB per device | API call | **E** |

Since v0.4.2 (component) and firmware `10d82b6`/`835f4b3` the per-device and per-model rows land in PSRAM when the
board has one: JSON trees through the firmware's cJSON hooks, descriptions and tables through `zb_malloc`. Without
PSRAM they are internal: 50 devices of 30 models then take about 100 KB (**E**).

An interview runs the same HTTPS + parse chain as the library fetch, then the device save and the MQTT / HA / HOMEd
discovery on top. The permanent growth per interview is one device record and, for a new model, one description.

Task stacks always stay in internal RAM: these tasks write NVS and LittleFS.

## Flash

Component archive in the XZG firmware builds, bytes (**M**, `idf.py size-components` on the linker maps of 2026-12-22;
ESP32 = `sdkconfig.defaults` + `sdkconfig.defaults.esp32` + `sdkconfig.defaults.zb8mb`, S3 = `sdkconfig.defaults.s3zb`).
Nothing of the component runs from IRAM. The radio-only row is a firmware build of 2026-12-15 (radio code unchanged since).

| Build | Flash code | Flash rodata | Static RAM (`.bss` + `.data`) | Total |
|---|---|---|---|---|
| ESP32, v0.4.2, full coordinator | 142453 | 12792 | 9311 | 164556 |
| ESP32-S3, v0.4.2, full coordinator | 140804 | 12792 | 9311 | 162907 |
| ESP32, v0.4.1, full coordinator | 142231 | 12792 | 23179 | 178202 |
| ESP32, radio helpers only (`XZG_ZIGBEE_RADIO`) | 7971 | 1628 | 1052 | 10651 |

- The whole ESP32 app with the coordinator has 1.30 MB of code and 0.30 MB of flash data; the component is about 11 %
  of the code. Static RAM of the whole app dropped from 95.1 KB to 81.2 KB with v0.4.2.
- There is no Kconfig switch for the handlers, the library client or MQTT / discovery: with `XZG_ZIGBEE` all of them are
  linked and only the host hooks decide whether they run. The radio helpers are the only smaller build.
- Flash partitions: ESP32 4 MB without PSRAM needs `sdkconfig.defaults.zb4mb` (`partitions_4mb_zb.csv`), 8 MB flash with
  PSRAM uses `sdkconfig.defaults.zb8mb` (`partitions_8mb_esp32_zb.csv`).

## PSRAM fallback

| Allocation | Where it goes | Code |
|---|---|---|
| Device records, description table, library file buffers, event payloads, parsed descriptions | PSRAM, else internal | `zb_malloc` / `zb_calloc`: `heap_caps_malloc(n, MALLOC_CAP_SPIRAM)`, then `malloc()` (`core/zb_port_esp.c`) |
| cJSON trees and printed JSON (state, options, API, discovery) | PSRAM, else internal | firmware: `cJSON_InitHooks()` as the first call of `app_main()`, `heap_caps_malloc_prefer(SPIRAM, INTERNAL)`; `free_fn = free` |
| any other `malloc()` >= 1 KB | PSRAM, else internal | firmware: `SPIRAM_MALLOC_ALWAYSINTERNAL=1024` |
| mbedTLS | `malloc()`, so >= 1 KB goes to PSRAM | firmware: `MBEDTLS_DEFAULT_MEM_ALLOC` |
| NimBLE host, mDNS (ESP32-S3 image only) | PSRAM, no fallback | `BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL`, `MDNS_MEMORY_ALLOC_SPIRAM` in `sdkconfig.defaults.esp32s3` |

Rules:

- Never allocate with `MALLOC_CAP_SPIRAM` alone when the result is dereferenced without a NULL check, and never use
  `MALLOC_CAP_EXTERNAL`-only pools in code that must run without PSRAM (`MBEDTLS_EXTERNAL_MEM_ALLOC` has no fallback).
- The component must not install the cJSON hooks itself: they are global to the process and the firmware is the bigger
  cJSON user. A firmware that skips them still works, but every JSON tree stays internal (the v0.4.1 rows above).
- DMA buffers need `MALLOC_CAP_DMA`; they are never placed in PSRAM by the component.

## Tuning knobs

| Knob | Default | Effect |
|---|---|---|
| `CONFIG_XZG_ZIGBEE_MAX_DEVICES` | 400 with PSRAM, else 64 | upper bound of the `max_devices` setting; the pointer table always has 400 entries (1.6 KB) |
| `max_devices` in `xzg_zigbee_config_t` (`zbMaxDev` in the firmware) | 150 | devices above the limit do not join |
| `CONFIG_XZG_ZIGBEE_QUEUE_LEN` | 32 | core event queue, 40 B per entry |
| `ZB_LIB_RAM_MAX` / `ZB_LIB_KEEP_MAX` (`include/zb_lib.h`) | 48 / 400 | parsed descriptions kept in RAM; the table doubles when all slots are in use, up to 400 |
| `ZB_LIB_JOBS_MAX` (`include/zb_lib.h`) | 24 | pending library requests |
| Task stacks (`src/zb_core.c`, `library/libclient.c`, `adapter/*.c`) | 8192 / 6144 / 4096 | lower only after checking `uxTaskGetStackHighWaterMark()` |
| Firmware: BLE proxy, MQTT + HA / HOMEd discovery | per settings | each costs internal RAM when on (BLE host 25-35 KB, **E**) |
| Firmware: `SPIRAM_MALLOC_ALWAYSINTERNAL` | 1024 | 4096 keeps every small allocation internal |

## Measure it yourself

Read the heap from the device (values in whole KB, internal RAM is the scarce one):

```sh
curl 'http://<ip>/api?action=1&param=root'
# espHeapSize, espHeapUsed, espHeapMin (lowest since boot), espHeapBlock (largest free block),
# espPsramHeapSize, espPsramHeapUsed, espPsramHeapMin
```

`espHeapMin` is the minimum since boot, so **reboot before every scenario** and compare the values after the same idle
time. Useful scenarios:

1. Idle: 5 minutes after boot, no browser open.
2. Largest description: `GET /api/zigbee/lib?manuf=..&model=..` with an uncached model (it runs the same chain as an
   interview and writes the cache).
3. Per device / per model: pair or re-interview devices one by one and read `espHeapUsed` and `espPsramHeapUsed` after each.
4. Scale: copy synthetic records into `<fs root>/zb/dev/`, reboot, wait for the library, load `/api/zigbee/devices`.

Flash and static RAM of a build:

```sh
idf.py size-components   # per archive: libxyzroe__xzg_zigbee_coordinator.a
```

Sources: test bench measurements of 2026-12-22 in the XZG firmware repository (`docs/TESTBENCH.md`,
`docs/HEAP_ANALYSIS.md`), linker maps of the same builds.

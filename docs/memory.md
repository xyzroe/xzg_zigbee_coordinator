# Memory usage (RAM, PSRAM, flash)

How much RAM and flash the coordinator needs, and what grows with the device count. Numbers are for component **v0.5.0** (binary descriptions) or the version noted, in the XZG firmware
(`XZG_esp-idf` `835f4b3`, for v0.4.3 and v0.5.0 `c488c13`; 2026-12-22).

Every number is tagged:

| Tag | Meaning |
|---|---|
| **M** | measured on a board (`/api?action=1&param=root`) or read from the linker map of a real firmware build |
| **C** | calculated from the code and data (struct sizes, 470 library descriptions, sample device states) |
| **E** | estimate: a range from the code, not measured |

## Modes

| Mode | Kconfig | Boards | RAM |
|---|---|---|---|
| Full coordinator, with PSRAM | `XZG_ZIGBEE` | ESP32 + PSRAM (4 MB mapped), ESP32-S3 (2 MB) | device records, descriptions and JSON trees in PSRAM; internal RAM stays nearly flat with the device count |
| Full coordinator, no PSRAM | `XZG_ZIGBEE` | ESP32 4 MB (`sdkconfig.defaults.zb4mb`: one 3.1 MB app slot, the 1.56 MB OTA slots are too small) | everything in internal RAM: 24 devices recommended, every model |

One ESP32 image runs on boards with and without PSRAM (`SPIRAM_IGNORE_NOTFOUND=y`): every allocation prefers
PSRAM and falls back to internal RAM.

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

- v0.5.0 with firmware `c488c13`: the ESP32 with PSRAM has 131 free / 114 min, the S3 130 / 87 (same as v0.4.2). Without PSRAM: 123 free / 96 min
  (MQTT off; v0.4.3 in the same setup 121 / 93-114; the 103 above were measured with older firmware).
- Compare **free**, not used: since v0.4.2 the library tables are allocated at start instead of being static data.
- Largest free block with v0.4.1 (other boot): 96 KB on the ESP32, 31 KB on the S3 (**M**). The S3 had only 38-40 KB
  free at its lowest point with no devices paired.
- The firmware itself takes most of the RAM: the no-PSRAM boards without Zigbee show 115-141 KB used of 260 KB (**M**).
- Not measured with v0.4.2: real device interviews while the BLE proxy has active connections, Wi-Fi station on.

### Library fetch: the largest description

`GET /api/zigbee/lib` for the 20-button FreePad (28.5 KB JSON, 151 KB as a parse tree (**C**), 4.9 KB in binary form), KB, **M**:

| Board | Version | Internal free, before -> after | min | PSRAM used, before -> after |
|---|---|---|---|---|
| ESP32 + PSRAM | v0.4.1, firmware without PSRAM hooks | 107 -> 35 | **0** | 4 -> 50 |
| | v0.4.2 | 132 -> 132 | 114 | 21 -> 138 |
| | v0.5.0 | 131 -> 131 | 114 | 16 -> 21 |
| ESP32-S3 | v0.4.1, firmware without PSRAM hooks | 95 -> 37 | **0** | 10 -> 67 |
| | v0.4.2 | 130 -> 130 | 87 | 37 -> 153 |
| | v0.5.0 | 130 -> 130 | 87 | 32 -> 37 |
| ESP32, no PSRAM | v0.4.3 | 109 -> 109, **fails** (generic mode) | **0** | - |
| | v0.5.0 | 122 -> 117, OK | 94 | - |

### Device count without PSRAM

ESP32 4 MB, synthetic devices, every device another model, descriptions downloaded over HTTPS, MQTT off. Free / min internal heap in KB
about 2.5 minutes after boot (**M**):

| Devices | v0.4.3 | v0.5.0 | Largest free block, v0.4.3 / v0.5.0 |
|---|---|---|---|
| 0 | 121 / 93-114 | 123 / 96 | 96-108 / 108 |
| 12 | 29 / 18, then 0 | 98 / 73 | 19 / 84 |
| 24 | - | 79 / 52 | - / 72 |
| 31 | - | 66 / 39 | - / 58 |
| 1 FreePad, 20 buttons | no description, `min` 0 | 111 / 93 | 92 / 96 |
| 3 FreePads | - | 104 / 86 | - / 92 |
| 5 FreePads | - | 96 / 79 | - / 84 |

- All devices had their description (`lib: ok`), `/api/zigbee/devices` and `/api/zigbee/device` answered in every case
  (FreePad: 31 KB, 141 exposes).
- A web request together with a library download takes another 36-39 KB for a moment; the lowest value with 31 devices was 32 KB.
- 31 devices filled the 704 KB file system of the 4 MB board (the web files take 480 KB); records and cached descriptions take
  at least one 4 KB block each. On this board flash is the limit before RAM. Since v0.5.1
  `storage` in `/api/zigbee/status` tells when descriptions (`noCache`) or device records (`full`) are no longer saved.

With MQTT, Home Assistant **and** HOMEd discovery on (**M**, firmware `9b9563f`; free / min about 3.5 minutes after boot):

| Devices | v0.5.0 | HOMEd definitions sent | v0.5.1 | HOMEd definitions sent |
|---|---|---|---|---|
| 1 FreePad, 20 buttons | 104 / 40 | 1 of 1 | 104 / 65 | 1 of 1 |
| 3 FreePads | 95 / 11 | **1 of 3** | 95 / 11 | 3 of 3 |
| 5 FreePads | 86 / 20 | **1 of 5** | 87 / 16 | 5 of 5 |

- **v0.5.2** (same board, HA + HOMEd on, diagnostic firmware, whole run of about 4 minutes incl. a broker restart): 3 FreePads 96 / **73**, 5 FreePads 88 / **65**, largest free block
  80 and 76 KB. The previous version in this setup went down to 24 **bytes** with 3 FreePads.
- 12 devices of different models: 83 / 53 (v0.5.0, firmware `c488c13`).
- The HOMEd definition of a FreePad is one 49 KB message, the largest free block with 3 or more of them is 23-28 KB. Since v0.5.1 definitions over
  4 KB are generated while they are sent (1 KB buffer), when the host has `zb_mqtt_io_t.pub_gen`; otherwise a definition that does not
  fit is skipped with a log message and tried again after 1, 2, 4 .. 32 minutes. The published bytes are the same.
- The low minimum with 3 and 5 FreePads up to v0.5.1 came from the HA discovery: after each connect it reserved 160 bytes per entity of every device (22.5 KB per
  FreePad) for topics to clear, and kept them until all configs of that device were sent. Fixed in v0.5.2.

### Start with many saved devices, no PSRAM

ESP32 4 MB (Olizig), MQTT off, synthetic routers that do not exist in the network, KB (**M**, firmware with partition `persist`, 2026-12-23).
"Clones" = 3 models, their descriptions are in the cache and ready before the network is up; this was the bad case.

| Saved devices | Component | Loaded | Free | min | Largest block | Web UI |
|---|---|---|---|---|---|---|
| 0 | v0.5.6 | 0 | 134 | 104 | 108 | ok |
| 24, clones | v0.5.5 | 24 | 56-64, then none | 52-59 at the last answer | 54-64 | **no answer about 37 s after boot, then a restart** (in a loop) |
| 24, clones | v0.5.6 | 24 | 108 | 83 | 84 | 151 of 151 requests ok, slowest 0.5 s |
| 30, all different | v0.5.6, limit 24 | 24 (`skipped`: 6) | 97 | **63** | 88 | 277 of 277 requests ok, slowest 1.1 s |

- Cause: with the network up, every mains device got all attribute reads, bindings and reportings at once, and each attribute read
  was kept for the web UI as a cJSON object of about 350 bytes: 7-8 KB per device with 20-24 attributes (**C**), not only for a moment
  but until the restart. Devices that really answer had the same cost. Since v0.5.6 an entry takes 32 bytes (**C**, plus the text of
  string values), below 1 KB per device, and it is freed when the device leaves.
- Since v0.5.6 a mains device is first probed (one read per On/Off endpoint, one device per 0.5 s, 3 rounds 30 s apart). Bindings,
  reportings and attribute reads follow only after an answer, one mains device per second. Requests wait as a flag in the device record, there is no
  queue that grows: each frame is sent and confirmed by the radio before the next one, the event queue has 32 places, the queue of the table reads 64.
- Since v0.5.6 not more than `max_devices` records are loaded. The other files are not read, changed or deleted; `skipped` in
  `/api/zigbee/status` counts them.
- The limit of 24 devices for boards without PSRAM in the XZG firmware stays: 24 devices leave 63 KB at the lowest point.
- Not measured: 24 real devices that all answer, and this case with MQTT discovery on.

### Device count with PSRAM

40 synthetic devices, 30 models (**M**): v0.4.1 without PSRAM hooks 459 **bytes** free on the ESP32 and an abort on the S3; v0.4.2 131 KB and 136 KB free.
Not repeated with v0.5.0.

## Guidance

| Board | Devices | Notes |
|---|---|---|
| With PSRAM | up to `XZG_ZIGBEE_MAX_DEVICES` (400) | internal RAM barely grows: 40 devices / 30 models leave 131-136 KB free, the same as idle. The limit is PSRAM (about 0.6 KB per model, **C**) and the radio stack, not internal RAM |
| Without PSRAM | 24 (12 before v0.5.0) | about 1.5 KB per device incl. its description (**M**, v0.5.6, 24 devices), below 1 KB more for a device that answers (**C**); up to v0.5.5 another 7-8 KB per mains device after the start. With v0.5.1 and older plan fewer when MQTT discovery and several 20-button keypads are used |

The upper bound of 64 devices without PSRAM (`XZG_ZIGBEE_MAX_DEVICES`) is a cap, not a recommendation.

## Where the RAM goes

| What | Internal bytes | Grows | Tag |
|---|---|---|---|
| Component static data (v0.4.1: 23.2 KB incl. an 8.1 KB eviction table) | 9.1 KB since v0.4.2 | fixed | **M** (linker map) |
| Task stacks: `zb_core` 8192, `zb_rx` 4096, plus about 0.5 KB for the task objects | 13 KB | fixed | **C** |
| `zb_lib` task, only while it loads descriptions or the index (up to v0.7.4: always) | 6.4 KB | interview, once a day | **C** |
| Event queue (32 x 40 B) + UART ring buffers (2048 + 1024) | 4.4 KB | fixed | **C** |
| Library tables: description table (48 slots, up to 400), 24 jobs, 32 "not found" entries; one pinned hash per device (v0.4.2: 3-5 KB) | about 1 KB (PSRAM first) | 4-12 B per device | **C** |
| Interview state | 384 B in total | fixed | **C** |
| Device record + endpoint / cluster lists | about 190 B + lists | per device | **C** |
| Device `state` / `options` JSON tree | about 68 B per attribute key: 1.4-2.7 KB for 20-40 attributes | per device | **C** |
| Attribute read status for the web UI | 32 B per attribute + text values, 20-24 attributes per mains device (up to v0.5.5: 350 B each) | per device | **C** |
| Diagnostic caches on request (bindings, reporting, neighbours), kept until reboot or until the device leaves | 0.3-0.4 KB per entry | per device | **E** |
| Library description, binary form (v0.4.3: 2.6 / 8.4 / 110 KB as a parse tree) | median 0.5 KB, p90 1.1 KB, max 4.9 KB | per **model** | **M** (library files) |
| HA discovery | component + object id, about 20-30 B per config (up to v0.5.1 also 160 B per config after a connect) | per entity | **C** |
| cJSON parse of a description (transient): only a library without `b1/` and external HOMEd files; checked against the free memory first | median 4.5 KB, p90 11.8 KB, max 151 KB | interview | **C** |
| HTTPS library fetch, up to 3 requests with a new TLS session each (transient) | 35-55 KB | interview | **E** |
| Device save, MQTT state, SSE, HA / HOMEd discovery (transient) | 1-10 KB each | interview, state change | **E** |
| `GET /api/zigbee/devices` | 1.4 KB + one device at a time (up to v0.4.2: a tree of about 1.2 KB per device) | API call | **E** |

Since v0.4.2 (component) and firmware `10d82b6`/`835f4b3` the per-device and per-model rows land in PSRAM when the
board has one: JSON trees through the firmware's cJSON hooks, descriptions and tables through `zb_malloc`. Without
PSRAM they are internal.

An interview runs the same HTTPS chain as the library fetch, then the device save and the MQTT / HA / HOMEd
discovery on top. The permanent growth per interview is one device record and, for a new model, one description.

Task stacks always stay in internal RAM: these tasks write NVS and LittleFS.

## Flash

Component archive in the XZG firmware builds, bytes (**M**, `idf.py size-components` on the linker maps of 2026-12-22;
ESP32 = `sdkconfig.defaults` + `sdkconfig.defaults.esp32` + `sdkconfig.defaults.zb8mb`, S3 = `sdkconfig.defaults.s3zb`).
Nothing of the component runs from IRAM. Since 0.8.0 the radio tools (detection, flashing, the MT / ZBOSS frame codecs) are the
separate component [xzg_radio_component](https://github.com/xyzroe/xzg_radio_component); the radio-only row below is a firmware
build of 2026-12-15 kept for history, current numbers are in that repository.

| Build | Flash code | Flash rodata | Static RAM (`.bss` + `.data`) | Total |
|---|---|---|---|---|
| ESP32, v0.4.2, full coordinator | 142453 | 12792 | 9311 | 164556 |
| ESP32-S3, v0.4.2, full coordinator | 140804 | 12792 | 9311 | 162907 |
| ESP32, v0.4.1, full coordinator | 142231 | 12792 | 23179 | 178202 |
| ESP32, radio helpers only (`XZG_ZIGBEE_RADIO`, now xzg_radio_component) | 7971 | 1628 | 1052 | 10651 |

- v0.5.0 makes the ESP32 app image 7.8 KB larger than v0.4.3 (1725792 -> 1733632 bytes).
- The whole ESP32 app with the coordinator has 1.30 MB of code and 0.30 MB of flash data; the component is about 11 %
  of the code. Static RAM of the whole app dropped from 95.1 KB to 81.2 KB with v0.4.2.
- There is no Kconfig switch for the handlers, the library client or MQTT / discovery: with `XZG_ZIGBEE` all of them are
  linked and only the host hooks decide whether they run. A smaller build is xzg_radio_component alone (no coordinator).
- Flash partitions: ESP32 4 MB without PSRAM needs `sdkconfig.defaults.zb4mb` (`partitions_4mb_zb.csv`), 8 MB flash with
  PSRAM uses `sdkconfig.defaults.zb8mb` (`partitions_8mb_esp32_zb.csv`).

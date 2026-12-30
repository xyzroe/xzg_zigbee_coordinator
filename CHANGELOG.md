# Changelog

All notable changes to this component are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

## [0.11.3] - 2026-12-30

- Home Assistant discovery: value templates use `default('')`, so a property the device has not reported yet no longer
  logs a "'dict object' has no attribute" template warning.

## [0.11.2] - 2026-12-30

- Requires xzg_radio_component v0.11.0 (the version it is built and tested with; v0.11.1 still asked for v0.10.0).
  CI reads the radio pin from `idf_component.yml`; CONTRIBUTING.md has the release checklist and the consumer bump order.

## [0.11.1] - 2026-12-30

- Z-Stack: the IEEE override survives network formation (the commission reset no longer wipes it; the pending
  startup-option clear is dropped before the saved address is written back and verified).
- No adapter auto-restart while the radio is lent to another tool (radio loan); `zb_lend_active()` test.

## [0.11.0] - 2026-12-29

- Radio loan hands the negotiated EZSP version to the borrower (`zb_radio_cmd_t.ezsp_ver`); xzg_radio_component v0.10.0.

- TX power is applied: new `xzg_zigbee_config_t.tx_power_set` / `tx_power` (signed dBm; zero-initialised = firmware default,
  nothing sent) and `xzg_zigbee_set_tx_power()`. Z-Stack `SYS_SET_TX_POWER`, EZSP `setRadioPower` + read back, ZBOSS
  `SET_TX_POWER` / `GET_TX_POWER`, sent after every network start. Status: `txPower`, `txPowerSet`, `txPowerError`.
  `zb_adapter_info_t.tx_power` is now `int8_t` with `tx_power_known`.
- Radio counters: `GET /api/zigbee/counters`, `POST /api/zigbee/counters?reset=1`, `xzg_zigbee_counters()`. Send results for
  all radios (Z-Stack also no-ACK / CCA / no-route), EZSP chip counters (`readAndClearCounters`, every 60 s).

## [0.10.0] - 2026-12-29

- Command-level radio loan (`zb_lend.h`): the running EZSP / Z-Stack adapter lends a `zb_radio_cmd_t` (xzg_radio_component)
  to host code, e.g. for the channel energy scan that lives in that component. Requests go through the adapter's own request
  path, unsolicited frames are copied to the borrower. New optional adapter op `cmd`. No chip or scan logic here.
- xzg_radio_component 0.9.0 (`zb_radio_cmd_t`).

## [0.9.0] - 2026-12-28

- New: application change hook `xzg_zigbee_config_t.change` for automations (IR/BLE style): changed values with key/new/old,
  actions (also repeated), join, leave, interview, online/offline, set result (answered / no answer after the retry), group
  result and network changes, also without MQTT. Called in the core task after the core lock is released; NULL = off, no heap
  (else a 16-record ring of about 3.4 KB; overflow drops the oldest, counted as `changeDrops` in the status).
- New: `xzg_zigbee_get()` (one state value as JSON text, with its age), `xzg_zigbee_online()`, `xzg_zigbee_set()` (queues a set
  for a device or a group).

## [0.8.0] - 2026-12-28

- **Breaking:** radio chip detection and radio firmware tools moved to the new component
  [xzg_radio_component](https://github.com/xyzroe/xzg_radio_component) (split from this repository at 7e6b278). This component now
  depends on it (`xyzroe/xzg_radio_component` v0.8.0, fetched by the component manager) and keeps only the coordinator.
  Moved: `zb_radio.h`, `zb_radio_parse.h`, `zb_radio_fw.h`, `zb_flash.h`, `zb_ash_codec.h`, the MT and ZBOSS frame codecs
  (`mt.h`, `zboss_frame.h`), `radio/*`, `examples/radio_only` and their host tests. Header names, Kconfig symbols
  (`XZG_ZIGBEE_RADIO`, `XZG_ZIGBEE_RADIO_FLASH`) and the API are unchanged, so code that includes them keeps building.
  A firmware without the coordinator depends on xzg_radio_component alone.
- Name, description and URLs are `xzg_zigbee_coordinator` again (an earlier, withdrawn 0.8.0 tag had renamed it).
- New: `zb_core_pause()` closes the coordinator transport so the host can flash the radio (with xzg_radio_component) and resume
  with a full re-init.
- Host tests take the radio checkout as `R` (default `../xzg_radio_component`).

## [0.7.6] - 2026-12-27

- About 6 KB less internal RAM: the task of the device library runs only while it has work.
- 2-3 KB less static RAM: only the adapter in use (EZSP, Z-Stack or ZBOSS) gets memory, and none with Zigbee off. `zb_adapter_ops_t` has a new member `alloc`.

## [0.7.5] - 2026-12-27

- Fix: permit join closes at the requested time: the core owns the deadline and closes the network by broadcast (also on routers with EZSP and ZBOSS).
- Fix: card values stayed empty for devices with properties on several endpoints (EFEKTA Egony_Flower and others): exposes and state now use one `_<ep>` key rule.
- Fix: illuminance is converted to lux; the received value is published as `illuminance_raw`.
- Library: custom description for EFEKTA Egony_Flower (illuminance in lux).

## [0.7.4] - 2026-12-27

- Fix: the TCP transport of a serial radio and the device library client work over IPv6.
- Fix: `tools/logrecv.py` listens on IPv6 and IPv4.

## [0.7.3] - 2026-12-27

- Fix: Home Assistant gets a `climate` entity for Tuya TRVs (TS0601) and other devices that report the thermostat through data points.
- Fix: climate current and target temperature were published under the wrong keys.
- Fix: climate modes, temperature limits and step come from the device description; operation modes are offered as presets and the running state as the action.

## [0.7.2] - 2026-12-24

- Feature: optional Image Page Request (OTA cmd 0x04), default OFF: `zb_ota_set_page(bool)` / `zb_ota_get_page()`. When on, a page is served as a paced burst of Image Block Responses (spacing = max(device Response Spacing, `min_block_period_ms`)). `zb_ota_status_t` gains `use_page`, `page_mode`. Off = unchanged (UNSUP_CLUSTER_COMMAND).
- Fix: a command sent to a device during its interview no longer breaks the interview: it is held (4 slots, up to 120 s) and sent after the interview; a device that finished without a model re-reads Basic after its next message (every 60 s, at most 5 times).
- Fix: power source 0x04 is now named `dc` (was `mains`); `power` is mains / dc / battery / unknown plus a `batteryBackup` flag (bit 7); 0x02, 0x05, 0x06 count as mains (HOMEd treats them as battery).
- Fix: DC voltage/current/power multipliers and divisors (0x0200-0x0205) are read too, so a DC value is no longer shown raw (5.16 V then 516).

## [0.7.1] - 2026-12-24

- Feature: OTA tuning. `zb_ota_set_tuning/get_tuning` (`zb_ota_tuning_t`: `block_size` 8..64, `min_block_period_ms`) set the Image Block size and pace the server (the device's own Minimum Block Period is honoured too). `zb_ota_status_t` gains `block_size`, `block_period_ms`, `bytes_per_s`, `eta_s`. `zb_ota_start` is unchanged. The maximum stays 64 B (see docs/ZIGBEE_OTA.md).

## [0.7.0] - 2026-12-24

- Feature: Zigbee OTA Upgrade server (cluster 0x0019) for all radio stacks (Z-Stack, EZSP, ZBOSS): Image Notify, Query Next Image, Image Block (64 B), Upgrade End. API in `include/zb_ota.h` (`zb_ota_start/cancel/status`, header parser, `zb_hook_ota`). The image is read by offset from a file path given by the application; about 4.3 KB code, 80 B static RAM. Behaviour follows HOMEd (same version skipped, downgrade allowed). Not yet tested on hardware.

## [0.6.1] - 2026-12-23

First test of the network parameters on an EZSP radio (EFR32MG24, EmberZNet 7.4.5, EZSP v13).

- Fix: the key of an adopted network was not read with EZSP v13 (the answer of exportKey carries the status after the key, its first key byte was taken for the status) and was wrong with v8-12 (offset in the answer of getKey). Without the key, an emptied radio got the old network back with a new key: all devices had to be paired again.
- Fix: a local UART returned every answer of the radio up to 200 ms late, because the read waited for a full buffer. The start of an EZSP radio (after its reset, to network up) takes 0.2 s instead of 6 s.
- Fix: EZSP v14 and later report "network down" with another status code (0x16): it was not noticed, and leaving the old network before a new one is formed waited 5 s. Host test only.
- EZSP: the start fails and is repeated when the stack profile cannot be set. With another profile the NCP says "not joined" although it holds a network, and a new one would have been formed over it.

## [0.6.0] - 2026-12-23

- New: own network parameters (channel, PAN ID, extended PAN ID, network key) with `zb_core_request_network()`; what is not given is generated. Used when the radio has no network, or with `overwrite` instead of the one it holds. `zb_net_req_parse()` checks the text of a form.
- Changed: `zb_core_request_new_network(channel)` of 0.5.7 is replaced by it.
- New: `GET /api/zigbee/network`, `zb_core_network_info()`: identity of the saved network, the key only with `?key=1`.
- Fix: EZSP did not form again when the new parameters differed from the old network only in the key.
- Fix: a network adopted from a radio that does not tell its key was restored to an emptied radio with an all-zero key. It gets a new random key.
- Fix: a Z-Stack radio cleared by another tool (startup option "clear state") still shows channel and PAN ID, but has no key. It was resumed, and the stack put a random network in its place. It counts as empty now: the saved network is restored, or a new one is formed.
- docs/ZIGBEE_INTERFACES.md: what makes up a network and which part each adapter reads and writes.

## [0.5.7] - 2026-12-23

- Fix: all devices were lost when local mode was switched on for a radio with a network on another channel than the setting. The first start adopted the network, the second one took the difference of the channels for a wish to change it and formed a new network. Now the network the radio holds is always kept (Z-Stack, EZSP, ZBOSS), whatever channel or saved parameters there are. A new one is formed only for a radio without a network or on request.
- A radio that lost its network gets the saved one back (channel, PAN, key), not a new one on the channel of the settings.
- Fix: a lost answer while the network state was read counted as "no network" and could lead to a formation. It is an error now, the start is repeated.
- New: `on_network(channel, pan_id)` in `xzg_zigbee_config_t`: the real channel at each start, so the settings can follow it.
- New: `zb_core_request_new_network(channel)`: the only way to change the channel, a new network at the next start. An interrupted formation goes on with the same parameters.
- A changed `channel` in the configuration no longer forms a new network.
- Host tests: `test_network` (channel of the radio kept over several starts, swapped, empty and silent radio, request, interrupted formation), lost answer in `test_zboss_drv`.

## [0.5.6] - 2026-12-23

- Fix: a board without PSRAM ran out of memory and restarted, again and again, with about 24 saved devices. The read status of each attribute was kept as a cJSON object (7-8 KB per mains device); it now takes 32 bytes per attribute and is freed when the device leaves. The JSON of `/api/zigbee/diag` is the same, except that a failed read no longer repeats the type of an earlier value.
- Fix: at start all saved devices were loaded even above `max_devices`. Now at most `max_devices` records are loaded. The other files stay as they are, `skipped` in `/api/zigbee/status` counts them and the log warns. Such a device is not removed from the network; its record is loaded when it announces itself and there is room.
- Start with many devices: a mains device is configured (attribute reads, bindings, reportings) only after it answered a probe, one device per second. Before, all requests for all devices, reachable or not, were sent at once.
- Host test `test_boot`: the limit at start, a device above the limit, the pace of the requests.
- docs/memory.md: start with 24 and 30 saved devices, measured without PSRAM.

## [0.5.5] - 2026-12-23

- Fix: `mkdirs` buffer (112) was smaller than the base path buffer (128): the firmware build with `-Werror=format-truncation` failed in 0.5.4.

## [0.5.4] - 2026-12-23

- Fix: a device record or `groups.json` could be lost by a power cut or reset in the middle of its save. The file was deleted before the new one was renamed over it, and the loader skipped the temporary file that was left. A record is now written to `<file>.tmp`, flushed (`fsync`) and renamed over the old file in one LittleFS commit: after a power cut it is the old or the new record, never none. A temporary file left by a cut save is finished at load when it is a complete record, discarded when it is cut off (the old record stays). A record first saved just before the cut is only there when its temporary file was complete.
- The base directory of the Zigbee data can be set in Kconfig (`XZG_ZIGBEE_FS_ROOT`, default `/zigbee`); `fs_root` of `xzg_zigbee_config_t` still overrides it at run time. Point it at a filesystem that is not rewritten by app and web FS updates, e.g. a `persist` mount. The component never formats the filesystem.
- Host test `test_atomic`: a save cut at every step (empty, cut off and complete temporary file), for device records and for groups.

## [0.5.3] - 2026-12-22

- Fix: a `set` of a device (web API and MQTT, so also Home Assistant and HOMEd) was accepted and then dropped, nothing was sent. Only groups got their commands. In all releases since 0.1.0.
- A `set` for an unknown device is logged as a warning.
- Host test `test_set`: a `set` from the web API and from MQTT through the whole stack to the APS frame.

## [0.5.2] - 2026-12-22

- Fix: Home Assistant discovery held 160 bytes per entity of every device after each MQTT connect until all its configs were sent (22.5 KB per 20-button keypad, for topics to clear that did not exist). With 3 such keypads a board without PSRAM had almost no free memory for a minute. The lists are now sized exactly and reused; the published configs are the same.
- Fix: topics to clear were lost when a device had no entities left, or changed again while they were being cleared.
- A library URL without a usable `index.json` (404, another website, no answer) is visible: `lib` in the status has the real `state` (`ok`, `off`, `error`, `noIndex`), `fails` (attempts in a row) and `http` (last HTTP status). It is tried again after 30 s, 1, 2 .. 32 minutes, then every hour, instead of after a day, and logged as a warning.
- With such a URL a new device gets the generic mode instead of `missing` for 24 hours. A new library URL, and a library that works again, look up all devices without a description again, without a restart (`zb_lib_gen()`).

## [0.5.1] - 2026-12-22

- HOMEd definitions over 4 KB are generated while they are sent, when the host provides the new optional `zb_mqtt_io_t.pub_gen`: 1 KB of buffer instead of one block of the size of the definition (49 KB for a 20-button keypad). Several such keypads work without PSRAM; the published bytes are the same.
- `GET /api/zigbee/status` (and the MQTT status) has `storage`: `ok`, `noCache` or `full` when the filesystem has no room for descriptions / device records.
- Fix: a device record that could not be saved (filesystem full, no memory) is saved again later instead of being lost at the next restart.

## [0.5.0] - 2026-12-22

- The library publishes every description in binary form too (`b1/<hash>.xzd`, `"b":1` in `index.json`); the client loads it as it is, without a JSON tree: loading the largest description needs 5 KB instead of 185 KB, so it works on boards without PSRAM. A library without `b1/` still works (JSON, converted on the device). Firmware up to v0.4.3 keeps using the JSON files.
- The description cache holds `.xzd` files; cached `.json` files are converted on first use.
- Library descriptions are kept as one binary block instead of a cJSON tree: 0.6 KB instead of 4.4 KB on average, 4.9 KB instead of 110 KB for the largest one ([format](docs/ZIGBEE_LIBRARY.md#binary-format-xzd1)). `zb_desc_t` has accessors (`zb_desc_ref()`, `zb_desc_opt()`, `zb_val_*()`) instead of the `exp`/`prop`/`act`/`bind`/`rep`/`poll`/`options` members.
- Fix: long lists are no longer cut (64 exposes / properties / actions, 32 bindings, 48 reportings): all buttons of the FreePad keypads are bound and shown.
- `GET /api/zigbee/device` and the HOMEd device definition are written directly from the binary description, without a copy of the options tree.
- A description, manufacturer list or external file whose JSON does not fit into the free memory is refused with a log message (generic mode, tried again later) instead of exhausting the heap; the manufacturer and root files are scanned without a cJSON tree.
- A HOMEd definition that does not fit into the free memory is tried again after 1, 2, 4 .. 32 minutes.
- Smaller library tables without PSRAM; the HA discovery list is shrunk to its real length.

## [0.4.3] - 2026-12-22

- Fix: opening `/api/zigbee/devices` (or another endpoint that reads the core) before `xzg_zigbee_start()` has finished crashed on a missing lock; these endpoints answer 503 `notReady` until then (`zb_core_ready()`), `/api/zigbee/status` works all the time.
- Fix: with the coordinator off, a refused request (409 `disabled`) was still executed after the answer, with the same crash; `DELETE /api/zigbee/groups` answered 503 although it removed the group.
- `GET /api/zigbee/devices` is sent device by device (chunked) instead of building the whole document in RAM: no HTTP 500 on boards without PSRAM with a dozen devices.
- New optional `xzg_zigbee_config_t.fs_free` (free bytes of the filesystem): the library cache stops at 48 KB free (after evicting its oldest files), device records and groups at 16 KB, with a log message; LittleFS can assert when it runs out of blocks.
- Fix: a failed `fclose()` counts as a failed write of a device record or the group list; a library file that could not be cached no longer gets a new ETag.
- Docs: memory usage of the component (internal RAM, PSRAM, flash) with measurements and guidance: [docs/memory.md](docs/memory.md).

## [0.4.2] - 2026-12-22

- Less internal RAM: parsed device descriptions and the root index are allocated with `zb_malloc` (PSRAM when present); the library client's tables and the pinned hash list are no longer static data; the 8 KB eviction table exists only during the scan.
- Fix: removing a device releases its library description (it could never leave the RAM table before).
- Fix: a duplicate device record skipped while loading the database no longer leaks its state.
- Fix: more than 48 different models: the table of parsed descriptions grows (up to 400) instead of silently running further devices in generic mode.
- Fix: with more than 24 different models the remaining devices never got their description after a restart (job queue full); they are requested again until a slot is free.

## [0.4.1] - 2026-12-15

- Radio: chip model of ZBOSS NCP radios (ESP32-H2/C6/...) from the Espressif ROM loader: `zb_radio_esp_identify()` (ZBOSS "bsl", host UART at 115200, SLIP SYNC + GET_SECURITY_INFO chip id, NCP baud restored, always "run"), `zb_radio_esp_chip_name()`; `zb_radio_probe(..., ZBOSS, true, ...)` fills `chip`. Host test with a simulated ROM loader.

## [0.4.0] - 2026-12-15

- **Radio helpers** (`include/zb_radio.h`, `radio/`, new Kconfig `XZG_ZIGBEE_RADIO`, selected by `XZG_ZIGBEE`): buildable without the coordinator, for firmwares with the normal partition table. Moved from the XZG firmware (`zbprobe*.c`, `zb_bsl_ti.c`, `zb_autodetect.c`, the `zb_ctl.c` sequence table, `radio_parse.h` -> `zb_radio_parse.h`); UART and RST/BSL lines through host callbacks (`zb_radio_io_t`).
- Control-line sequences per radio type (reset, bootloader entry / exit, TI router rejoin) for Z-Stack, EZSP and ZBOSS (new: ESP32-H2/C6 / nRF boot-strap style).
- Z-Stack: SYS_PING, SYS_VERSION, UTIL_GET_DEVICE_INFO (IEEE, new); EZSP: version, build, EUI64, MFG tokens, Gecko bootloader version and chip family, bootloader menu; ZBOSS (new): module version and IEEE; TI ROM bootloader: chip model and factory IEEE; `zb_radio_probe` (one call: firmware string, chip, IEEE).
- Autodetect (`zb_radio_detect`): protocol x baud scan incl. ZBOSS, reset retry, BSL polarity check, bootloader-only chips.
- Shares the MT / ZBOSS / ASH codecs with the adapters; host test `test_radio` (simulated radio), example `examples/radio_only` (CI builds it for ESP32).

## [0.3.0] - 2026-12-15

- **Handler parity with homed-service-zigbee** (`d3a3898`): all 92 properties and 58 actions are in place (parity check `tools/homed_handlers.txt` + `host_test/run_parity.sh`, part of `run.sh`/CI); 1215/1215 library models resolve fully.
- Tuya: cover motor/switch, daily/holiday/Moes thermostat programs, operation mode, thresholds, level, LED controller, IR blaster (send and learn), button scene; one shared data point parser.
- `switchMode` and LUMI: full `lumiData` table (FP1 presence, S2 electric thermostat, pet feeder, cube, vibration, dimmer, cover), LUMI mode actions, button hold/release, per-endpoint `switchMode_<ep>` on dual switches, FP1 data point 0x0066 by application version (read by the interview).
- ptvo, IKEA, Sonoff, Yandex, Byun, IAS warning/control, `fanMode`, `displayMode`, `thermostatProgram`. The IAS zone alarm bit now follows homed (bit 1, or bit 2 with `iasAlarm2`).
- Custom attributes and commands from device options (`customAttributes`, `customCommands`, per-endpoint `_<ep>`), as homed PropertiesCustom/ActionsCustom.
- Polls (`status`, `energy`, `voltage`, `current`, `power`, `pollInterval`): key `"q"` in the library format (backwards compatible) and a poll scheduler.
- Interview quirks: `ikeaCover`, `ikeaRemote`, `ikeaBattery`, `tuyaMagic`, `tuyaDataQuery`, `lumi.switch.n3acn3`, `_TZ3000_xwh1e22x`; light colour capabilities for devices without a library file; options `resetOnPowerOff`, `checkTransactionId`, `utcTime`, `logicalType`; answers to device Time cluster reads.
- Cluster name catalog (60 names, `zcl/zcl_names.c`); `GET /api/zigbee/lib` without a query returns it.
- HOMEd discovery binds `thermostatProgram` keys and `irCode`; a key is writable when any action serves it.
- Not ported: `skipAttributeRead`, HA hs/xy colour for generic lights, radio adapters other than the existing ones.

## [0.2.0] - 2026-12-14

- Devices database renamed `zigbee-db` -> **`ddb`**: branch `ddb`, workflow `.github/workflows/ddb.yml`, repository variables `DDB_REPO` / `DDB_BRANCH` / `DDB_TRACK`, secret `DDB_TOKEN`. The old branch `zigbee-db` is left as it was for already flashed devices.
- **Breaking (library layout):** the per-model v1 layout is gone; the manufacturer chain is the only format and moved to the branch root: `<libUrl>/index.json` -> `m/<hash>.json` -> `d/<hash>.json` (was `v2/...`). `zb_fmt_index_load`, `zb_fmt_index_test`, `zb_fmt_candidates`, `ZB_LIB_SCHEMA2`, `ZB_LIB_MAX_INDEX` removed; `ZB_LIB_SCHEMA` is 2. Cached files of the old layout are ignored and replaced.
- Own devices: `custom/` (HOMEd format) is added to ddb on top of the HOMEd import, custom wins (`dbgen.py --custom`, validator `dbgen.py --check`); the same files work on the device as external converters (`<fs root>/external/*.json`, `zb_lib_cfg_t.ext`, `library/zb_homed.c`), looked up before ddb and picked up without a restart. docs/CUSTOM_DEVICES.md.
- A changed description replaces the one a device already holds (library done event), so a re-interview applies a new external converter.
- ZBOSS NCP adapter (`ZB_ADP_ZBOSS`, ZBOSS NCP Serial Protocol v1.5), ported from homed `zboss.cpp`; checked with an ESP32-H2 running esp-coordinator v1.5.83.
- Interview: Basic attributes are taken from reports of not finished devices; LUMI devices that only announce their model finish on the interview timeout; a failed interview restarts on rejoin (homed).

- Library tooling and CI moved into the component: `tools/` (dbgen, dbci, check_handlers, libserver, logrecv) and `.github/workflows/zigbee-db.yml`; `run_dbci.sh` / `run_libclient.sh` no longer need the host repository.

## [0.1.0] - 2026-12-13

- First standalone release of the component (extracted from XZG_esp-idf into its own repository, renamed xzg_zigbee_coordinator; C symbols and Kconfig keep the `xzg_zigbee` / `XZG_ZIGBEE` prefix).
- Z-Stack and EZSP drivers, UART and TCP transports, device DB, interview, groups, diagnostics.
- ZCL handlers (common, Tuya, LUMI), device library client, MQTT, Home Assistant and HOMEd discovery, REST API.
- Host tests and a minimal example project.

# Changelog

All notable changes to this component are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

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

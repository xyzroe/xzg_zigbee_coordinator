# Zigbee device options (homed parity)

Option lookup works like homed (`device.cpp` loads the description `options`, then `options.json` user options win):

1. `d->options` = user options (persisted in devdb `opt`, edited via `POST /api/zigbee/device/options`
   `{"ieee":"…","options":{"key":value,"gone":null}}` (merge; `null` deletes) or the web tab **Options**),
   plus the generic scaling dividers the firmware detects itself for devices without a description.
2. the description `options` object (`GET /api/zigbee/device` returns it as `descOptions`).
3. While a frame from endpoint N is parsed (or an action for endpoint N is sent), `"<key>_<N>"` wins over `"<key>"`
   (homed stores endpoint-specific options as `<key>_<ep>`). Code: `zbh_opt()` in `handlers/handlers.c`.

All handlers read options only through `zbh_opt*()`, so every option below works the same for description
options and user options.

## Options → support

| Option (homed source) | Status | Notes |
|---|---|---|
| `<property>ResetTimeout` (device.cpp:486, updateEndpoints resetValue) | yes, **generic** | any state key; every report touching the key re-arms the timer (also when the value is unchanged); value falls back to homed `resetValue()`: `false`; `lumiData` → `occupancy`; `warning` → `sirenMode:"stop"`, `strobe:false`; `<…>ResetTimeout_<ep>` per endpoint. Restored true values re-arm after boot / option change. 32 timers. |
| `<key>_<ep>` endpoint options (device.cpp:293) | yes, generic | see lookup rule 3 |
| `energyDivider`, `ac/dcVoltageDivider`, `ac/dcCurrentDivider`, `ac/dcPowerDivider`, `frequencyDivider`, `humidityDivider` | yes | same defaults as homed properties/common.cpp |
| `temperatureOffsetDivider`, `hysteresisDivider` (thermostat) | yes | |
| `battery.undivided`, `illuminance.raw`, `pressure.unit:"mmHg"` | yes | |
| `invertCover`, `invertControls`, `softwareToggle`, `transitionTime` | yes | actions/properties |
| `tuyaDataPoints`, `tuyaCustomCommand`, `<name>.enum/min/max/type` | yes | Tuya DP mapping |
| `multiEp` (ours) | yes | force `_<ep>` key suffix |
| `retain`, `availability` (ours: `availTimeout`, s) | yes | MQTT retain / offline timeout; homed name `availability` (`availTimeout` kept as an alias) |
| expose options `unit/type/class/enum/min/max` | partly | passed to the web/discovery from the description; `round`, `icon`, `title`, `diagnostic`, `control`, `state`, `step` are HA-discovery concerns (stage "discovery") |
| `resetOnPowerOff` (properties/common.cpp Status) | yes | listed state keys are set to 0 when `status` turns `off` |
| `logicalType`, `powerSource` override (device.cpp:330) | yes | option wins over the node descriptor / Basic 0x0007 in the device JSON, battery checks and generic mode |
| `customAttributes` / `customCommands` (device.cpp:558-601: clusterId/attributeId/dataType/type/divider/offset/manufacturerCode/action/reporting), `_<ep>` variants | yes | `handlers/custom.c` (homed PropertiesCustom/ActionsCustom): bool/value/enum/time/string; command id = index in `option[key].enum`; `reporting` -> configure reporting |
| `pollInterval`, `pollInterval_<ep>` / `<…>Poll` (poll.h, device.cpp setupEndpoint/pollAttributes) | yes | key `q` of the description (dbgen, external HOMEd files); polls are read once after setup and every `pollInterval` s (fractions allowed) per endpoint, device option wins (`zb_glue.c` poll_tick) |
| `ikeaBattery`, `ikeaCover`, `ikeaRemote`, `tuyaMagic`, `tuyaDataQuery` (zigbee.cpp interviewQuirks, device.cpp:336) | yes | after bindings/reportings as homed (`interview_quirks`); firmware version = Basic SW build id compared like homed `checkVersion` (`zb_fw_version_cmp`); also the model/manufacturer quirks `lumi.switch.n3acn3` and `_TZ3000_xwh1e22x` |
| `light` capability lists (zigbee.cpp ColorCapabilities, device.cpp recognizeDevice) | yes | generic mode, mains devices: Color Control 0x400A read once, kept as device option `colorCapabilities_<ep>`; reportings colorXY or colorHS / colorTemperature, `light_<ep>` options `level/color/colorTemperature/colorMode`, HA color temperature only with bit 4 |
| `checkTransactionId` (zigbee.cpp parseAttribute) | yes | a frame with the same transaction id as the last one of that endpoint/cluster is not parsed again |
| `utcTime` (zigbee.cpp CMD_READ_ATTRIBUTES) | yes | device read requests are answered like homed: Time cluster 0x0000 UTC (+ zone with `utcTime`), 0x0002 zone, 0x0007 local time; other attributes unsupported |
| `skipAttributeRead` | no | homed reads the action attributes back after a command; our actions do not read back (the device reports), so the option has nothing to skip |
| `programType/programDataPoints/programTransitions/thermostatProgram` | yes | thermostat programs (`zbh_prog_*`) |
| `iasAlarm2`, `ptvo*` | yes | `properties_common.c`, `properties_ptvo.c` / `actions_ptvo.c` |
| LUMI `lumiData` on an endpoint array (homed `multiple`) | yes | the per-endpoint instance parses data point 0x0200 only, as `switchMode_<ep>` (dual switches) |
| basic application version (homed `version()`) | yes | read by the interview, kept as `ver` in the device record; LUMI FP1 data point 0x0066 = event below 50, else sensitivity |
| generic `*Offset` / `*Multiplier` / `*Scale` / `*Min/Max` clamp on any property | n/a | **homed has no such host-side mechanism**: `temperatureOffset`, `humidityOffset`, `pressureOffset` in homed descriptions are device attributes (exposes written to the device), handled as ordinary properties/actions. Host-side scaling in homed = the `*Divider` options above. Not invented here. |
| LUMI `actionResetTimeout` (ButtonAction → `hold`) | yes | press (`0`) arms the reset timer with the explicit value `hold`; a click within the timeout cancels it, the next report after `hold` becomes `release` (`properties_lumi.c`, `zbh_reset_set`) |

## Tests

`host_test/test_handlers.c`: `test_lumi_motion_golden` (real Aqara RTCGQ01LM frame, occupancy reset via timer),
`test_lumi_hold`, `test_generic_options` (vibration reset with per-endpoint timeout, `lumiData`/`warning` mappings, restore,
S60 voltage golden frame with description divider vs user `acVoltageDivider_1`).

## Supported handlers

All 92 property and 58 action handlers of the HOMEd registry (u236/homed-service-zigbee `property.cpp` /
`action.cpp`), with the same names. `tools/homed_handlers.txt` holds the registry list; `host_test/run_parity.sh` fails
when a name has no entry in a `zb_props_*[]` / `zb_actions_*[]` table (`--update` regenerates the list after a homed bump).

* `actions_common.c` actions: `status`, `level`, `coverStatus`, `coverPosition`, `thermostat`, `colorHS`, `colorXY`, `colorTemperature`, `occupancyTimeout`, `childLock`, `powerOnStatus`, `switchType`, `switchMode`, `fanMode`, `displayMode`, `thermostatProgram`, `iasWarning`
* `actions_lumi.c` actions: `lumiSwitchStatusMemory`, `lumiLightStatusMemory`, `lumiCoverPosition`, `lumiCoverStatus`, `lumiCoverStop`, `lumiBasicStatusMemory`, `lumiVibrationSensitivity`, `lumiOperationMode`, `lumiIndicatorMode`, `lumiSwitchMode`, `lumiLanguage`, `lumiPresenceSensor`, `lumiPetFeeder`, `lumiRadiatorThermostat`, `lumiElectricThermostat`, `lumiThermostatProgram`
* `actions_other.c` actions: `sonoffAlarm`, `sonoffThermostat`, `sonoffThermostatProgram`, `sonoffThreshold`, `yandexCommonSettings`, `yandexSwitchSettings`
* `actions_ptvo.c` actions: `ptvoChangePattern`, `ptvoCount`, `ptvoPattern`, `ptvoSerialData`
* `actions_tuya.c` actions: `tuyaDataPoints`, `tuyaPowerOnStatus`, `tuyaIndicatorMode`, `tuyaSwitchType`, `tuyaOperationMode`, `tuyaCoverMotor`, `tuyaDailyThermostatProgram`, `tuyaHolidayThermostatProgram`, `tuyaMoesThermostatProgram`, `tuyaLedController`, `tuyaCoverSwitch`, `tuyaLevel`, `tuyaThreshold`, `tuyaIRCode`, `tuyaIRLearn`
* `properties_common.c` properties: `batteryVoltage`, `batteryPercentage`, `deviceTemperature`, `status`, `level`, `analogInput`, `coverPosition`, `thermostat`, `colorHS`, `colorXY`, `colorTemperature`, `colorMode`, `illuminance`, `temperature`, `pressure`, `flow`, `humidity`, `occupancy`, `occupancyTimeout`, `moisture`, `co2`, `pm25`, `voc`, `energy`, `voltage`, `current`, `power`, `frequency`, `powerFactor`, `childLock`, `scene`, `statusAction`, `levelAction`, `coverAction`, `colorAction`, `powerOnStatus`, `switchType`, `switchMode`, `iasContact`, `iasGas`, `iasOccupancy`, `iasSmoke`, `iasWaterLeak`, `iasVibration`, `iasRain`, `iasAlarm`, `iasContolAction`, `iasWarning`, `fanMode`, `displayMode`
* `properties_lumi.c` properties: `lumiData`, `lumiButtonAction`, `lumiSwitchAction`, `lumiCover`, `lumiDimmerAction`, `lumiCubeRotation`, `lumiCubeMovement`, `lumiVibration`
* `properties_other.c` properties: `byunGasSensor`, `byunSmokeSensor`, `ikeaOccupancy`, `ikeaStatusAction`, `ikeaArrowAction`, `sonoffAlarm`, `sonoffThermostat`, `sonoffThreshold`, `yandexSettings`
* `properties_ptvo.c` properties: `ptvoChangePattern`, `ptvoWaterLeak`, `ptvoCO2`, `ptvoTemperature`, `ptvoCount`, `ptvoPattern`, `ptvoSwitchAction`, `ptvoButtonAction`, `ptvoSerialData`
* `properties_tuya.c` properties: `tuyaDataPoints`, `tuyaPowerOnStatus`, `tuyaIndicatorMode`, `tuyaSwitchType`, `tuyaButtonAction`, `tuyaCoverMotor`, `tuyaDailyThermostatProgram`, `tuyaHolidayThermostatProgram`, `tuyaMoesThermostatProgram`, `tuyaLedController`, `tuyaOperationMode`, `tuyaCoverSwitch`, `tuyaButtonScene`, `tuyaLevel`, `tuyaThreshold`, `tuyaIRCode`


## CI and publishing

The devices database **ddb** is built from HOMEd (`u236/homed-service-zigbee` + `u236/homed-common/expose.json`) plus
the own descriptions in `custom/` (docs/CUSTOM_DEVICES.md) by `.github/workflows/ddb.yml` and served as static files;
the firmware does not store it.

* **Triggers:** nightly cron (03:17 UTC), `workflow_dispatch`, push to `tools/**`, `custom/**`, `handlers/**`
  or the workflow. Feature-branch pushes only build + upload the artifact; nightly, dispatch (`publish`) and pushes to the
  default branch publish.
* **Upstream pin:** `tools/upstream.env` (`HOMED_ZIGBEE_SHA`). Dispatch input `upstream_ref`: empty = pinned sha,
  `branch` = head of `HOMED_ZIGBEE_BRANCH`, or any sha/branch. Repository variable `DDB_TRACK=branch` makes the
  nightly run follow the branch head.
* **Build:** `tools/dbci.py --upstream <homed-service-zigbee> --common <homed-common> --custom custom --out <db> --prev <previous db>`
  runs `dbgen.py` and `check_handlers.py` and writes `index.json`, `m/`, `d/`, `b1/` (format below), `meta.json` (schema,
  upstream and homed-common sha, models, custom count, generated, minFw, sizes, coverage), `coverage.json`, `report.md`.
  Deterministic: same input = same bytes (`generated`/`minFw` come from the upstream commit time, not the clock).
* **custom/:** HOMEd-format files added after the import; a custom model replaces the imported description of the same
  identity (exact manufacturer + model); invalid custom files fail the build (`dbgen.py --check` rules).
* **report.md** (also in the job summary): custom descriptions, new / changed / removed models vs the previous build,
  handler names unknown to the HOMEd registry, models not converted, firmware handler
  coverage (`check_handlers.py`: names in `zb_props_*[]`/`zb_actions_*[]` of `handlers/*.c` vs the `p`/`a` lists of
  every model), sizes. `check_handlers.py --db <db>` alone prints the unsupported names with use counts.
* **Fails (exit 1, nothing published)** on schema regressions: root `s` != 2 or changed vs the previous build, root not
  matching `m/*.json`, a manufacturer link to a missing `d/` file, unreferenced `d/` files, a `b1/` file missing, extra or not matching its `d/` file or over 16 KB (`ZB_LIB_MAX_BLOB`), unknown keys in a
  description, root over 8 KB, manufacturer file over 12 KB, description over 32 KB (`ZB_LIB_MAX_DESC`), model count
  dropping more than 20 % (`--max-drop`), errors in `custom/`.
* **Publishing:** the result is committed to branch `ddb` of this repository with `GITHUB_TOKEN` (`contents: write`).
  A commit is made only when `index.json`, `m/`, `d/`, `b1/`, `meta.json` or `coverage.json` change. Optional overrides:
  repository variables `DDB_REPO` / `DDB_BRANCH`, secret `DDB_TOKEN` (another repository).
* **Migration from `zigbee-db`:** `ddb` was created from `zigbee-db` (history kept); the first build there reads the
  previous build from the old `v2/` (diff), removes `v1/` and `v2/` and writes the root layout. `zigbee-db` is no longer
  updated and can be deleted once no device uses the old URL (current firmware rewrites a saved `.../zigbee-db` URL to
  `.../ddb` on load).
* **Local run / test:** `python3 tools/dbci.py --upstream ~/scratch/homed-zigbee-src --common ~/scratch/homed-common --out ~/xzg_development/ddb-local`,
  then `python3 tools/libserver.py --dir ~/xzg_development/ddb-local` (zbLibUrl = `http://<host>:8099`).
  Host tests: `host_test/run_dbci.sh` (determinism, diff, regression exit code, migration, custom priority + validator)
  and `host_test/run_libclient.sh` (the C client against libserver: cold cache <= 7 requests for 4 devices, warm cache
  1 request, external converters, cache of an older firmware, damaged / missing `b1/`, library without `b1/`), both in `host_test/run.sh`.
* **Firmware tables:** `library/zb_homed_tab.c` (HOMEd binding/reporting tables and expose.json metadata for the
  external converter) is generated with `python3 tools/dbgen.py --c-tables library/zb_homed_tab.c`; regenerate it when
  the upstream pin moves.

Build of d3a3898 (2026-12-12): 1215 models from 636 records / 21 files (261 exact, 954 wildcard): root 4896 B, 796
manufacturer files (average 59 B, max 6610 B = the wildcard group), 470 unique descriptions (max 28516 B), total 617 KB;
0 regressions; firmware covers every property/action of 916/1215 models (top gaps: tuyaCoverMotor 71,
tuyaDailyThermostatProgram 39, switchMode 35, tuyaOperationMode 24).

### Hosting

The library is served from the public branch `ddb` of https://github.com/xyzroe/xzg_zigbee_coordinator via `raw.githubusercontent.com` (no token needed).
Set `zbLibUrl = https://raw.githubusercontent.com/xyzroe/xzg_zigbee_coordinator/ddb` (no trailing slash, max 127 chars);
the client fetches `<zbLibUrl>/index.json`, `m/<hash>.json`, `b1/<hash>.xzd` (or `d/<hash>.json`).

### TLS, limits, cache

* `libclient.c` uses `esp_http_client` with `.crt_bundle_attach = esp_crt_bundle_attach` for every URL, so `https://`
  works with `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y` (default common bundle, set in the S3 build). raw.githubusercontent.com
  currently chains `*.github.io` -> Let's Encrypt YR2 -> Root YR -> **ISRG Root X1**, which is in the IDF common bundle
  (`cmn_crt_authorities.csv`); checked with `openssl s_client -CAfile <ISRG Root X1 from cacrt_all.pem>` -> verify OK.
  Not yet verified on the device itself.
* GitHub raw answers with a strong `ETag` and `Cache-Control: max-age=300`; the client sends `If-None-Match`
  (304 = cached copy kept). New content is visible up to ~5 min after a publish (CDN cache).
* Client limits (`zb_lib.h`): binary description ≤ 16 KB, JSON description ≤ 32 KB, root ≤ 8 KB, manufacturer file ≤ 12 KB; descriptions ≤ 256 KB /
  500 files LRU in `/fs_data/zb/lib` (joined devices pinned), manufacturer files ≤ 32 (least recently used removed), root
  refresh once per day, negative cache 24 h, max 1 request/s. No work buffer: each level allocates exactly its file
  (Content-Length / file size) and frees it before the next (the first-stage client held 64 KB during the index refresh). GitHub raw has no published
  rate limit for anonymous reads but throttles bursts; the 1 req/s gap and the ETag cache keep a device far below it.

## Format (manufacturer chain, schema 2)

The first stage had one index of every model hash (13.5 KB, one 64 KB buffer on the device) plus one file per model;
that layout is gone. The chain splits the lookup like HOMEd (`DeviceList::identityHandler`: manufacturerName + modelId,
aliases and Tuya swapped names as wildcards, see the dbgen docstring); all keys short, JSON compact and sorted, so a
build is byte-identical for the same input.

| level | path | content |
|---|---|---|
| 1 root | `index.json` | `{"s":2,"b":1,"u":<upstream sha>,"g":<generated>,"f":<minFw>,"c":<models>,"n":<manufacturers>,"m":"<hex6><hex6>…"}`; `m` = sorted top 24 bits of `fnv(lower(manufacturerName))`, a filter only (a false positive costs one 404); `b` = version of the binary descriptions (directory `b1/`), absent = JSON only |
| 2 manufacturer | `m/<fnv(lower(manufacturer))>.json` | `{"n":"<manufacturer>","l":{"<modelId>":"<content hash>",…}}`; model `""` = any model of this manufacturer (Tuya `_TZ…` names); manufacturer `""` (`811c9dc5.json`) = models valid for any manufacturer (aliases) |
| 3 description | `d/<fnv(file)>.json` | description without identity (it comes from the chain); content-addressed, shared by all models with the same description (1215 -> 470 files), never changes |
| 3 binary | `b1/<same hash>.xzd` | the same description in the [binary format](#binary-format-xzd1), 0.6 KB on average, max 4.9 KB; written by `tools/xzd.py`. Firmware up to v0.4.3 ignores `b` and reads `d/`; `s` stays 2 (a higher value would put that firmware into generic mode) |

Lookup on interview (`libclient.c`, same order as homed): external converters (docs/CUSTOM_DEVICES.md), then the
manufacturer file of `manufacturerName` -> exact model, else `""` (any model); then the wildcard group -> modelId. A
manufacturer not in the root is skipped without a request.
Cache in `/fs_data/zb/lib`: `root.json` (+`.etag`), `m_<hash>.json` (+`.etag`), descriptions as `<hash of the matched
manufacturer+model>.xzd` (binary form, contains the content hash; up to v0.4.3 `.json` + a side file `c<content hash>`). Revalidation: the root with
If-None-Match once a day; after a new root each cached manufacturer file once with If-None-Match (304 = kept); a
description is downloaded again only when its manufacturer file points to another content hash, and is checked against
that hash (integrity). Cold interview of a device = 3 requests (root shared), warm = 0 (root 304 once a day).
Cache of older firmware in the same directory: the old `index.json` is deleted on start, per-model files of the old
layout have an ETag side file (not `c<hash>`) and a `"s"` key, so they are downloaded again and replaced; root and
manufacturer files have the same format as before.

Which form is loaded (`desc_get()` in `libclient.c`):

| Firmware | Library | Description |
|---|---|---|
| up to v0.4.3 | with or without `b1/` | `d/`, as before |
| since v0.5.0 | `"b"` in the root | `b1/`; when the file is missing or damaged: `d/` |
| since v0.5.0 | no `"b"` (older mirror) | `d/`, converted on the device; the JSON tree must fit into the free memory (max 151 KB), else "not enough memory" in the log, generic mode, tried again after 1, 5, 30 minutes |

A cached `.json` of an older firmware is converted to `.xzd` on first use, without a request. After a downgrade the old
firmware ignores the `.xzd` files and downloads the JSON again.

| | first stage (per-model index, removed) | chain |
|---|---|---|
| index fetched by every device | 13504 B (all 1215 models) | root 4896 B + one manufacturer file (avg 59 B, max 6610 B) |
| description files / total | 1215 / 1.32 MB | 470 / 565 KB (+ 796 manufacturer files 47 KB, root 4.9 KB) |
| device work buffer | 64 KB while the index refreshes, 32.5 KB per fetch | none: allocation = file size (S60: 579 B + 2413 B) |
| requests, 4 devices cold / warm | 1 + up to 3 per device / 1 | 7 / 1 (`run_libclient.sh`) |

## Binary format (`XZD1`)

A description is kept in RAM as one binary block (`library/zb_blob.c`), never as a cJSON tree: the options of the
largest description (20-button FreePad) take 110 KB as a tree and 4.9 KB as a block; the average is 0.6 KB instead of
4.4 KB. Lists are complete (up to v0.4.3: 64 exposes / properties / actions, 32 bindings, 48 reportings).
Handlers and discovery read values in place (`zb_desc_*()`, `zb_val_*()` in `zb_lib.h`); JSON for the API and the HOMEd
definition is written directly from the block. A JSON description (`d/<hash>.json`, external converters, groups) is
converted on the device by `zb_blob_encode()`; `tools/xzd.py` is the same encoder and gives the same bytes.

Little endian, no padding, sections in this order:

| Section | Content |
|---|---|
| Header, 36 B | `"XZD1"`; u32 content hash of the source JSON (`fnv`, the name of `d/<hash>.json`); u16: number of strings, size of the string section, string id of the vendor `v`, string id of the text `d`, counts of exposes, properties, actions, bindings, reportings, polls, options, flags (bit 0 = `multi`); u32 CRC32 of the header without this field + everything behind it |
| Options | per key: u16 string id, u16 offset of the value in the value section |
| Strings | u16 offset per string, then the strings with NUL; every string is stored once |
| Lists | exposes, properties, actions: u8 endpoint, u16 string id; bindings: u8 endpoint, u16 cluster; reportings (14 B): u8 endpoint, u16 cluster, u16 attribute, u8 type, u16 min, u16 max, i32 change; polls: u8 endpoint, u16 cluster, u16 attribute |
| Values | tag byte + data, equal values are stored once |

| Tag | Value | Data |
|---|---|---|
| 0, 1, 2 | null, true, false | - |
| 3 | integer (32 bit) | zigzag varint (7 bits per byte, low bits first) |
| 4 | other number | IEEE 754 double |
| 5 | string | varint string id |
| 6 | array | varint count, then the members |
| 7 | object | varint count, then per member: varint string id of the key, the member |
| 8 | reference | u16 offset of a value stored earlier |

A member of up to 3 bytes is stored in place, a longer one as a reference. References point backwards only, so there are
no loops. `zb_blob_open()` checks the CRC, every offset, string id and count, at most 12 nested levels and 40000 values
once; the accessors need no checks after that. Limits of the format: 64 KB of strings, 64 KB of values, names up to 30
characters. A change that old readers cannot read (also a
new tag) needs a new magic, directory (`b2/` next to `b1/`) and value of `b`.

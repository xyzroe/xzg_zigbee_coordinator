# Own devices: custom descriptions and external converters

A device that is missing in HOMEd (or described wrongly there) gets a description **in the HOMEd format**: the same
JSON as `homed-service-zigbee/deploy/data/usr/share/homed-zigbee/*.json`. One file can be used two ways:

| | where | who sees it | priority |
|---|---|---|---|
| **custom/** in this repository (PR) | built into the **ddb** branch by `.github/workflows/ddb.yml` | every device with the default `zbLibUrl` | wins over the HOMEd import (same manufacturer + model) |
| **external converter** on the device | `<fs root>/external/*.json` (XZG: `/fs_data/zb/external/`) | this device only, also without a library URL | wins over ddb (homed `device/external`) |

## 1. Write the description

The file is an object `{"<manufacturerName>": [records]}`; each record describes models of that manufacturer:

```json
{
  "MyVendor":
  [
    {
      "description":    "MyVendor temperature and humidity sensor TH-01",
      "modelNames":     ["TH-01"],
      "properties":     ["batteryPercentage", "temperature", "humidity"],
      "bindings":       ["battery", "temperature", "humidity"],
      "reportings":     ["batteryPercentage", "temperature", "humidity"],
      "exposes":        ["battery", "temperature", "humidity"]
    }
  ]
}
```

Full example with a 2-endpoint relay: [custom-device.example.json](custom-device.example.json). Record keys (all
HOMEd ones, nothing of our own):

| key | meaning |
|---|---|
| `modelNames` | model ids (`modelId` of the Basic cluster), required |
| `description` | text shown in the UI (max 63 characters are kept) |
| `properties` / `actions` | HOMEd handler names (incoming attributes / commands you can send), e.g. `status`, `temperature`, `powerOnStatus` |
| `bindings` | binding names (`status`, `temperature`, ...) or cluster ids (numbers) |
| `reportings` | reporting names (`status`, `temperature`, ...) |
| `exposes` | what the device shows (switch, temperature, ...); type/unit/class come from homed-common `expose.json` |
| `options` | HOMEd options (dividers, `switch: "outlet"`, expose overrides `{"min":..,"max":..}`, `customAttributes`, ...); docs/ZIGBEE_LIBRARY.md lists what the firmware supports |
| `endpointId` | endpoint, or a list of endpoints (keys get the `_<ep>` suffix, as in HOMEd) |
| `polls`, `note` | accepted, not used by the firmware |

Manufacturer key: the `manufacturerName` the device reports. As in HOMEd, Tuya devices (`_TZ3000_…`, `_TZE200_…`,
`TS0601`, ...) are written under `"TUYA"` with the **manufacturer name** in `modelNames` (fallback: the model id);
`LUMI`, `EFEKTA`, `ORVIBO`, `IKEA of Sweden` aliases are mapped the same way (`zb_homed_identity()`). The handler
names must exist in HOMEd, and the firmware must implement them (`python3 tools/check_handlers.py` lists the gaps);
an unknown name is shown as a warning on the device page and the value stays generic.

## 2. Check it

```sh
python3 tools/dbgen.py --check my.json            # HOMEd sources at ~/scratch/homed-zigbee-src, else --homed-src DIR
```

The validator checks the structure, endpoint ids, name lengths (32 chars for manufacturer/model, 30 for handler names)
and that every property/action/binding/reporting name is a HOMEd handler with a table. Exit code 1 on errors.

## 3a. Add it to ddb (PR)

Put the file into `custom/` (any name; the name becomes the `vendor` of the description) and open a PR. The workflow
validates `custom/*.json` (a bad file fails the build), adds the models on top of the HOMEd import and lists them in
`report.md` ("Custom descriptions", `(replaces import)` when a HOMEd description of the same manufacturer + model was
replaced). After the merge the nightly / push build publishes it to the `ddb` branch; devices get it on the next
interview (the root is revalidated once a day, `GET /api/zigbee/lib?manuf=..&model=..` asks at once).

## 3b. Put it on the device (external converter)

```sh
curl -X POST --data-binary @my.json "http://<device>/fs/put?path=/fs_data/zb/external/my.json"
curl -X POST -d '{"ieee":"<ieee>"}' "http://<device>/api/zigbee/device/reinterview"     # or: Re-interview in the web UI
```

* Directory `<fs root>/external` (`zb_lib_cfg_t.ext`; created at start). Files `*.json`, name order, max
  `ZB_LIB_EXT_FILES` (16) files of max 32 KB each; the first file with a matching record wins, and all matching records
  of that file are merged (as HOMEd).
* Lookup order for every interview / library request: external files, then ddb (the cache, then the server).
  No network is needed: external files work with an empty `zbLibUrl`.
* No restart: the directory is checked before each library lookup; a new, changed or removed file drops the
  descriptions in RAM and the "missing" cache, and the next lookup (re-interview, `GET /api/zigbee/lib`, restart) uses
  it. A device that already holds a description gets the new one with its library-done event. The device JSON shows
  `"external": true` (as HOMEd).
* The device converts the HOMEd file itself (`library/zb_homed.c`, the same rules as `tools/dbgen.py`), with the
  binding / reporting tables and expose metadata of the pinned HOMEd version (`library/zb_homed_tab.c`, generated by
  `tools/dbgen.py --c-tables`).

## Limits

* Names over 30 characters are dropped; a file is max 32 KB. The lists have no length limit.
* The whole file is parsed for one lookup (about 5 times its size of free memory, checked before): on a board without PSRAM
  keep one model per file.
* A file change is detected by name, size and mtime; LittleFS without mtime support notices only name/size changes, so
  after an edit of the same size remove + put the file (or reboot).
* Not ported from HOMEd: `polls`, the GLEDOPTO GL-C-007 endpoint-layout model names, options listed as "no" in
  docs/ZIGBEE_LIBRARY.md.

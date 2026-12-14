# custom/ - own device descriptions for ddb

Every `*.json` here is a device library file in the **HOMEd format** (the same JSON as
`homed-service-zigbee/deploy/data/usr/share/homed-zigbee/*.json`). The ddb workflow adds them on top of the
HOMEd import; a model listed here replaces the imported description of the same manufacturer + model.

Check before a PR: `python3 tools/dbgen.py --check custom/<file>.json`. The same file works unchanged on a
device as an external converter (`<fs root>/zb/external/`). See [docs/CUSTOM_DEVICES.md](../docs/CUSTOM_DEVICES.md).

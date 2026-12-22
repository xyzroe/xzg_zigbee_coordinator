#!/bin/sh
# Host test of the ddb CI build (tools/dbci.py, dbgen.py, check_handlers.py): determinism, new/changed/removed
# detection, schema regression -> exit 1, migration from the old zigbee-db layout (v2/), custom/ descriptions
# (validator, custom wins over the HOMEd import).
# HOMED_SRC = homed-service-zigbee clone (default ~/scratch/homed-zigbee-src), HOMED_COMMON = homed-common.
set -e
DIR=$(cd "$(dirname "$0")" && pwd)
T="$DIR/../tools"
UP=${HOMED_SRC:-$HOME/scratch/homed-zigbee-src}
CM=${HOMED_COMMON:-$HOME/scratch/homed-common}
if [ -z "$(ls "$UP"/deploy/data/usr/share/homed-zigbee/*.json 2>/dev/null)" ]; then
  echo "dbci: SKIP (no homed-service-zigbee at $UP)"; exit 0
fi
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir "$W/nocustom"
run() { python3 "$T/dbci.py" --upstream "$UP" --common "$CM" "$@" > "$W/log" 2>&1; }
run --out "$W/a" --prev "$W/none" --custom "$W/nocustom"
run --out "$W/b" --prev "$W/none" --custom "$W/nocustom"
diff -r "$W/a" "$W/b" > /dev/null || { echo "dbci: FAIL not deterministic"; exit 1; }
[ ! -e "$W/a/v1" ] && [ ! -e "$W/a/v2" ] && [ -f "$W/a/index.json" ] || { echo "dbci: FAIL layout"; exit 1; }
# previous build: one model removed (-> new), one pointing elsewhere (-> changed), one extra (-> removed)
cp -R "$W/a" "$W/p"
python3 - "$W/p" <<'PY'
import glob, json, sys
fs = sorted(glob.glob(sys.argv[1] + "/m/*.json"))
for f, op in zip(fs[:3], ("drop", "edit", "add")):
    g = json.load(open(f)); k = sorted(g["l"])[0]
    if op == "drop": del g["l"][k]
    elif op == "edit": g["l"][k] = "00000000"
    else: g["l"]["zz-extra-model"] = g["l"][k]
    json.dump(g, open(f, "w"))
PY
python3 - "$W/a" "$T" <<'PY'
import glob, json, os, sys
sys.path.insert(0, sys.argv[2])
import xzd
a = sys.argv[1]
assert json.load(open(a + "/index.json"))["b"] == 1
d, b = sorted(glob.glob(a + "/d/*.json")), sorted(glob.glob(a + "/b1/*.xzd"))
assert [os.path.basename(x)[:8] for x in d] == [os.path.basename(x)[:8] for x in b]
assert all(open(y, "rb").read() == xzd.encode(open(x, "rb").read()) for x, y in zip(d, b))
PY
run --out "$W/c" --prev "$W/p" --custom "$W/nocustom"
grep -q ", 1 new / 1 changed / 1 removed," "$W/log" || { echo "dbci: FAIL diff"; cat "$W/log"; exit 1; }
grep -q "^## New models" "$W/c/report.md" && grep -q "^## Handler coverage" "$W/c/report.md"
# schema regression: previous root with another schema -> exit 1
sed 's/"s":2/"s":3/' "$W/a/index.json" > "$W/p/index.json"
if run --out "$W/d" --prev "$W/p" --custom "$W/nocustom"; then echo "dbci: FAIL schema change not detected"; exit 1; fi
grep -q "REGRESSION: schema changed" "$W/log"
# migration: previous build in the old zigbee-db layout (v1/ + v2/) -> diffed against v2/, old trees removed from --out
mkdir -p "$W/old/v1" && cp -R "$W/a/m" "$W/a/d" "$W/a/index.json" "$W/old/" && mkdir "$W/old/v2" && mv "$W/old/m" "$W/old/d" "$W/old/index.json" "$W/old/v2/"
echo '{}' > "$W/old/v1/index.json"
run --out "$W/old" --custom "$W/nocustom"
grep -q ", 0 new / 0 changed / 0 removed," "$W/log" && [ ! -e "$W/old/v1" ] && [ ! -e "$W/old/v2" ] && [ -f "$W/old/index.json" ] \
  || { echo "dbci: FAIL migration"; cat "$W/log"; exit 1; }
python3 -c "import json,sys; v=json.load(open(sys.argv[1]))['bytes']; assert v['root'] < 8192 and v['m_max'] < 12288 and v['descriptions'] > 300, v" "$W/a/meta.json"
python3 "$T/check_handlers.py" --db "$W/a" --json "$W/cov.json" > /dev/null
python3 -c "import json,sys; r=json.load(open(sys.argv[1])); assert r['firmware']['p']>40 and r['firmware']['a']>10 and r['descriptions']>1000" "$W/cov.json"
# custom/: the documented example and every file of custom/ validate; a custom model replaces the imported one (exact manufacturer + model)
python3 "$T/dbgen.py" --homed-src "$UP" --check "$DIR/../docs/custom-device.example.json" $(ls "$DIR/../custom"/*.json 2>/dev/null) > "$W/log" || { echo "dbci: FAIL custom examples"; cat "$W/log"; exit 1; }
mkdir "$W/cu"
printf '{"SONOFF":[{"description":"custom S60","modelNames":["S60ZBTPF","XZG-TEST-1"],"properties":["status"],"actions":["status"],"exposes":["switch"]}]}' > "$W/cu/my.json"
run --out "$W/e" --prev "$W/a" --custom "$W/cu"
grep -q ", 1 new / 1 changed / 0 removed," "$W/log" || { echo "dbci: FAIL custom priority"; cat "$W/log"; exit 1; }
python3 - "$W/e" <<'PY'
import json, sys
d = sys.argv[1]
fs = [json.load(open(f)) for f in __import__("glob").glob(d + "/m/*.json")]
g = [x for x in fs if x["n"] == "SONOFF"][0]
desc = json.load(open("%s/d/%s.json" % (d, g["l"]["S60ZBTPF"])))
assert desc["d"] == "custom S60" and desc["v"] == "my" and "XZG-TEST-1" in g["l"], desc
assert json.load(open(d + "/meta.json"))["custom"] == 2
PY
grep -q "S60ZBTPF (replaces import)" "$W/e/report.md"
# validator: bad files -> exit 1 with the reason
printf '{"X":[{"modelNames":["m"],"properties":["noSuchProperty"],"endpointId":0,"bogus":1}]}' > "$W/cu/bad.json"
if python3 "$T/dbgen.py" --homed-src "$UP" --check "$W/cu/bad.json" > "$W/log"; then echo "dbci: FAIL validator"; exit 1; fi
grep -q "noSuchProperty" "$W/log" && grep -q "endpointId" "$W/log" && grep -q "bogus" "$W/log"
if run --out "$W/f" --custom "$W/cu"; then echo "dbci: FAIL bad custom accepted"; exit 1; fi
echo "dbci: OK ($(python3 -c "import json;print(json.load(open('$W/a/meta.json'))['models'])") models, deterministic, diff + regression, migration from v2/, custom priority + validator, $(python3 -c "import json;v=json.load(open('$W/a/meta.json'))['bytes'];print('root %d B, %d manufacturers, max %d B'%(v['root'],v['manufacturers'],v['m_max']))"))"

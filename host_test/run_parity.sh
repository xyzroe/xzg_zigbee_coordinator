#!/bin/sh
# Handler parity with HOMEd: every name in tools/homed_handlers.txt must be in a zb_props_*/zb_actions_* table.
# --update regenerates the list from $HOMED_SRC (default ~/scratch/homed-zigbee-src) property.cpp / action.cpp.
set -e
DIR=$(cd "$(dirname "$0")/.." && pwd)
L="$DIR/tools/homed_handlers.txt"
if [ "$1" = "--update" ]; then
  UP=${HOMED_SRC:-$HOME/scratch/homed-zigbee-src}
  { sed -n '1,3p' "$L" | sed "1s/homed-service-zigbee [0-9a-f]*/homed-service-zigbee $(git -C "$UP" rev-parse --short HEAD)/"
    grep -ohE '\("[A-Za-z0-9]+Property"\)' "$UP/property.cpp" | sed -E 's/\("(.*)Property"\)/p \1/' | sort -u
    grep -ohE '\("[A-Za-z0-9]+Action"\)' "$UP/action.cpp" | sed -E 's/\("(.*)Action"\)/a \1/' | sort -u; } > "$L.new"
  mv "$L.new" "$L"
fi
python3 - "$DIR" "$L" <<'PY'
import sys
sys.path.insert(0, sys.argv[1] + "/tools")
import check_handlers
fw = check_handlers.firmware_names(sys.argv[1] + "/handlers")
want = {"p": set(), "a": set()}
for line in open(sys.argv[2], encoding="utf-8"):
    if line.strip() and not line.startswith("#"):
        k, n = line.split()
        want[k].add(n)
miss = ["%s %s" % (k, n) for k in "pa" for n in sorted(want[k] - fw[k])]
extra = ["%s %s" % (k, n) for k in "pa" for n in sorted(fw[k] - want[k])]
if extra:
    print("parity: note, not in the HOMEd list: " + ", ".join(extra))
if miss or not want["p"] or not want["a"]:
    sys.exit("parity: FAIL, HOMEd handlers missing in handlers/*.c: " + (", ".join(miss) or "empty list"))
print("parity: OK %d properties, %d actions" % (len(want["p"]), len(want["a"])))
PY

#!/bin/sh
# Host test of library/libclient.c against libserver.py serving a fresh dbgen.py build (ddb chain + external converters):
# cold cache = each level downloaded once (<= 7 requests), warm cache in a new process = 1 request (root 304).
# HOMED_SRC = homed-service-zigbee clone (default ~/scratch/homed-zigbee-src).
set -e
DIR=$(cd "$(dirname "$0")" && pwd)
T="$DIR/../tools"
UP=${HOMED_SRC:-$HOME/scratch/homed-zigbee-src}
SRC="$UP/deploy/data/usr/share/homed-zigbee"
[ -n "$(ls "$SRC"/*.json 2>/dev/null)" ] || { echo "libclient: SKIP (no homed-service-zigbee at $UP)"; exit 0; }
W=$(mktemp -d)
python3 "$T/dbgen.py" --src "$SRC" --out "$W/db" --quiet > /dev/null
PORT=$(python3 -c "import socket; s=socket.socket(); s.bind(('127.0.0.1',0)); print(s.getsockname()[1])")
python3 "$T/libserver.py" --dir "$W/db" --port "$PORT" > "$W/srv.log" 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null; rm -rf "$W"' EXIT
make -s -C "$DIR" libclient > /dev/null
sleep 1
run() { # <log> <cache> [mode]
    L="$W/$1.log"; C="$2"; shift 2 # relative cache dir: the client keeps 63 characters of the path
    LIB=http://127.0.0.1:$PORT "$DIR/build/test_libclient" "$C" "$@" > "$L" 2>&1 || { echo "libclient: FAIL $L"; cat "$L"; exit 1; }
}
files() { ls "$W/$1" | grep -c "^[0-9a-f]\{8\}\.$2\$" || true; }
cd "$W"
run cold cache
run warm cache warm
run wrong c5 wrong
grep -q "GET .*/d/" "$W/cold.log" && { echo "libclient: FAIL JSON downloaded although b1/ exists"; exit 1; }
[ "$(files cache xzd)" -ge 4 ] && [ "$(files cache json)" = 0 ] || { echo "libclient: FAIL cache files"; ls "$W/cache"; exit 1; }
# cache of an older firmware (<hash>.json + side file "c<content hash>"): converted without a request
python3 - "$W" <<'PY'
import glob, os, struct, sys
w = sys.argv[1]
os.makedirs(w + "/old")
for f in glob.glob(w + "/cache/*"):
    n = os.path.basename(f)
    b = open(f, "rb").read()
    if n.endswith(".xzd"):
        ch = "%08x" % struct.unpack_from("<I", b, 4)
        open(w + "/old/" + n[:8] + ".json", "wb").write(open(w + "/db/d/" + ch + ".json", "rb").read())
        open(w + "/old/" + n[:8] + ".json.etag", "w").write("c" + ch)
    else:
        open(w + "/old/" + n, "wb").write(b)
PY
run old old warm
[ "$(files old xzd)" -ge 3 ] || { echo "libclient: FAIL old cache not converted"; ls "$W/old"; exit 1; }
# damaged binary files, then none at all (404), then a library without "b": the JSON form is used
for f in "$W"/db/b1/*.xzd; do printf x | dd of="$f" bs=1 seek=40 conv=notrunc 2> /dev/null; done
run damaged c2 json
rm -r "$W/db/b1"
run missing c3 json
python3 - "$W/db/index.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1])); del r["b"]
open(sys.argv[1], "w").write(json.dumps(r, separators=(",", ":")))
PY
run json c4 json
grep -q "/b1/" "$W/json.log" && { echo "libclient: FAIL b1/ requested without \"b\""; exit 1; }
echo "libclient: OK ($(tail -1 "$W/cold.log"); $(tail -1 "$W/warm.log"); old cache, damaged / missing b1/, JSON-only library)"

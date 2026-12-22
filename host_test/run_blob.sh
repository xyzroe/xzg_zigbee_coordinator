#!/bin/sh
# Host test of the binary description (library/zb_blob.c) against tools/xzd.py and cJSON: the golden descriptions, and the
# whole library when a homed-service-zigbee clone ($HOMED_SRC, default ~/scratch/homed-zigbee-src) or $ZBDB (dbgen output) exists.
set -e
DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/.." && pwd)
[ -n "$CJSON" ] || CJSON="$ROOT/../../managed_components/espressif__cjson/cJSON/cJSON.c"
[ -f "$CJSON" ] || CJSON="$HOME/xzg_development/XZG_esp-idf/managed_components/espressif__cjson/cJSON/cJSON.c"
[ -f "$CJSON" ] || { echo "cJSON.c not found (set CJSON=/path/cJSON.c)"; exit 2; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir "$W/d"
cp "$DIR"/golden/*.desc.json "$W/d/"
cp "$DIR"/homed/lumi_sensor_motion.json "$DIR"/homed/s60zgbtpf.json "$W/d/"
SRC="${HOMED_SRC:-$HOME/scratch/homed-zigbee-src}/deploy/data/usr/share/homed-zigbee"
if [ -n "$ZBDB" ]; then
    cp "$ZBDB"/d/*.json "$W/d/"
elif [ -n "$(ls "$SRC"/*.json 2>/dev/null)" ]; then
    python3 "$ROOT/tools/dbgen.py" --src "$SRC" --out "$W/db" --quiet > /dev/null
    cp "$W"/db/d/*.json "$W/d/"
fi
python3 "$ROOT/tools/xzd.py" --out "$W/b" "$W"/d/*.json
INC="-I$DIR/stub -I$ROOT/include -I$(dirname "$CJSON")"
${CC:-cc} $INC -O1 -g -w -fsanitize=address,undefined -c -o "$W/cJSON.o" "$CJSON"
${CC:-cc} $INC -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -o "$W/test_blob" "$DIR/test_blob.c" \
    "$ROOT/library/zb_blob.c" "$ROOT/library/zb_fmt.c" "$W/cJSON.o" -lm
"$W/test_blob" "$W/b" "$W"/d/*.json

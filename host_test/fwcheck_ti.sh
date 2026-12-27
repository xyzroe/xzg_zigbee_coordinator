#!/bin/sh
# Offline dry run of the TI engine over every file of the XZG-MT TI manifest (owner: task-B).
# Usage: fwcheck_ti.sh [manifest.json] -> /tmp/zbfw-files/ti-report.txt
# Downloads are untrusted data: only fed to the HEX parser, never executed.
set -e
cd "$(dirname "$0")"
M=${1:-$HOME/xzg_development/zbfw/m/ti.json}
D=/tmp/zbfw-files/ti
R=/tmp/zbfw-files/ti-report.txt
CJ=${CJ:-$HOME/xzg_development/wt-ble-glue/managed_components/espressif__cjson/cJSON}
make -s CJ="$CJ" build/test_flash_ti >/dev/null
mkdir -p "$D"
python3 -I -c 'import json,sys
m=json.load(open(sys.argv[1]))
for t,chips in m.items():
  for chip,files in chips.items():
    for f,v in files.items(): print(t, chip, v["link"])' "$M" | while read -r t chip url; do
    mkdir -p "$D/$t/$chip"
    f="$D/$t/$chip/$(basename "$url")"
    [ -s "$f" ] || curl -sfL --max-time 120 -o "$f" "$url" || echo "download failed: $url" >&2
    printf '%s\t%s\t' "$t" "$chip"
    build/test_flash_ti --check "$f"
done > "$R"
echo "report: $R ($(wc -l < "$R") files)"

#!/bin/sh
# Offline dry run of the Gecko engine over every GBL of the XZG-MT SL manifest plus the MG24 / Dongle-LMG21 files
# of the XZG-MT fw_files tree (owner: task-C). Usage: fwcheck_sl.sh [manifest.json] -> /tmp/zbfw-files/sl-report.txt
# Columns: path kind family signed bl app err warn. Family EFR32S2@0x0 = MG21, EFR32S2@0x08000000 = MG24.
# Downloads are untrusted data: only fed to the GBL parser, never executed.
set -e
cd "$(dirname "$0")"
M=${1:-$HOME/xzg_development/zbfw/m/sl.json}
D=/tmp/zbfw-files/sl
R=/tmp/zbfw-files/sl-report.txt
CJ=${CJ:-$HOME/xzg_development/wt-ble-glue/managed_components/espressif__cjson/cJSON}
make -s CJ="$CJ" build/test_flash_gecko >/dev/null
mkdir -p "$D"
L=$D/.list
python3 -I -c 'import json,sys
def w(o):
  if isinstance(o,dict):
    if "link" in o: print(o["link"]); return
    for v in o.values(): w(v)
w(json.load(open(sys.argv[1])))' "$M" > "$L"
gh api "repos/xyzroe/XZG-MT/git/trees/fw_files?recursive=1" --jq '.tree[] | select(.type=="blob") | .path' |
    grep '^sl/' | grep -iE 'mg24|lmg21' | grep -iE '\.gbl$' | python3 -I -c 'import sys,urllib.parse
for p in sys.stdin: print("https://raw.githubusercontent.com/xyzroe/XZG-MT/fw_files/"+urllib.parse.quote(p.strip()))' >> "$L"
sort -u "$L" | while read -r url; do
    rel=$(printf '%s' "$url" | sed -e 's#^https://raw.githubusercontent.com/##' | python3 -I -c 'import sys,urllib.parse; print(urllib.parse.unquote(sys.stdin.read().strip()))')
    f="$D/$rel"
    mkdir -p "$(dirname "$f")"
    [ -s "$f" ] || curl -sfL --max-time 120 -o "$f" "$url" || echo "download failed: $url" >&2
    printf '%s\t' "$rel"
    build/test_flash_gecko --check "$f" || true
done > "$R"
echo "report: $R ($(wc -l < "$R") files, $(grep -c '	ok	' "$R") ok)"

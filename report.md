# Zigbee device library build

| | |
|---|---|
| upstream | u236/homed-service-zigbee `d3a3898fb488f0f8ca70c2610a22c506589db7cd` |
| homed-common | `63dfe2f4243c5f42aad445e208f2b1027fdff3c5` |
| generated (upstream commit time) | 2026-12-12T08:43:47Z |
| schema | 2 |
| models | 1215 (from 640 records, 21 HOMEd files; 2 custom) |
| exact / wildcard | 261 / 954 |
| sizes | root 4902 B, 796 manufacturer files avg 59 B / max 6610 B, 470 unique descriptions max 28516 B (binary: max 4932 B, total 284710 B), total 901671 B (limits 8192 / 12288 / 32768) |
| vs previous build | 0 new, 2 changed, 0 removed |
| schema regressions | none |

## Custom descriptions (custom/, win over the HOMEd import)

- */EFEKTA_Egony_Flower (replaces import)
- */Egony_Flower (replaces import)

## New models

none

## Changed models

- * / EFEKTA_Egony_Flower (57f71ec4)
- * / Egony_Flower (57f71ec4)

## Removed models

none

## Handler names unknown to the HOMEd registry

none

## Models not converted

- GLEDOPTO / GL-C-007-1ID: model id is synthesized by HOMEd from the endpoint layout, the device reports GL-C-007
- GLEDOPTO / GL-C-007-2ID: model id is synthesized by HOMEd from the endpoint layout, the device reports GL-C-007

## Handler coverage

Firmware tables: 92 properties, 58 actions. Descriptions with every property/action implemented: **1215 / 1215 (100.0 %)**.

### Unsupported properties: 0 names, 0 uses

none

### Unsupported actions: 0 names, 0 uses

none


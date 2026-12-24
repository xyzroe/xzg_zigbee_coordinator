# Zigbee OTA Upgrade server (cluster 0x0019)

The coordinator answers the OTA Upgrade cluster (ZCL spec 11.13) itself, for every radio backend: ZBOSS NCP,
Z-Stack and EZSP are NCP adapters, so the host builds the ZCL frames and the adapter only carries APS frames. All
adapters already register endpoint 1 with in-cluster 0x0019, so devices find the server by Match_Desc.

Files: `include/zb_ota.h` (API + image header parser), `core/ota_hdr.c` (parser), `core/ota.c` (server),
hooks in `src/zb_core.c` (`on_aps` → `zb_ota_on_zcl`, `tick` → `zb_ota_tick`). Test: `host_test/test_ota.c`.

## API (any task)
| Call | Effect |
|---|---|
| `zb_ota_query(ieee)` | Read Attributes 0x0002/0x0001/0x0008/0x0006 of the device's 0x0019 client (endpoint with 0x0019 in out clusters, else 1) + Image Notify (provokes Query Next Image, which also carries manuf/type/version). State `QUERYING`, back to `IDLE` on an answer or after 10 s. |
| `zb_ota_start(ieee, path, force)` | Opens the image file (header must start at offset 0), parses the header, state `WAIT_QUERY`. Errors: `ESP_ERR_NOT_FOUND` (file or device), `ESP_ERR_INVALID_ARG` (bad header, file shorter than `total_size`), `ESP_ERR_INVALID_STATE` (a session is running), `ESP_ERR_INVALID_VERSION` (known device manuf/type differ from the file and `force` is false). |
| `zb_ota_cancel()` | Running session: the next request from the device is answered with ABORT (0x95) → `CANCELLED`; in `WAIT_QUERY` at once. `ESP_ERR_INVALID_STATE` when nothing runs. |
| `zb_ota_get(&st)` | Snapshot of the single session (after a session the last state stays until the next query/start). |
| `zb_hook_ota(st)` (weak, application) | Core task, on every state change and every 1 % step. Must not block and must not call `zb_ota_*` (core lock is held). |

The path is chosen by the application (XZG: `/persist/zbota/<ieee>.ota`); the server only `fseek`/`fread`s it, one
64-byte block per request, the file stays open during the session (no buffer of the image size).

## Tuning (speed)
| Call | Effect |
|---|---|
| `zb_ota_set_tuning(&(zb_ota_tuning_t){.block_size, .min_block_period_ms})` | Kept across sessions, applies to the running one. `block_size` 8..`ZB_OTA_BLOCK_MAX` (64), else `ESP_ERR_INVALID_ARG`. Defaults 64 / 0. |
| `zb_ota_get_tuning(&t)` | Current values. |

Effective data size per response = min(`block_size`, Maximum Data Size of the device's request, bytes left).
`min_block_period_ms` > 0: a request that comes earlier than this after the last response is answered later by the 100 ms tick
(granularity 100 ms; one pending request, 14 B RAM; a device retry replaces it). The Minimum Block Period of the request
(field control bit 1) is honoured as well: the effective period is the larger of both. 0 = as fast as the device asks.
`zb_ota_status_t` shows `block_size`, `block_period_ms`, `bytes_per_s` (average since the first block) and `eta_s`.

Maximum per stack: **64 B data for ZBOSS NCP, Z-Stack MT and EZSP**. A response is 17 B header + data = 81 B APS payload, the
limit of one unfragmented APS frame with NWK security (about 82 B); more would be fragmented by the radio or rejected, so
`ZB_OTA_BLOCK_MAX` was not raised. Smaller blocks are only useful for weak links; the speed lever is the request rate of the device.

## Image Page Request (optional, default OFF)

`zb_ota_set_page(true)` / `zb_ota_get_page()` (kept across sessions; `zb_ota_tuning_t` and its setters are unchanged).
Status: `use_page` (setting) and `page_mode` (the device actually used page requests in this session and they were served).

- OFF: Image Page Request (0x04) is answered with a Default Response UNSUP_CLUSTER_COMMAND (0x81); devices fall back to Image Block Requests (HOMEd behaviour).
- ON: request parsed per ZCL 11.13.6.4 (field control, manuf, type, version, offset, Maximum Data Size, Page Size, Response Spacing [, IEEE if fc bit 0]).
  The server sends consecutive Image Block Responses (same TSN) from `offset` up to `offset + page_size` (capped at the file end: last short page),
  each `<= min(block_size, Maximum Data Size)`, the first at once, the next ones every `max(Response Spacing, min_block_period_ms)`.
  Driven by the 100 ms core tick: spacing below 100 ms sends the due blocks together (max 8 per tick). State: 7 fields, no malloc.
- A repeated page request restarts the burst from its offset; an Image Block Request stops the burst and is served on the normal (paced) block path.
- Cancel: the next due block is an ABORT response. Timeout: the session timeout runs from the last sent block, as for blocks.

## Protocol (HOMEd behaviour, `zigbee.cpp` otaControl / CLUSTER_OTA_UPGRADE)
```
IDLE --start--> WAIT_QUERY: Image Notify (unicast, payload type 0, jitter 100) now and every 15 s, 8 times -> FAILED 0x94
WAIT_QUERY --Query Next Image from the device--> TRANSFER: QNI rsp SUCCESS (manuf, type, file version, image size)
TRANSFER --Image Block Req--> Block rsp SUCCESS (offset, n = min(max_data, 64, left)); offset == size -> VERIFY
         --Image Page Req--> default rsp UNSUP_CLUSTER_COMMAND (device falls back to block requests)
         no request for 60 s (HOMEd OTA_UPGRADE_TIMEOUT) -> FAILED 0x94
VERIFY --Upgrade End status 0--> Upgrade End rsp (current time 0, upgrade time 0 = now) -> DONE, version re-read after 60 s
       --Upgrade End status != 0--> FAILED with that status (e.g. 0x96 INVALID_IMAGE, refused downgrade)
```
- Query Next Image while no session, from another device, or after cancel: rsp NO_IMAGE_AVAILABLE (0x98)
  (before this module nobody answered).
- Strict mode (HOMEd): the device's manuf/type must equal the file, and an **equal** version is skipped
  (NO_IMAGE → `FAILED` 0x98). A lower version (downgrade) is offered; the device decides.
- `force`: manuf/type/version are not checked; QNI, block and end responses echo the device's manuf/type so it
  accepts the image. The image itself is not altered.
- Image Block Req from another device, or for an offset past the end: Block rsp ABORT.
- Frames: frame control 0x19 (cluster specific, server→client, default response disabled), the request's TSN.
- Block size 64: 64 data + 17 header bytes fit ZBOSS NCP, Z-Stack MT and EZSP without APS fragmentation.
- Coordinator reboot mid transfer: no resume; the device times out and keeps its old firmware.

## Resources
`core/ota.c`: ~4.3 KB code (esp32s3, examples/minimal build), 80 B static RAM, block buffers (~170 B) on the core task stack,
one open `FILE` during a session.

## Not done (yet)
- Wait For Data (pacing is done by delaying the response).
- Re-query on device announce after DONE (only the 60 s timer).
- More than one session at a time.

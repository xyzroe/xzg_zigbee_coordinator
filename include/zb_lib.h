#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
// Device library client, see docs/ZIGBEE_INTERFACES.md §3 and docs/ZIGBEE_LIBRARY.md.
//
// Split (everything except libclient.c is IDF-free and covered by host_test):
//   include/zb_lib.h     - public API + data model (this file)
//   library/zb_fmt.c     - hash, root/manufacturer/description parser, warnings
//   library/zb_blob.c    - binary description: encoder, checked reader, JSON writer
//   library/zb_homed.c   - HOMEd library file -> description (external converters, docs/CUSTOM_DEVICES.md)
//   library/zb_lru.c     - LRU table, negative cache
//   library/zb_libcore.c - client state machine (cache, ETag, backoff), I/O through hooks
//   library/libclient.c  - ESP side: esp_http_client + crt bundle, LittleFS, zb_lib task

#define ZB_LIB_SCHEMA 2   // ddb layout the client speaks ("s" of the root): index.json -> m/<manuf>.json -> d/<content>.json
#define ZB_LIB_ROOT_HEX 6 // root: hex digits per manufacturer hash prefix
#define ZB_LIB_MAX_ROOT  (8 * 1024)        // max size of index.json
#define ZB_LIB_MAX_MANUF (12 * 1024)       // max size of one m/<hash>.json
#define ZB_LIB_MANUF_FILES 32              // cached manufacturer files (oldest removed)
#define ZB_LIB_CACHE_DIR   "/fs_data/zb/lib" // LittleFS is mounted at /fs_data; "/zb/lib" in §3.3
#define ZB_LIB_MAX_DESC    (32 * 1024)       // max size of one d/<hash>.json and of one external HOMEd file
#define ZB_LIB_EXT_FILES   16                // external HOMEd files read (docs/CUSTOM_DEVICES.md)
#define ZB_LIB_MAX_BLOB    (16 * 1024)       // max size of one b1/<hash>.xzd
#define ZB_LIB_MAX_BYTES   (256 * 1024)      // LRU limit, §3.3
#define ZB_LIB_MAX_FILES   500
#define ZB_LIB_NEG_TTL_S   (24u * 3600u)     // negative cache: 24 h
#define ZB_LIB_INDEX_TTL_S (24u * 3600u)     // index refresh: once per day
#define ZB_LIB_WARN_FAILS  2                 // index.json unusable this many times in a row: log warning
#define ZB_LIB_REQ_GAP_S   1u                // max 1 request/s
#define ZB_LIB_URL_MAX     127               // zbLibUrl[128]

// Field limits
#define ZB_LIB_MANUF_MAX 32
#define ZB_LIB_MODEL_MAX 32
#define ZB_LIB_TEXT_MAX  63
#define ZB_LIB_NAME_MAX  30 // handler / expose name; longer ones are dropped ("bad")
#define ZB_LIB_MAX_REF   64 // handler names of one endpoint, exposes of a group

enum { ZB_EXP, ZB_PROP, ZB_ACT }; // reference lists: exposes, properties, actions
typedef struct { uint8_t ep; const char *name; } zb_lib_ref_t;                     // (ep, name)
typedef struct { uint8_t ep; uint16_t c; } zb_lib_bind_t;                         // binding
typedef struct { uint8_t ep; uint16_t c, a; } zb_lib_poll_t;                     // poll: read attribute (homed PollObject)
typedef struct { uint8_t ep; uint16_t c, a; uint8_t t; uint16_t min, max; int32_t ch; } zb_lib_rep_t; // reporting

// Description of one manufacturer+model pair (shared per hash, refcounted). The data stays in the binary block it was
// loaded as (zb_blob.c, about 0.6 KB; a cJSON tree of the options took 4 KB on average and up to 110 KB); lists and
// options are read through the functions below. Strings returned point into the block.
typedef struct zb_desc {
  uint32_t hash, refs;            // hash = hash of the FILE (wildcard entries: see ZIGBEE_LIBRARY.md)
  const char *manuf, *model;      // identity matched in the chain; "" = wildcard
  const char *vendor, *text;      // "v", "d"
  const uint8_t *blob;
  uint32_t blob_len;
  uint16_t n_exp, n_prop, n_act, n_bind, n_rep, n_poll, n_opt; // "e", "p", "a", "b", "r", "q", "o"
  uint16_t bad;                   // converted from JSON: bit 0..5 = an item of that list was dropped (bad shape/long name)
  bool multi;                     // "ep" lists were expanded from an endpoint array (homed "multiple")
  bool external;                  // from an external converter file (zb_lib_cfg_t.ext), not from ddb
} zb_desc_t;

uint32_t zb_desc_crc(const zb_desc_t *d);                              // changes with the content
uint16_t zb_desc_n(const zb_desc_t *d, int kind);                       // entries of a reference list, 0 for d = NULL
zb_lib_ref_t zb_desc_ref(const zb_desc_t *d, int kind, uint16_t i);     // i < zb_desc_n()
bool zb_desc_has(const zb_desc_t *d, int kind, uint8_t ep, const char *name);
zb_lib_bind_t zb_desc_bind(const zb_desc_t *d, uint16_t i);             // i < n_bind
zb_lib_rep_t zb_desc_rep(const zb_desc_t *d, uint16_t i);
zb_lib_poll_t zb_desc_poll(const zb_desc_t *d, uint16_t i);

// Option values, read in place. Valid as long as the description.
typedef struct { const zb_desc_t *d; const uint8_t *p; } zb_val_t;
bool zb_desc_opt(const zb_desc_t *d, const char *key, zb_val_t *v);     // false = no such option (or d = NULL)
const char *zb_desc_opt_at(const zb_desc_t *d, uint16_t i, zb_val_t *v); // key of option i, NULL past the end
int zb_val_type(const zb_val_t *v);                                     // cJSON_NULL/True/False/Number/String/Array/Object
int zb_val_count(const zb_val_t *v);                                    // members of an array/object, else 0
bool zb_val_at(const zb_val_t *v, int i, zb_val_t *out, const char **key); // member i (key = NULL in an array)
bool zb_val_get(const zb_val_t *v, const char *key, zb_val_t *out);     // member of an object
const char *zb_val_str(const zb_val_t *v);                              // NULL unless a string
double zb_val_number(const zb_val_t *v);                                // 0 unless a number
cJSON *zb_val_json(const zb_val_t *v);                                  // copy as a cJSON tree (strings are references into the block)

// JSON text without a tree: counts (buf NULL), fills a buffer, or passes full buffers on (flush sets len = 0, false = stop)
typedef struct zb_out { char *buf; size_t cap, len, total; bool fail; bool (*flush)(struct zb_out *o); void *ctx; } zb_out_t;
void zb_out(zb_out_t *o, const char *s, size_t n);
void zb_out_raw(zb_out_t *o, const char *s);
void zb_out_str(zb_out_t *o, const char *s); // quoted, escaped
void zb_val_print(zb_out_t *o, const zb_val_t *v);

enum { ZB_FMT_OK = 0, ZB_FMT_E_ARG, ZB_FMT_E_JSON, ZB_FMT_E_SCHEMA, ZB_FMT_E_MISMATCH, ZB_FMT_E_NOMEM, ZB_FMT_E_FORMAT /* binary description damaged, too large or of another version */ };

// ---- hash / parser (zb_fmt.c) ----
uint32_t zb_lib_hash(const char *manuf, const char *model); // FNV-1a32(lower(manuf)+0x1f+model)
void zb_lib_hash_str(uint32_t hash, char out[9]);           // 8 lowercase hex chars + NUL
int zb_fmt_hash_parse(const char *s, uint32_t *out);        // 8 hex chars -> hash, else ZB_FMT_E_ARG
// chain (docs/ZIGBEE_LIBRARY.md "Format"): FNV-1a32(lower(manuf)); FNV-1a32 of a file body
uint32_t zb_lib_manuf_hash(const char *manuf);
uint32_t zb_lib_text_hash(const char *text, size_t len);
// The next two scan the text in place (no cJSON tree).
// index.json: number of manufacturers (0 = unusable or "s" != ZB_LIB_SCHEMA); *found = its prefix list has manuf_hash;
// *blob = "b", version of the binary descriptions (0 = JSON only). Any of the three may be NULL.
int zb_fmt_root_find(const char *json, size_t len, uint32_t manuf_hash, int *schema, bool *found, int *blob);
// m/<hash>.json: content hash of model ("" = any model of manuf) -> OK; E_MISMATCH = not listed or other
// manufacturer (hash collision); E_JSON
int zb_fmt_manuf_find(const char *json, size_t len, const char *manuf, const char *model, uint32_t *desc);
// heap a cJSON tree of this text takes on a 32-bit target (checked before a description is parsed)
size_t zb_fmt_tree_size(const char *json, size_t len);

// Parse a description (d/<hash>.json): manuf/model = the identity matched in the chain ("" = wildcard part, not
// both), copied into the result. Error codes in *err (if non-NULL): E_SCHEMA (a file of the dropped per-model
// layout, it carried "s"), E_ARG (no identity), E_JSON, E_NOMEM. Result has refs = 1.
zb_desc_t *zb_fmt_desc_parse(const char *json, size_t len, const char *manuf, const char *model, int *err);
void zb_fmt_desc_free(zb_desc_t *d); // only when refs == 1 (the callers use zb_lib_release)
// External converter: a HOMEd library file ({"<manufacturerName>":[{"modelNames":[..],..}]}) -> description of the
// device manuf/model (homed identityHandler + every matching record, converted like tools/dbgen.py).
// E_MISMATCH = no record for this device; vendor = "v" (file name without .json), may be NULL.
zb_desc_t *zb_homed_parse(const char *json, size_t len, const char *manuf, const char *model, const char *vendor, int *err);
// homed DeviceList::identityHandler: library key (manufacturer) and model name to look up
void zb_homed_identity(const char *manuf, const char *model, const char **key, const char **mdl);
// Description from a cJSON object of the same layout; src = content hash stored in the block
zb_desc_t *zb_fmt_desc_build(const cJSON *root, uint32_t src, const char *manuf, const char *model, int *err);
// Binary description (zb_fmt_alloc block, ownership passes also on failure). src: expected content hash, NULL = any.
zb_desc_t *zb_blob_open(void *blob, size_t len, const uint32_t *src, const char *manuf, const char *model, int *err);
// cJSON description -> block for zb_blob_open(); E_FORMAT = does not fit the format (64 KB of values, nesting)
uint8_t *zb_blob_encode(const cJSON *root, uint32_t src, size_t *len, uint16_t *bad, int *err);
// true when keys are suffixed "_<ep>" (homed "multiple" or more than one endpoint in "e"); the one rule for a device with
// a description: expose keys, state handlers, MQTT and discovery
bool zb_fmt_multi_ep(const zb_desc_t *d);
// writes name or name_<ep> into out, returns out
char *zb_fmt_key(char *out, size_t outlen, const char *name, uint8_t ep, bool multi);
// Names of list kind (0 = exp, 1 = prop, 2 = act) for which known() returns false, unique,
// comma-separated in out. Returns the number of unknown names.
typedef bool (*zb_lib_known_fn)(void *ctx, int kind, const char *name);
int zb_fmt_unknown(const zb_desc_t *d, int kind, zb_lib_known_fn known, void *ctx, char *out, size_t outlen);
// delay before the next retry after "fails" consecutive transport/server failures: 1 -> 5 -> 30 min
uint32_t zb_fmt_backoff_s(uint32_t fails);
// optional allocator of the library (default malloc/free); sizes are rounded up to 4
void *zb_fmt_alloc(size_t n);
void zb_fmt_free(void *p);
void zb_fmt_set_alloc(void *(*malloc_fn)(size_t), void (*free_fn)(void *));

// ---- LRU table / negative cache (zb_lru.c) ----
typedef struct { uint32_t hash; uint32_t atime; uint32_t checked; uint32_t size; } zb_lru_ent_t;
typedef struct { zb_lru_ent_t *e; uint16_t n, cap; } zb_lru_t;
void zb_lru_init(zb_lru_t *l, zb_lru_ent_t *storage, uint16_t cap);
int  zb_lru_find(const zb_lru_t *l, uint32_t hash);                          // index or -1
int  zb_lru_upsert(zb_lru_t *l, uint32_t hash, uint32_t size, uint32_t now); // index or -1 (full)
void zb_lru_remove(zb_lru_t *l, int idx);
void zb_lru_touch(zb_lru_t *l, int idx, uint32_t now);
uint32_t zb_lru_bytes(const zb_lru_t *l);
// least recently used entry whose hash is not in "pinned" (may be NULL); -1 when none
int  zb_lru_victim(const zb_lru_t *l, const uint32_t *pinned, size_t n_pinned);

typedef struct { uint32_t hash; uint32_t until; } zb_neg_ent_t;
typedef struct { zb_neg_ent_t *e; uint8_t n, cap; } zb_neg_t;
void zb_neg_init(zb_neg_t *n, zb_neg_ent_t *storage, uint8_t cap);
void zb_neg_add(zb_neg_t *n, uint32_t hash, uint32_t now); // replaces the oldest when full
bool zb_neg_has(const zb_neg_t *n, uint32_t hash, uint32_t now); // expired = absent
void zb_neg_clear(zb_neg_t *n);
// {"schema":1,"n":[["0a1b2c3d",1765540000],..]}; dump returns out, load returns the count (<0 = bad JSON)
char *zb_neg_dump(const zb_neg_t *n, char *out, size_t outlen);
int  zb_neg_load(zb_neg_t *n, const char *json, size_t len, uint32_t now);

// ---- client state machine (zb_libcore.c) ----
#define ZB_LIB_JOBS_MAX   24   // pending requests
#define ZB_LIB_RAM_MAX    48   // parsed descriptions kept in RAM; grows when all are used by devices (<= ZB_LIB_KEEP_MAX)
#define ZB_LIB_KEEP_MAX   400  // pinned hashes (= maxDevices, D10)
#define ZB_LIB_ETAG_MAX   39

// One GET, filled by the core, performed by io->http_get.
typedef struct {
  const char *url;            // full URL
  const char *etag;           // request If-None-Match, NULL = none
  char *body; size_t cap;     // buffer of the caller (status 200 only)
  size_t len;                 // out: body length
  char etag_out[ZB_LIB_ETAG_MAX + 1]; // out: ETag of the response, "" when absent
  int status;                 // out: HTTP status
} zb_lib_http_t;

typedef struct {
  void *ctx;
  // 0 = ok (status valid), <0 = transport error. Called without the lock.
  int (*http_get)(void *ctx, zb_lib_http_t *r);
  // names are relative to the cache dir. read: bytes, -1 missing, -2 larger than cap.
  int (*fs_read)(void *ctx, const char *name, char *buf, size_t cap);
  int (*fs_write)(void *ctx, const char *name, const char *buf, size_t len); // atomic, 0 = ok
  int (*fs_remove)(void *ctx, const char *name);                               // 0 ok, -1 missing
  // directory scan: first() then next() until NULL; returns "<hash>.json" entries only
  const char *(*fs_first)(void *ctx, uint32_t *size, uint32_t *mtime);
  const char *(*fs_next)(void *ctx, uint32_t *size, uint32_t *mtime);
  // guards the RAM table and the job list while another task calls request/get/release/keep;
  // never held during http_get and on_done. May be NULL (single task, host tests with threads).
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
  // Results, always called from the task that runs zb_libcore_poll(), lock released:
  //   ESP_OK                 d = description, borrowed: keep it with zb_lib_get()
  //   ESP_ERR_NOT_FOUND      404 or not in index -> negative cache 24 h, final
  //   ESP_ERR_NOT_SUPPORTED  root schema > ZB_LIB_SCHEMA (libraryIncompatible), final
  //   ESP_ERR_INVALID_STATE  no libUrl (generic mode), final
  //   ESP_ERR_INVALID_RESPONSE corrupt/oversized file, final
  //   other (timeout etc.)   server/network error: the request stays queued and is retried
  //                          with backoff 1 -> 5 -> 30 min; called again on every attempt
  void (*on_done)(uint32_t key, esp_err_t res, const zb_desc_t *d, void *ctx);
} zb_lib_io_t;

typedef struct zb_libcore zb_libcore_t;

typedef enum { ZB_LIB_COND_OFF, ZB_LIB_COND_OK, ZB_LIB_COND_ERROR, ZB_LIB_COND_NO_INDEX } zb_lib_cond_t; // "off"/"ok"/"error"/"noIndex" (the URL is no library)
typedef struct { zb_lib_cond_t cond; uint16_t cached; uint16_t neg; uint32_t reqs; int schema; int http; unsigned fails; } zb_lib_stat_t; // http: last status of index.json (0 = no answer), fails: in a row

// Allocates the core (zb_fmt_alloc), scans the cache dir, loads neg.json. NULL = no memory.
zb_libcore_t *zb_libcore_start(const zb_lib_io_t *io, const char *url, uint32_t now);
// Queue a request; manuf/model are copied (NULL/"" allowed). ESP_ERR_NO_MEM when the queue is full.
esp_err_t zb_libcore_request(zb_libcore_t *c, uint32_t hash, const char *manuf, const char *model);
// Does the work that is due: at most one HTTP request. Returns 1 when a request was made.
int zb_libcore_poll(zb_libcore_t *c, uint32_t now);
// seconds until the next poll() can do something
uint32_t zb_libcore_wait_s(const zb_libcore_t *c, uint32_t now);
void zb_libcore_set_url(zb_libcore_t *c, const char *url);
// hashes of joined devices: their files are never evicted (and unpinned files over the limit go now)
void zb_libcore_keep(zb_libcore_t *c, const uint32_t *hashes, size_t n);
const zb_desc_t *zb_libcore_get(zb_libcore_t *c, uint32_t key); // NULL unless in RAM; +1 ref
void zb_libcore_release(const zb_desc_t *d);
void zb_libcore_stat(zb_libcore_t *c, zb_lib_stat_t *st);
const char *zb_lib_cond_str(zb_lib_cond_t c);

// ---- ESP side (libclient.c) ----
typedef struct {
  const char *url;   // libUrl, "" or NULL = generic mode only (copied)
  const char *root;  // cache directory, NULL = ZB_LIB_CACHE_DIR (created when missing)
  const char *ext;   // external converters: directory of HOMEd *.json files, looked up before ddb; NULL = none
  void (*on_done)(uint32_t hash, esp_err_t res, const zb_desc_t *d, void *ctx); // see zb_lib_io_t
  void *ctx;
} zb_lib_cfg_t;

esp_err_t zb_lib_init(const zb_lib_cfg_t *cfg); // call once after LittleFS is mounted
void zb_lib_tick(void); // about every 100 ms: starts the zb_lib task when a job or the index is due. The task ends by itself when idle
void zb_lib_set_url(const char *url);              // live change of libUrl
void zb_lib_keep(const uint32_t *hashes, size_t n);
void zb_lib_status(zb_lib_stat_t *st);
uint32_t zb_lib_gen(void); // changes with a new URL and when a library works again: look up devices without a description again
esp_err_t zb_lib_request(uint32_t hash, const char *manuf, const char *model);
const zb_desc_t *zb_lib_get(uint32_t hash);
void zb_lib_hold(const zb_desc_t *d); // one more reference to a description in use
void zb_lib_release(const zb_desc_t *d);

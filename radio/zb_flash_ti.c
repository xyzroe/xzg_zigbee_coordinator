// TI ROM BSL writer + Intel HEX / CCFG check (owner: task-B). STUB: replace the bodies, keep the engine symbol.
#include "zb_flash_int.h"

typedef struct {
    int dummy;
} st_t;

static int begin(zb_flash_t *j) { return zb_flash_fail(j, "ti: not implemented"); }
static int feed(zb_flash_t *j, const uint8_t *d, size_t n) { return zb_flash_fail(j, "ti: not implemented"); }
static int end(zb_flash_t *j, bool abort) { return -1; }

const zb_flash_engine_t zb_flash_ti = {sizeof(st_t), begin, feed, end};

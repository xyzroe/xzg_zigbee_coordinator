// Host test: zb_lend_begin() hands the negotiated EZSP version to the borrower (zb_radio_cmd_t.ezsp_ver), leaves it 0
// for other radios, refuses a second loan and an adapter without a raw command path.
#include <stdio.h>
#include "zb_lend.h"
#include "zb_adapter.h"
#include "zb_core.h"

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static int f_cmd(uint16_t id, const uint8_t *pl, uint8_t n, uint8_t *rsp, size_t max, int t) { return 0; }
static uint8_t f_ver(void) { return 13; }
const zb_adapter_ops_t zb_adapter_ezsp = {.name = "ezsp", .cmd = f_cmd, .proto_ver = f_ver};
const zb_adapter_ops_t zb_adapter_zstack = {.name = "zstack", .cmd = f_cmd};
const zb_adapter_ops_t zb_adapter_zboss = {.name = "zboss"};
static const zb_adapter_ops_t *s_a;
const zb_adapter_ops_t *zb_core_adapter(void) { return s_a; }

int main(void)
{
    zb_radio_cmd_t r;
    s_a = &zb_adapter_ezsp;
    CHECK(!zb_lend_active());
    CHECK(zb_lend_begin(&r) == 0);
    CHECK(zb_lend_active()); // the core postpones an adapter restart meanwhile
    CHECK(r.ezsp_ver == 13);
    CHECK(zb_lend_begin(&r) == -2);
    zb_lend_end();
    CHECK(!zb_lend_active());
    s_a = &zb_adapter_zstack;
    r.ezsp_ver = 77;
    CHECK(zb_lend_begin(&r) == 0);
    CHECK(r.ezsp_ver == 0);
    zb_lend_end();
    s_a = &zb_adapter_zboss;
    CHECK(zb_lend_begin(&r) == -1);
    s_a = NULL;
    CHECK(zb_lend_begin(&r) == -1);
    printf("test_lend: %d/%d ok\n", checks - fails, checks);
    return fails != 0;
}

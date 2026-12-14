// Host tests: ZBOSS NCP framing (CRC8/CRC16, LL parser, resync), HL split, ZDO/APS conversions.
// Fixtures: frames the esp-coordinator firmware sends verbatim (boot ACK + NCP_RESET boot-ready response).
#include <stdio.h>
#include <string.h>
#include "zboss_frame.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

static const uint8_t BOOT_ACK[] = {0xDE, 0xAD, 0x05, 0x00, 0x06, 0x01, 0x8F};
static const uint8_t BOOT_READY[] = {0xDE, 0xAD, 0x0E, 0x00, 0x06, 0xC0, 0x5D, 0x50, 0xD4,
                                     0x00, 0x01, 0x02, 0x00, 0xFF, 0x00, 0x00};

typedef struct {
    int n;
    zbs_ll_t f[8];
    uint8_t body[8][ZBS_MAX_FRAME];
} sink_t;

static void cb(const zbs_ll_t *f, void *arg)
{
    sink_t *s = arg;
    if (s->n >= 8)
        return;
    s->f[s->n] = *f;
    if (f->len)
        memcpy(s->body[s->n], f->body, f->len);
    s->f[s->n].body = s->body[s->n];
    s->n++;
}

static void test_crc(void)
{
    CHECK(zbs_crc8(BOOT_ACK + 2, 4) == 0x8F);
    CHECK(zbs_crc8(BOOT_READY + 2, 4) == 0x5D);
    CHECK(zbs_crc16(BOOT_READY + 9, 7) == 0xD450);
    // spec table entries: crc16 table[1] = 0x1189, table[0x80] = 0x8408
    uint8_t one = 1, x80 = 0x80;
    CHECK(zbs_crc16(&one, 1) == 0x1189);
    CHECK(zbs_crc16(&x80, 1) == 0x8408);
}

static void test_build(void)
{
    uint8_t ack[8];
    CHECK(zbs_build_ack(0, ack) == 7 && !memcmp(ack, BOOT_ACK, 7));
    zbs_build_ack(2, ack);
    CHECK(ack[5] == 0x21 && ack[6] == zbs_crc8(ack + 2, 4));
    // GET_MODULE_VERSION, seq 1, tsn 7: len = 5 + 2 + 5 = 12 (homed: data + 12)
    uint8_t w[64];
    size_t n = zbs_build_request(1, false, ZBS_GET_MODULE_VERSION, 7, NULL, 0, w, sizeof(w));
    CHECK(n == 14 && w[2] == 12 && w[3] == 0 && w[4] == 6 && w[5] == 0xC4);
    CHECK(w[9] == 0 && w[10] == 0 && w[11] == 1 && w[12] == 0 && w[13] == 7);
    n = zbs_build_request(3, true, ZBS_NCP_RESET, 0, (const uint8_t *)"\x02", 1, w, sizeof(w));
    CHECK(n == 15 && w[5] == (0xC0 | 0x0C | 0x02) && w[14] == 2);
    CHECK(zbs_build_request(0, false, 1, 0, w, 60, w, 20) == 0); // too small
    // round trip through the parser
    sink_t s = {0};
    zbs_parser_t p;
    zbs_parser_reset(&p);
    n = zbs_build_request(2, false, ZBS_SET_PAN_ID, 9, (const uint8_t *)"\x34\x12", 2, w, sizeof(w));
    zbs_parser_feed(&p, w, n, cb, &s);
    zbs_hl_t h;
    CHECK(s.n == 1 && s.f[0].flags == 0xC8 && zbs_hl_parse(s.body[0], s.f[0].len, &h));
    CHECK(h.type == ZBS_TYPE_REQUEST && h.cmd == ZBS_SET_PAN_ID && h.tsn == 9 && h.len == 2 && h.data[0] == 0x34);
}

static void test_parser(void)
{
    sink_t s = {0};
    zbs_parser_t p;
    zbs_parser_reset(&p);
    // garbage + ESP boot banner + boot ACK + boot frame split byte by byte
    const char *g = "\x01\xDE\x02rst:0x1 ESP-ROM:esp32h2-20221101\r\n";
    zbs_parser_feed(&p, (const uint8_t *)g, strlen(g), cb, &s);
    CHECK(p.esp_rom == 1 && s.n == 0);
    zbs_parser_feed(&p, BOOT_ACK, sizeof(BOOT_ACK), cb, &s);
    for (size_t i = 0; i < sizeof(BOOT_READY); i++)
        zbs_parser_feed(&p, BOOT_READY + i, 1, cb, &s);
    CHECK(s.n == 2 && (s.f[0].flags & ZBS_FLAG_ACK) && s.f[0].len == 0);
    zbs_hl_t h;
    CHECK(s.f[1].len == 7 && zbs_hl_parse(s.body[1], s.f[1].len, &h));
    CHECK(h.type == ZBS_TYPE_RESPONSE && h.cmd == ZBS_NCP_RESET && h.tsn == 0xFF && h.status == 0 && h.len == 0);
    // corrupted body CRC: dropped, next frame still found
    uint8_t bad[sizeof(BOOT_READY)];
    memcpy(bad, BOOT_READY, sizeof(bad));
    bad[12] ^= 0x10;
    s.n = 0;
    zbs_parser_feed(&p, bad, sizeof(bad), cb, &s);
    zbs_parser_feed(&p, BOOT_READY, sizeof(BOOT_READY), cb, &s);
    CHECK(s.n == 1 && p.crc_err == 1);
    // bad header CRC + false 0xDE inside garbage
    memcpy(bad, BOOT_READY, sizeof(bad));
    bad[6] ^= 1;
    s.n = 0;
    zbs_parser_feed(&p, bad, sizeof(bad), cb, &s);
    zbs_parser_feed(&p, (const uint8_t *)"\xDE\x01\xDE", 3, cb, &s);
    zbs_parser_feed(&p, BOOT_READY, sizeof(BOOT_READY), cb, &s);
    CHECK(s.n == 1 && p.hdr_crc_err == 1);
    // two frames in one chunk
    uint8_t two[32];
    memcpy(two, BOOT_ACK, 7);
    memcpy(two + 7, BOOT_READY, sizeof(BOOT_READY));
    s.n = 0;
    zbs_parser_feed(&p, two, 7 + sizeof(BOOT_READY), cb, &s);
    CHECK(s.n == 2 && p.n == 0);
    // oversize length: resync
    uint8_t big[7] = {0xDE, 0xAD, 0xFF, 0x7F, 0x06, 0xC0, 0};
    big[6] = zbs_crc8(big + 2, 4);
    s.n = 0;
    zbs_parser_feed(&p, big, 7, cb, &s);
    zbs_parser_feed(&p, BOOT_READY, sizeof(BOOT_READY), cb, &s);
    CHECK(s.n == 1 && p.oversize == 1);
}

static void test_zdo(void)
{
    uint8_t a[32], o[64];
    uint16_t cmd = 0, cl = 0;
    // Node_Desc_req to 0x1234
    CHECK(zbs_zdo_request(0x1234, 0x0002, (const uint8_t *)"\x34\x12", 2, &cmd, a, sizeof(a)) == 2 &&
          cmd == ZBS_ZDO_NODE_DESC_REQ && a[0] == 0x34);
    // IEEE_addr_req
    CHECK(zbs_zdo_request(0xFFFD, 0x0001, (const uint8_t *)"\x34\x12\x00\x00", 4, &cmd, a, sizeof(a)) == 6 &&
          cmd == ZBS_ZDO_IEEE_ADDR_REQ && a[0] == 0xFD && a[1] == 0xFF && a[2] == 0x34);
    // Bind_req unicast to coordinator ieee, ep 1
    uint8_t b[21] = {1, 2, 3, 4, 5, 6, 7, 8, 1, 0x06, 0x00, 0x03, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 1};
    CHECK(zbs_zdo_request(0x4321, 0x0021, b, 21, &cmd, a, sizeof(a)) == 23 && cmd == ZBS_ZDO_BIND_REQ);
    CHECK(a[0] == 0x21 && a[1] == 0x43 && a[2] == 1 && a[10] == 1 && a[11] == 0x06 && a[13] == 3 && a[14] == 0x11 &&
          a[22] == 1);
    // group bind: 16-bit group in the 8-byte field, endpoint 0
    uint8_t g[14] = {1, 2, 3, 4, 5, 6, 7, 8, 1, 0x06, 0x00, 0x01, 0x05, 0x00};
    CHECK(zbs_zdo_request(0x4321, 0x0022, g, 14, &cmd, a, sizeof(a)) == 23 && cmd == ZBS_ZDO_UNBIND_REQ);
    CHECK(a[13] == 1 && a[14] == 5 && a[15] == 0 && a[21] == 0 && a[22] == 0);
    CHECK(zbs_zdo_request(0, 0x0031, (const uint8_t *)"\x03", 1, &cmd, a, sizeof(a)) == 3 &&
          cmd == ZBS_ZDO_MGMT_LQI_REQ && a[2] == 3);
    CHECK(zbs_zdo_request(0, 0x0038, b, 5, &cmd, a, sizeof(a)) == 0); // no ZBOSS command
    // Active_EP response (esp-coordinator layout): status cnt eps nwk -> status nwk cnt eps
    size_t n = zbs_zdo_response(ZBS_ZDO_ACTIVE_EP_REQ, 0, (const uint8_t *)"\x02\x01\xF2\x34\x12", 5, 0x1234, &cl, o,
                                sizeof(o));
    CHECK(n == 6 && cl == 0x8005 && !memcmp(o, "\x00\x34\x12\x02\x01\xF2", 6));
    // Simple_Desc response: ep1 HA on/off light, in {0000,0006}, out {0019}, nwk at the end
    const uint8_t sd[] = {1, 0x04, 0x01, 0x00, 0x01, 1, 2, 1, 0x00, 0x00, 0x06, 0x00, 0x19, 0x00, 0x34, 0x12};
    n = zbs_zdo_response(ZBS_ZDO_SIMPLE_DESC_REQ, 0, sd, sizeof(sd), 0x1234, &cl, o, sizeof(o));
    const uint8_t sdw[] = {0, 0x34, 0x12, 14, 1, 0x04, 0x01, 0x00, 0x01, 1, 2, 0x00, 0x00, 0x06, 0x00, 1, 0x19, 0x00};
    CHECK(cl == 0x8004 && n == sizeof(sdw) && !memcmp(o, sdw, n));
    // Node_Desc response: desc13 nwk2 -> nwk2 desc13
    const uint8_t nd[] = {0x01, 0x40, 0x8e, 0x5f, 0x11, 0x52, 0x52, 0x00, 0x00, 0x2c, 0x52, 0x00, 0x00, 0x34, 0x12};
    n = zbs_zdo_response(ZBS_ZDO_NODE_DESC_REQ, 0, nd, sizeof(nd), 0x1234, &cl, o, sizeof(o));
    CHECK(n == 16 && cl == 0x8002 && o[1] == 0x34 && o[3] == 0x01 && o[6] == 0x5f && o[7] == 0x11);
    // failure: status + nwk only
    n = zbs_zdo_response(ZBS_ZDO_NODE_DESC_REQ, 0x81, NULL, 0, 0x1234, &cl, o, sizeof(o));
    CHECK(n == 3 && o[0] == 0x81 && o[1] == 0x34);
    n = zbs_zdo_response(ZBS_ZDO_BIND_REQ, 0, NULL, 0, 0x1234, &cl, o, sizeof(o));
    CHECK(n == 1 && cl == 0x8021);
    // IEEE_addr response passes through
    const uint8_t ia[] = {8, 7, 6, 5, 4, 3, 2, 1, 0x34, 0x12};
    n = zbs_zdo_response(ZBS_ZDO_IEEE_ADDR_REQ, 0, ia, sizeof(ia), 0x1234, &cl, o, sizeof(o));
    CHECK(n == 11 && cl == 0x8001 && o[1] == 8 && o[10] == 0x12);
    CHECK(zbs_zdo_response(ZBS_APSDE_DATA_REQ, 0, ia, 2, 0, &cl, o, sizeof(o)) == 0);
}

static void test_aps(void)
{
    uint8_t o[64];
    const uint8_t zcl[] = {0x01, 0x05, 0x01};
    size_t n = zbs_aps_request(0x1234, 2, 0x0104, 0x0006, 1, 1, 3, 0x04, zcl, 3, o, sizeof(o));
    CHECK(n == 27 && o[0] == 0x15 && o[1] == 3 && o[3] == 0x34 && o[4] == 0x12 && o[10] == 0);
    CHECK(o[11] == 0x04 && o[12] == 0x01 && o[13] == 0x06 && o[15] == 1 && o[16] == 1 && o[17] == 3 && o[18] == 2 &&
          o[19] == 4 && o[24] == 0x01 && o[26] == 0x01);
    CHECK(zbs_aps_request(1, 2, 0, 0, 0, 0, 0, 0, zcl, 250, o, sizeof(o)) == 0);
    // data indication: on/off attribute report from 0x1234 ep 1 -> ep 1, lqi 200
    uint8_t ind[24 + 5] = {0, 5, 0, 0x00, 0x34, 0x12, 0x00, 0x00, 0, 0, 1, 1, 0x06, 0x00, 0x04, 0x01,
                           7, 0x34, 0x12, 0, 0, 200, 0xC4, 0, 0x18, 0x01, 0x0A, 0x00, 0x00};
    zbs_data_ind_t d;
    CHECK(zbs_parse_data_ind(ind, sizeof(ind), &d));
    CHECK(d.src == 0x1234 && d.cluster == 6 && d.profile == 0x0104 && d.lqi == 200 && d.rssi == -60 && d.len == 5 &&
          d.msg[0] == 0x18);
    CHECK(!zbs_parse_data_ind(ind, sizeof(ind) - 1, &d));
}

int main(void)
{
    test_crc();
    test_build();
    test_parser();
    test_zdo();
    test_aps();
    printf("test_zboss: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}

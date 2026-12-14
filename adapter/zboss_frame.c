// ZBOSS NCP Serial Protocol framing and payload conversion. See zboss_frame.h.
// CRC tables from the protocol spec (identical in homed zboss.cpp and esp-coordinator utils.cpp).
#include "zboss_frame.h"
#include <string.h>

static const uint8_t crc8_tab[256] = {
    0xea, 0xd4, 0x96, 0xa8, 0x12, 0x2c, 0x6e, 0x50, 0x7f, 0x41, 0x03, 0x3d, 0x87, 0xb9, 0xfb, 0xc5, 0xa5, 0x9b, 0xd9, 0xe7,
    0x5d, 0x63, 0x21, 0x1f, 0x30, 0x0e, 0x4c, 0x72, 0xc8, 0xf6, 0xb4, 0x8a, 0x74, 0x4a, 0x08, 0x36, 0x8c, 0xb2, 0xf0, 0xce,
    0xe1, 0xdf, 0x9d, 0xa3, 0x19, 0x27, 0x65, 0x5b, 0x3b, 0x05, 0x47, 0x79, 0xc3, 0xfd, 0xbf, 0x81, 0xae, 0x90, 0xd2, 0xec,
    0x56, 0x68, 0x2a, 0x14, 0xb3, 0x8d, 0xcf, 0xf1, 0x4b, 0x75, 0x37, 0x09, 0x26, 0x18, 0x5a, 0x64, 0xde, 0xe0, 0xa2, 0x9c,
    0xfc, 0xc2, 0x80, 0xbe, 0x04, 0x3a, 0x78, 0x46, 0x69, 0x57, 0x15, 0x2b, 0x91, 0xaf, 0xed, 0xd3, 0x2d, 0x13, 0x51, 0x6f,
    0xd5, 0xeb, 0xa9, 0x97, 0xb8, 0x86, 0xc4, 0xfa, 0x40, 0x7e, 0x3c, 0x02, 0x62, 0x5c, 0x1e, 0x20, 0x9a, 0xa4, 0xe6, 0xd8,
    0xf7, 0xc9, 0x8b, 0xb5, 0x0f, 0x31, 0x73, 0x4d, 0x58, 0x66, 0x24, 0x1a, 0xa0, 0x9e, 0xdc, 0xe2, 0xcd, 0xf3, 0xb1, 0x8f,
    0x35, 0x0b, 0x49, 0x77, 0x17, 0x29, 0x6b, 0x55, 0xef, 0xd1, 0x93, 0xad, 0x82, 0xbc, 0xfe, 0xc0, 0x7a, 0x44, 0x06, 0x38,
    0xc6, 0xf8, 0xba, 0x84, 0x3e, 0x00, 0x42, 0x7c, 0x53, 0x6d, 0x2f, 0x11, 0xab, 0x95, 0xd7, 0xe9, 0x89, 0xb7, 0xf5, 0xcb,
    0x71, 0x4f, 0x0d, 0x33, 0x1c, 0x22, 0x60, 0x5e, 0xe4, 0xda, 0x98, 0xa6, 0x01, 0x3f, 0x7d, 0x43, 0xf9, 0xc7, 0x85, 0xbb,
    0x94, 0xaa, 0xe8, 0xd6, 0x6c, 0x52, 0x10, 0x2e, 0x4e, 0x70, 0x32, 0x0c, 0xb6, 0x88, 0xca, 0xf4, 0xdb, 0xe5, 0xa7, 0x99,
    0x23, 0x1d, 0x5f, 0x61, 0x9f, 0xa1, 0xe3, 0xdd, 0x67, 0x59, 0x1b, 0x25, 0x0a, 0x34, 0x76, 0x48, 0xf2, 0xcc, 0x8e, 0xb0,
    0xd0, 0xee, 0xac, 0x92, 0x28, 0x16, 0x54, 0x6a, 0x45, 0x7b, 0x39, 0x07, 0xbd, 0x83, 0xc1, 0xff};

uint8_t zbs_crc8(const uint8_t *d, size_t n)
{
    uint8_t c = 0;
    while (n--)
        c = crc8_tab[c ^ *d++];
    return c;
}

// reflected CRC-16/CCITT (poly 0x8408, init 0): same values as the 256-entry spec table
uint16_t zbs_crc16(const uint8_t *d, size_t n)
{
    uint16_t c = 0;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++)
            c = (c & 1) ? (uint16_t)((c >> 1) ^ 0x8408) : (uint16_t)(c >> 1);
    }
    return c;
}

static uint8_t *put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return p + 2;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static void ll_header(uint8_t *o, uint16_t len, uint8_t flags)
{
    o[0] = ZBS_SIG0;
    o[1] = ZBS_SIG1;
    put16(o + 2, len);
    o[4] = ZBS_API_HL;
    o[5] = flags;
    o[6] = zbs_crc8(o + 2, 4);
}

size_t zbs_build_request(uint8_t seq, bool retransmit, uint16_t cmd, uint8_t tsn, const uint8_t *data, size_t len,
                         uint8_t *out, size_t max)
{
    size_t body = 5 + len, total = ZBS_LL_HDR + 2 + body;
    if (total > max || total > ZBS_MAX_FRAME)
        return 0;
    uint8_t *b = out + ZBS_LL_HDR + 2;
    b[0] = 0; // protocol version
    b[1] = ZBS_TYPE_REQUEST;
    put16(b + 2, cmd);
    b[4] = tsn;
    if (len)
        memcpy(b + 5, data, len);
    ll_header(out, (uint16_t)(total - 2),
              (uint8_t)(ZBS_FLAG_FIRST | ZBS_FLAG_LAST | ((seq & 3) << 2) | (retransmit ? ZBS_FLAG_RETRANSMIT : 0)));
    put16(out + ZBS_LL_HDR, zbs_crc16(b, body));
    return total;
}

size_t zbs_build_ack(uint8_t ack_seq, uint8_t *out)
{
    ll_header(out, 5, (uint8_t)(ZBS_FLAG_ACK | ((ack_seq & 3) << 4)));
    return ZBS_LL_HDR;
}

void zbs_parser_reset(zbs_parser_t *p)
{
    memset(p, 0, sizeof(*p));
}

static const char ROM[] = "ESP-ROM";

static void drop(zbs_parser_t *p, size_t k)
{
    for (size_t i = 0; i < k; i++) { // bytes thrown away: watch for the ESP32 boot banner (homed parseData)
        uint8_t c = p->buf[i];
        p->rom_match = c == (uint8_t)ROM[p->rom_match] ? (uint8_t)(p->rom_match + 1) : (c == 'E' ? 1 : 0);
        if (p->rom_match == sizeof(ROM) - 1) {
            p->esp_rom++;
            p->rom_match = 0;
        }
    }
    memmove(p->buf, p->buf + k, p->n - k);
    p->n -= k;
}

void zbs_parser_feed(zbs_parser_t *p, const uint8_t *d, size_t n, void (*cb)(const zbs_ll_t *f, void *arg), void *arg)
{
    while (n) {
        size_t k = sizeof(p->buf) - p->n;
        if (k > n)
            k = n;
        memcpy(p->buf + p->n, d, k);
        p->n += k;
        d += k;
        n -= k;
        for (;;) {
            size_t s = 0; // signature
            while (s < p->n && !(p->buf[s] == ZBS_SIG0 && (s + 1 == p->n || p->buf[s + 1] == ZBS_SIG1)))
                s++;
            if (s) {
                p->junk += s;
                drop(p, s);
            }
            if (p->n < ZBS_LL_HDR)
                break;
            uint8_t *h = p->buf;
            if (zbs_crc8(h + 2, 4) != h[6]) {
                p->hdr_crc_err++;
                drop(p, 1);
                continue;
            }
            size_t total = (size_t)le16(h + 2) + 2;
            if (total < ZBS_LL_HDR || total == ZBS_LL_HDR + 1 || total > sizeof(p->buf)) {
                p->oversize++;
                drop(p, 1);
                continue;
            }
            if (p->n < total) {
                if (p->n == sizeof(p->buf)) { // cannot happen with total <= buf, kept as a guard
                    drop(p, 1);
                    continue;
                }
                break; // partial frame: wait for more
            }
            zbs_ll_t f = {.flags = h[5], .len = 0, .body = NULL};
            if (total > ZBS_LL_HDR) {
                f.body = h + ZBS_LL_HDR + 2;
                f.len = (uint16_t)(total - ZBS_LL_HDR - 2);
                if (zbs_crc16(f.body, f.len) != le16(h + ZBS_LL_HDR)) {
                    p->crc_err++;
                    drop(p, 1);
                    continue;
                }
            }
            cb(&f, arg);
            drop(p, total);
        }
    }
}

bool zbs_hl_parse(const uint8_t *b, uint16_t len, zbs_hl_t *o)
{
    memset(o, 0, sizeof(*o));
    if (len < 4)
        return false;
    o->type = b[1];
    o->cmd = le16(b + 2);
    if (o->type == ZBS_TYPE_INDICATION) {
        o->data = b + 4;
        o->len = (uint16_t)(len - 4);
        return true;
    }
    if (len < 5)
        return false;
    o->tsn = b[4];
    if (o->type == ZBS_TYPE_RESPONSE) {
        if (len < 7)
            return false;
        o->category = b[5];
        o->status = b[6];
        o->data = b + 7;
        o->len = (uint16_t)(len - 7);
    } else {
        o->data = b + 5;
        o->len = (uint16_t)(len - 5);
    }
    return true;
}

size_t zbs_zdo_request(uint16_t dst, uint16_t cluster, const uint8_t *d, uint16_t len, uint16_t *cmd, uint8_t *out,
                       size_t max)
{
    uint8_t *p = out;
    if (max < 24)
        return 0;
    switch (cluster) {
    case 0x0000: // NWK_addr_req: ieee8 type start -> dst ieee8 type start
        if (len < 10)
            return 0;
        *cmd = ZBS_ZDO_NWK_ADDR_REQ;
        p = put16(p, dst);
        memcpy(p, d, 10);
        return 12;
    case 0x0001: // IEEE_addr_req: nwk2 type start -> dst nwk2 type start
        if (len < 4)
            return 0;
        *cmd = ZBS_ZDO_IEEE_ADDR_REQ;
        p = put16(p, dst);
        memcpy(p, d, 4);
        return 6;
    case 0x0002: // Node_Desc_req: nwk2
    case 0x0005: // Active_EP_req: nwk2
        if (len < 2)
            return 0;
        *cmd = cluster == 2 ? ZBS_ZDO_NODE_DESC_REQ : ZBS_ZDO_ACTIVE_EP_REQ;
        memcpy(p, d, 2);
        return 2;
    case 0x0004: // Simple_Desc_req: nwk2 ep
        if (len < 3)
            return 0;
        *cmd = ZBS_ZDO_SIMPLE_DESC_REQ;
        memcpy(p, d, 3);
        return 3;
    case 0x0021: // Bind_req / Unbind_req: src8 sep cl2 mode dst(2 | 8+ep) -> target2 src8 sep cl2 mode dst8 dep
    case 0x0022:
        if (len < 14 || (d[11] != 0x01 && len < 21))
            return 0;
        *cmd = cluster == 0x0021 ? ZBS_ZDO_BIND_REQ : ZBS_ZDO_UNBIND_REQ;
        p = put16(p, dst);
        memcpy(p, d, 12);
        p += 12;
        memset(p, 0, 9);
        if (d[11] == 0x01) { // group: 16-bit address in the 8-byte field, no endpoint (homed bindRequest)
            memcpy(p, d + 12, 2);
        } else {
            memcpy(p, d + 12, 8);
            p[8] = d[20];
        }
        return 23;
    case 0x0031: // Mgmt_Lqi_req: start -> nwk2 start
    case 0x0033: // Mgmt_Bind_req
        if (len < 1)
            return 0;
        *cmd = cluster == 0x0031 ? ZBS_ZDO_MGMT_LQI_REQ : ZBS_ZDO_MGMT_BIND_REQ;
        p = put16(p, dst);
        *p = d[0];
        return 3;
    case 0x0034: // Mgmt_Leave_req: ieee8 flags -> nwk2 ieee8 flags (0x80 rejoin, 0x40 remove children)
        if (len < 9)
            return 0;
        *cmd = ZBS_ZDO_MGMT_LEAVE_REQ;
        p = put16(p, dst);
        memcpy(p, d, 9);
        return 11;
    case 0x0036: // Mgmt_Permit_Joining_req: duration tc -> dst2 duration tc
        if (len < 2)
            return 0;
        *cmd = ZBS_ZDO_PERMIT_JOINING_REQ;
        p = put16(p, dst);
        memcpy(p, d, 2);
        return 4;
    default:
        return 0;
    }
}

size_t zbs_zdo_response(uint16_t cmd, uint8_t status, const uint8_t *d, uint16_t len, uint16_t nwk, uint16_t *cluster,
                        uint8_t *out, size_t max)
{
    uint8_t *p = out;
    if (max < 8)
        return 0;
    *p++ = status;
    switch (cmd) {
    case ZBS_ZDO_NODE_DESC_REQ: // desc13 nwk2 -> nwk2 desc13
        *cluster = 0x8002;
        p = put16(p, nwk);
        if (!status && len >= 13 && max >= 16) {
            memcpy(p, d, 13);
            p += 13;
        }
        break;
    case ZBS_ZDO_SIMPLE_DESC_REQ: { // ep prof2 dev2 ver inc outc in[] out[] nwk2 -> nwk2 len ep prof dev ver inc in[] outc out[]
        *cluster = 0x8004;
        p = put16(p, nwk);
        if (status || len < 8)
            break;
        uint8_t inc = d[6], outc = d[7];
        size_t sl = 8 + 2u * (inc + outc);
        if (len < sl || max < 4 + sl)
            return 0;
        *p++ = (uint8_t)(sl);
        memcpy(p, d, 6); // ep profile device version
        p += 6;
        *p++ = inc;
        memcpy(p, d + 8, 2u * inc);
        p += 2 * inc;
        *p++ = outc;
        memcpy(p, d + 8 + 2 * inc, 2u * outc);
        p += 2 * outc;
        break;
    }
    case ZBS_ZDO_ACTIVE_EP_REQ: // cnt eps nwk2 -> nwk2 cnt eps
        *cluster = 0x8005;
        p = put16(p, nwk);
        if (status || len < 1)
            break;
        if (len < 1 + d[0] || max < (size_t)(4 + d[0]))
            return 0;
        memcpy(p, d, 1u + d[0]);
        p += 1 + d[0];
        break;
    case ZBS_ZDO_NWK_ADDR_REQ: // same layout as the standard responses after the status
    case ZBS_ZDO_IEEE_ADDR_REQ:
    case ZBS_ZDO_MGMT_LQI_REQ:
    case ZBS_ZDO_MGMT_BIND_REQ:
        *cluster = cmd == ZBS_ZDO_NWK_ADDR_REQ    ? 0x8000
                   : cmd == ZBS_ZDO_IEEE_ADDR_REQ ? 0x8001
                   : cmd == ZBS_ZDO_MGMT_LQI_REQ  ? 0x8031
                                                  : 0x8033;
        if (status)
            break;
        if ((size_t)len + 1 > max)
            return 0;
        memcpy(p, d, len);
        p += len;
        break;
    case ZBS_ZDO_BIND_REQ:
    case ZBS_ZDO_UNBIND_REQ:
    case ZBS_ZDO_MGMT_LEAVE_REQ:
    case ZBS_ZDO_PERMIT_JOINING_REQ:
        *cluster = cmd == ZBS_ZDO_BIND_REQ        ? 0x8021
                   : cmd == ZBS_ZDO_UNBIND_REQ    ? 0x8022
                   : cmd == ZBS_ZDO_MGMT_LEAVE_REQ ? 0x8034
                                                   : 0x8036;
        break;
    default:
        return 0;
    }
    return (size_t)(p - out);
}

size_t zbs_aps_request(uint16_t dst, uint8_t mode, uint16_t profile, uint16_t cluster, uint8_t dst_ep, uint8_t src_ep,
                       uint8_t radius, uint8_t options, const uint8_t *data, uint16_t len, uint8_t *out, size_t max)
{
    if (len > ZBS_MAX_DATA || (size_t)24 + len > max)
        return 0;
    uint8_t *p = out;
    *p++ = 0x15; // parameter length: dst..alias (homed requestLength)
    p = put16(p, len);
    memset(p, 0, 8);
    put16(p, dst); // 8-byte address field; short / group address in the low bytes
    p += 8;
    p = put16(p, profile);
    p = put16(p, cluster);
    *p++ = dst_ep;
    *p++ = src_ep;
    *p++ = radius;
    *p++ = mode;
    *p++ = options;
    *p++ = 0; // use alias
    p = put16(p, 0);
    *p++ = 0; // alias sequence
    memcpy(p, data, len);
    return (size_t)(p - out) + len;
}

bool zbs_parse_data_ind(const uint8_t *d, uint16_t n, zbs_data_ind_t *o)
{
    if (n < 24)
        return false;
    uint16_t len = le16(d + 1);
    if ((size_t)24 + len > n)
        return false;
    o->fc = d[3];
    o->src = le16(d + 4);
    o->dst = le16(d + 6);
    o->group = le16(d + 8);
    o->dst_ep = d[10];
    o->src_ep = d[11];
    o->cluster = le16(d + 12);
    o->profile = le16(d + 14);
    o->lqi = d[21];
    o->rssi = (int8_t)d[22];
    o->msg = d + 24;
    o->len = len;
    return true;
}

// Host test of the binary description (library/zb_blob.c). Run with host_test/run_blob.sh
//   test_blob <dir with .xzd of tools/xzd.py> <description.json>...
// Every description: same bytes as the Python encoder; lists, options and printed text equal to the JSON; damaged and
// random blocks are refused or safe to read (AddressSanitizer).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb_lib.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s (%s)\n", __FILE__, __LINE__, #c, s_file); } } while (0)
static const char *s_file = "";

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(1 << 20);
    *len = fread(b, 1, (1 << 20) - 1, f);
    b[*len] = 0;
    fclose(f);
    return b;
}
static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
    for (c = ~c; n--;) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static void seal(uint8_t *b, size_t n) // valid CRC again
{
    if (n < 36) return;
    uint32_t c = crc(crc(0, b, 32), b + 36, n - 36);
    for (int i = 0; i < 4; i++) b[32 + i] = (uint8_t)(c >> (8 * i));
}
static char *print(const zb_val_t *v)
{
    zb_out_t n = { 0 };
    zb_val_print(&n, v);
    char *t = malloc(n.total + 1);
    zb_out_t o = { .buf = t, .cap = n.total };
    zb_val_print(&o, v);
    CHECK(!o.fail && o.total == n.total && o.len == n.total);
    t[n.total] = 0;
    return t;
}
static long s_sink;
static void touch(const zb_desc_t *d) // every accessor on every entry
{
    zb_val_t v, m;
    const char *k;
    s_sink += (long)strlen(d->vendor) + (long)strlen(d->text) + zb_fmt_multi_ep(d);
    for (int kind = ZB_EXP; kind <= ZB_ACT; kind++)
        for (uint16_t i = 0; i < zb_desc_n(d, kind); i++) s_sink += (long)strlen(zb_desc_ref(d, kind, i).name);
    for (uint16_t i = 0; i < d->n_bind; i++) s_sink += zb_desc_bind(d, i).c;
    for (uint16_t i = 0; i < d->n_rep; i++) s_sink += zb_desc_rep(d, i).ch;
    for (uint16_t i = 0; i < d->n_poll; i++) s_sink += zb_desc_poll(d, i).a;
    for (uint16_t i = 0; (k = zb_desc_opt_at(d, i, &v)); i++)
    {
        s_sink += (long)strlen(k) + zb_desc_opt(d, k, &m) + zb_val_get(&v, "type", &m) + (zb_val_number(&v) > 0);
        for (int q = 0; q < 50 && zb_val_at(&v, q, &m, &k); q++) s_sink += zb_val_type(&m);
        zb_out_t n = { 0 };
        zb_val_print(&n, &v);
        cJSON_Delete(zb_val_json(&v));
    }
}
static zb_desc_t *open_copy(const uint8_t *b, size_t n, int *err)
{
    uint8_t *c = malloc(n ? n : 1); // exact size: ASan sees every read past the end
    memcpy(c, b, n);
    return zb_blob_open(c, n, NULL, "m", "n", err);
}

static int s_accepted;
static void fuzz(const uint8_t *b, size_t n, int rounds)
{
    int err;
    for (size_t i = 0; i < n; i += n / 40 + 1) // damaged or cut: the CRC refuses it
    {
        uint8_t *c = malloc(n);
        memcpy(c, b, n);
        c[i] ^= 1 << (i & 7);
        CHECK(!open_copy(c, n, &err) && err == ZB_FMT_E_FORMAT);
        CHECK(!open_copy(b, i, &err) && err == ZB_FMT_E_FORMAT);
        free(c);
    }
    for (int r = 0; r < rounds; r++) // hostile: random bytes, valid CRC
    {
        uint8_t *c = malloc(n);
        memcpy(c, b, n);
        size_t len = rand() % 8 ? n : n - (size_t)rand() % (n / 2);
        for (int k = 1 + rand() % 4; k; k--)
        {
            size_t at = rand() % 3 ? 36 + (size_t)rand() % (len - 36) : 4 + (size_t)rand() % 28;
            c[at] = rand() % 2 ? (uint8_t)rand() : (uint8_t)(rand() % 10);
        }
        seal(c, len);
        zb_desc_t *d = open_copy(c, len, &err);
        if (d) { s_accepted++; touch(d); }
        zb_fmt_desc_free(d);
        free(c);
    }
}

static void refs_equal(const zb_desc_t *d, int kind, const cJSON *arr, const char *names)
{
    uint16_t n = 0;
    const cJSON *it, *x;
    cJSON_ArrayForEach(it, arr) cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(it, names))
    {
        CHECK(n < zb_desc_n(d, kind));
        if (n >= zb_desc_n(d, kind)) return;
        zb_lib_ref_t r = zb_desc_ref(d, kind, n++);
        CHECK(r.ep == cJSON_GetObjectItemCaseSensitive(it, "ep")->valueint && !strcmp(r.name, x->valuestring));
    }
    CHECK(n == zb_desc_n(d, kind));
}
static int num(const cJSON *o, const char *k, int def) { const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k); return v ? v->valueint : def; }

int main(int argc, char **argv)
{
    size_t sum = 0, max = 0;
    int opts = 0;
    for (int a = 2; a < argc; a++)
    {
        size_t len, plen;
        char path[600], hs[9];
        s_file = argv[a];
        char *js = slurp(argv[a], &len);
        cJSON *root = cJSON_ParseWithLength(js, len), *it, *x;
        uint32_t src = zb_lib_text_hash(js, len);
        zb_lib_hash_str(src, hs);
        snprintf(path, sizeof(path), "%s/%s.xzd", argv[1], hs);
        char *py = slurp(path, &plen);
        int err = -1;
        zb_desc_t *d = zb_fmt_desc_parse(js, len, "m", "n", &err);
        CHECK(d && err == ZB_FMT_OK && py);
        if (!d || !py) continue;
        CHECK(d->bad == 0);
        CHECK(d->blob_len == plen && !memcmp(d->blob, py, plen)); // C and Python encoder
        sum += plen;
        if (plen > max) max = plen;
        refs_equal(d, ZB_EXP, cJSON_GetObjectItemCaseSensitive(root, "e"), "x");
        refs_equal(d, ZB_PROP, cJSON_GetObjectItemCaseSensitive(root, "p"), "n");
        refs_equal(d, ZB_ACT, cJSON_GetObjectItemCaseSensitive(root, "a"), "n");
        uint16_t n = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "b")) cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(it, "c"))
        {
            CHECK(n < d->n_bind && zb_desc_bind(d, n).c == x->valueint && zb_desc_bind(d, n).ep == num(it, "ep", 1));
            n++;
        }
        CHECK(n == d->n_bind);
        n = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "r"))
        {
            CHECK(n < d->n_rep);
            zb_lib_rep_t r = zb_desc_rep(d, n++);
            CHECK(r.ep == num(it, "ep", 1) && r.c == num(it, "c", -1) && r.a == num(it, "a", -1) && r.t == num(it, "t", -1) &&
                  r.min == num(it, "min", 0) && r.max == num(it, "max", 0xffff) && r.ch == num(it, "ch", 0));
        }
        CHECK(n == d->n_rep);
        n = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "q"))
        {
            CHECK(n < d->n_poll);
            zb_lib_poll_t q = zb_desc_poll(d, n++);
            CHECK(q.ep == num(it, "ep", 1) && q.c == num(it, "c", -1) && q.a == num(it, "a", -1));
        }
        CHECK(n == d->n_poll);
        n = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "o"))
        {
            zb_val_t v, w;
            const char *k = zb_desc_opt_at(d, n++, &v);
            CHECK(k && !strcmp(k, it->string) && zb_desc_opt(d, it->string, &w) && w.p == v.p);
            if (!k) break;
            opts++;
            cJSON *j = zb_val_json(&v);
            CHECK(cJSON_Compare(j, it, true) && zb_val_type(&v) == (it->type & 0xff) && zb_val_count(&v) == cJSON_GetArraySize(it));
            char *t1 = print(&v), *t2 = cJSON_PrintUnformatted(it);
            CHECK(!strcmp(t1, t2));
            int i = 0;
            cJSON_ArrayForEach(x, it)
            {
                zb_val_t m, g;
                const char *mk = NULL;
                CHECK(zb_val_at(&v, i++, &m, &mk) && zb_val_type(&m) == (x->type & 0xff));
                if (x->string) CHECK(mk && !strcmp(mk, x->string) && zb_val_get(&v, x->string, &g) && g.p == m.p);
                if (cJSON_IsString(x)) CHECK(!strcmp(zb_val_str(&m), x->valuestring));
                if (cJSON_IsNumber(x)) CHECK(zb_val_number(&m) == x->valuedouble);
            }
            zb_val_t none;
            CHECK(!zb_val_at(&v, i, &none, NULL) && !zb_val_get(&v, "no such member", &none));
            free(t1);
            free(t2);
            cJSON_Delete(j);
        }
        CHECK(n == d->n_opt && !zb_desc_opt(d, "no such option", NULL));
        uint32_t other = src + 1;
        uint8_t *c = malloc(plen);
        memcpy(c, py, plen);
        CHECK(!zb_blob_open(c, plen, &other, "m", "n", &err) && err == ZB_FMT_E_FORMAT); // another content than asked for
        srand(src);
        fuzz((const uint8_t *)py, plen, argc > 100 ? 300 : 5000);
        zb_fmt_desc_free(d);
        cJSON_Delete(root);
        free(js);
        free(py);
    }
    s_file = "text";
    // numbers and strings as cJSON prints them
    static const char odd[] = "{\"o\":{\"a\":[0,-1,2147483647,-2147483648,2147483648,-0.0,0.1,1e300,1.0,3.3333333333333335,-64,63,127,128],"
                              "\"s\":\"q\\\"b\\\\n\\n\\t\\u0001\\u00e4/\",\"e\":[{},[],\"\",null,true,false],\"\":{\"\":1}}}";
    zb_desc_t *d = zb_fmt_desc_parse(odd, sizeof(odd) - 1, "m", "", NULL);
    cJSON *r = cJSON_Parse(odd), *it;
    CHECK(d && d->n_opt == 4);
    uint16_t i = 0;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(r, "o"))
    {
        zb_val_t v;
        zb_desc_opt_at(d, i++, &v);
        char *t1 = print(&v), *t2 = cJSON_PrintUnformatted(it);
        CHECK(!strcmp(t1, t2));
        if (strcmp(t1, t2)) printf("  %s\n  %s\n", t1, t2);
        free(t1);
        free(t2);
    }
    zb_fmt_desc_free(d);
    cJSON_Delete(r);
    // too deep / too large for the format
    char *deep = calloc(1, 200);
    strcpy(deep, "{\"o\":{\"x\":");
    for (int k = 0; k < 20; k++) strcat(deep, "[1,2,");
    strcat(deep, "0");
    for (int k = 0; k < 20; k++) strcat(deep, "]");
    strcat(deep, "}}");
    int err = 0;
    CHECK(!zb_fmt_desc_parse(deep, strlen(deep), "m", "n", &err) && err == ZB_FMT_E_FORMAT);
    free(deep);
    char *big = malloc(400000);
    size_t p = (size_t)snprintf(big, 400000, "{\"o\":{");
    for (int k = 0; k < 12000; k++) p += (size_t)snprintf(big + p, 400000 - p, "%s\"key%d\":\"v%d\"", k ? "," : "", k, k);
    strcpy(big + p, "}}");
    CHECK(!zb_fmt_desc_parse(big, p + 2, "m", "n", &err) && err == ZB_FMT_E_FORMAT);
    free(big);
    printf("test_blob: %d descriptions, %d options, %d checks, %d failed; avg %u B, max %u B; %d altered blocks accepted and read\n", argc - 2,
           opts, checks, fails, (unsigned)(argc > 2 ? sum / (size_t)(argc - 2) : 0), (unsigned)max, s_accepted);
    return fails ? 1 : 0;
}

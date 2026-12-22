// Host tool: validate a dbgen.py output directory (index.json, m/, d/) with the real parser: every model of every
// manufacturer file goes through zb_fmt_manuf_find() + zb_fmt_desc_parse() like an interview.
// Usage: checkdb <dir>   (host_test/run_library.sh runs it when ZBDB=<dir> is set)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include "zb_lib.h"

static char *slurp(const char *path, size_t *len)
{
    static char buf[ZB_LIB_MAX_DESC];
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    *len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    return buf;
}

static int count_names(const cJSON *list)
{
    int n = 0;
    for (const cJSON *it = list ? list->child : NULL; it; it = it->next)
    {
        const cJSON *names = cJSON_GetObjectItemCaseSensitive(it, "n");
        if (!names) names = cJSON_GetObjectItemCaseSensitive(it, "x");
        if (cJSON_IsArray(names)) n += cJSON_GetArraySize(names);
        else if (cJSON_IsString(names)) n++;
    }
    return n;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: checkdb <dir>\n"); return 2; }
    char path[512];
    size_t len;
    snprintf(path, sizeof(path), "%s/index.json", argv[1]);
    char *idx = slurp(path, &len);
    int schema = 0, count = 0, models = 0, bad = 0, truncated = 0;
    static char pre[ZB_LIB_MAX_ROOT];
    size_t pre_len = len < sizeof(pre) ? len : 0;
    if (idx) memcpy(pre, idx, pre_len);
    bool listed = false;
    count = zb_fmt_root_find(pre, pre_len, 0, &schema, NULL);
    if (!count) { fprintf(stderr, "index.json unusable (schema %d)\n", schema); return 1; }
    snprintf(path, sizeof(path), "%s/m", argv[1]);
    DIR *dir = opendir(path);
    struct dirent *de;
    unsigned long exp_max = 0;
    while (dir && (de = readdir(dir)))
    {
        if (strlen(de->d_name) != 13) continue;
        snprintf(path, sizeof(path), "%s/m/%s", argv[1], de->d_name);
        char *mj = slurp(path, &len);
        cJSON *mf = mj ? cJSON_ParseWithLength(mj, len) : NULL;
        const cJSON *mn = cJSON_GetObjectItemCaseSensitive(mf, "n"), *it;
        if (cJSON_IsString(mn)) zb_fmt_root_find(pre, pre_len, zb_lib_manuf_hash(mn->valuestring), NULL, &listed);
        if (!cJSON_IsString(mn) || !listed) { printf("BAD %s\n", de->d_name); bad++; cJSON_Delete(mf); continue; }
        char manuf[64];
        snprintf(manuf, sizeof(manuf), "%s", mn->valuestring);
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(mf, "l"))
        {
            uint32_t ch = 0;
            char hs[9];
            models++;
            snprintf(path, sizeof(path), "%s/m/%s", argv[1], de->d_name);
            char *again = slurp(path, &len); // slurp() reuses one buffer
            if (zb_fmt_manuf_find(again, len, manuf, it->string, &ch) != ZB_FMT_OK) { printf("FIND %s/%s\n", manuf, it->string); bad++; continue; }
            zb_lib_hash_str(ch, hs);
            snprintf(path, sizeof(path), "%s/d/%s.json", argv[1], hs);
            char *json = slurp(path, &len);
            if (!json || zb_lib_text_hash(json, len) != ch) { printf("MISSING/CHANGED %s\n", hs); bad++; continue; }
            cJSON *root = cJSON_ParseWithLength(json, len);
            int err = 0;
            zb_desc_t *d = zb_fmt_desc_parse(json, len, manuf, it->string, &err);
            if (!d) { printf("PARSE FAIL %s err=%d\n", hs, err); bad++; cJSON_Delete(root); continue; }
            int ne = count_names(cJSON_GetObjectItemCaseSensitive(root, "e")), np = count_names(cJSON_GetObjectItemCaseSensitive(root, "p"));
            int na = count_names(cJSON_GetObjectItemCaseSensitive(root, "a"));
            int ok = d->hash == zb_lib_hash(manuf, it->string) && d->n_exp == (ne > 64 ? 64 : ne) && d->n_prop == (np > 64 ? 64 : np)
                     && d->n_act == (na > 64 ? 64 : na) && d->bad == 0;
            if (d->trunc) truncated++;
            if (d->n_exp > exp_max) exp_max = d->n_exp;
            if (!ok) { printf("MISMATCH %s exp %u/%d prop %u/%d act %u/%d bad %u\n", hs, d->n_exp, ne, d->n_prop, np, d->n_act, na, d->bad); bad++; }
            zb_fmt_desc_free(d);
            cJSON_Delete(root);
        }
        cJSON_Delete(mf);
    }
    if (dir) closedir(dir);
    printf("checkdb: schema %d, %d manufacturers, %d models, longest expose list %lu, %d truncated, %d bad -> %s\n",
           schema, count, models, exp_max, truncated, bad, bad || !models ? "FAILED" : "OK");
    return bad || !models ? 1 : 0;
}

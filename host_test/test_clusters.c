// Cluster name catalog: sorted, no duplicates, every homed zcl.h CLUSTER_* and every library cluster named.
#include <stdio.h>
#include <string.h>
#include "../zcl/zb_zcl.h"

// homed zcl.h CLUSTER_* (u236/homed-service-zigbee)
static const uint16_t homed[] = {0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007, 0x0008, 0x000A, 0x000C, 0x000D,
                                 0x000F, 0x0010, 0x0012, 0x0013, 0x0014, 0x0019, 0x001A, 0x0020, 0x0021, 0x0101, 0x0102, 0x0201,
                                 0x0202, 0x0204, 0x0300, 0x0400, 0x0402, 0x0403, 0x0404, 0x0405, 0x0406, 0x0408, 0x0409, 0x040D,
                                 0x042A, 0x042E, 0x0500, 0x0501, 0x0502, 0x0702, 0x0B04, 0x1000, 0x040A, 0xFC03, 0xFC11, 0xFCC0,
                                 0xEF00, 0xE001, 0xED00, 0xE004};
// clusters referenced by the device library (bindings, reportings, custom attributes)
static const uint16_t library[] = {0x000E, 0x0401, 0xFC7B, 0xFC80, 0xFCCF, 0xFF65};

int main(void)
{
    int fail = 0;
    size_t n;
    const zcl_cluster_name_t *t = zcl_cluster_names(&n);
    for (size_t i = 0; i < n; i++) {
        if (!t[i].name || !t[i].name[0]) printf("FAIL empty name 0x%04X\n", t[i].id), fail++;
        if (i && t[i].id <= t[i - 1].id) printf("FAIL order/dup 0x%04X\n", t[i].id), fail++;
        for (size_t k = 0; k < i; k++)
            if (t[k].name && t[i].name && !strcmp(t[k].name, t[i].name)) printf("FAIL dup name %s\n", t[i].name), fail++;
    }
    for (size_t i = 0; i < sizeof(homed) / sizeof(homed[0]); i++)
        if (!zcl_cluster_name(homed[i])) printf("FAIL homed 0x%04X unnamed\n", homed[i]), fail++;
    for (size_t i = 0; i < sizeof(library) / sizeof(library[0]); i++)
        if (!zcl_cluster_name(library[i])) printf("FAIL library 0x%04X unnamed\n", library[i]), fail++;
    if (zcl_cluster_name(0x1234) || zcl_cluster_name(0xFFFF)) printf("FAIL unknown id named\n"), fail++;
    if (strcmp(zcl_cluster_name(0x0006), "On/Off") || strcmp(zcl_cluster_name(0xFCC0), "Lumi")) printf("FAIL lookup\n"), fail++;
    printf("test_clusters: %zu names, %s\n", n, fail ? "FAILED" : "OK");
    return fail != 0;
}

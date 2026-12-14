// Cluster name catalog (single source for the web UI and logs). Standard ZCL names follow homed zcl.h CLUSTER_*;
// vendor clusters come from homed plus clusters used by the device library (zigbee-db). Sorted by id.
#include "zb_zcl.h"

static const zcl_cluster_name_t names[] = {
    // standard ZCL (0x0000..0x1000) and vendor clusters (Byun 0x040A, 0xE001.., 0xFC..), one sorted list
    {0x0000, "Basic"},
    {0x0001, "Power Configuration"},
    {0x0002, "Temperature Configuration"},
    {0x0003, "Identify"},
    {0x0004, "Groups"},
    {0x0005, "Scenes"},
    {0x0006, "On/Off"},
    {0x0007, "Switch Configuration"},
    {0x0008, "Level Control"},
    {0x000A, "Time"},
    {0x000C, "Analog Input"},
    {0x000D, "Analog Output"},
    {0x000E, "Analog Value"},
    {0x000F, "Binary Input"},
    {0x0010, "Binary Output"},
    {0x0011, "Binary Value"},
    {0x0012, "Multistate Input"},
    {0x0013, "Multistate Output"},
    {0x0014, "Multistate Value"},
    {0x0019, "OTA Upgrade"},
    {0x001A, "Power Profile"},
    {0x0020, "Poll Control"},
    {0x0021, "Green Power"},
    {0x0101, "Door Lock"},
    {0x0102, "Window Covering"},
    {0x0201, "Thermostat"},
    {0x0202, "Fan Control"},
    {0x0204, "UI Configuration"},
    {0x0300, "Color Control"},
    {0x0400, "Illuminance"},
    {0x0401, "Illuminance Level Sensing"},
    {0x0402, "Temperature"},
    {0x0403, "Pressure"},
    {0x0404, "Flow"},
    {0x0405, "Humidity"},
    {0x0406, "Occupancy"},
    {0x0408, "Moisture"},
    {0x0409, "pH"},
    {0x040A, "Byun"},
    {0x040D, "CO2"},
    {0x042A, "PM2.5"},
    {0x042E, "VOC"},
    {0x0500, "IAS Zone"},
    {0x0501, "IAS ACE"},
    {0x0502, "IAS WD"},
    {0x0702, "Metering"},
    {0x0B04, "Electrical Measurement"},
    {0x0B05, "Diagnostics"},
    {0x1000, "Touchlink"},
    {0xE001, "Tuya Switch Mode"},
    {0xE004, "Tuya IR Control"},
    {0xED00, "Tuya IR Data"},
    {0xEF00, "Tuya"},
    {0xFC03, "Yandex"},
    {0xFC11, "Sonoff"},
    {0xFC7B, "Perenio"},
    {0xFC80, "IKEA"},
    {0xFCC0, "Lumi"},
    {0xFCCF, "SDevices"},
    {0xFF65, "Slacky-DIY"},
};

const zcl_cluster_name_t *zcl_cluster_names(size_t *n)
{
    *n = sizeof(names) / sizeof(names[0]);
    return names;
}

const char *zcl_cluster_name(uint16_t id)
{
    size_t lo = 0, hi = sizeof(names) / sizeof(names[0]);
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (names[m].id == id) return names[m].name;
        if (names[m].id < id) lo = m + 1;
        else hi = m;
    }
    return NULL;
}

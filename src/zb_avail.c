#include <stdio.h>
#include "zb_avail.h"

uint32_t zb_avail_timeout_ms(const cJSON *options, bool rx_on_idle)
{
    const cJSON *o = options ? cJSON_GetObjectItem(options, "availability") : NULL;
    if (!cJSON_IsNumber(o) && options)
        o = cJSON_GetObjectItem(options, "availTimeout");
    int to = cJSON_IsNumber(o) ? o->valueint : 0;
    return (to > 0 ? (uint32_t)to : rx_on_idle ? ZB_AVAIL_MAINS_S : ZB_AVAIL_BATT_S) * 1000u;
}

bool zb_avail_expired(uint32_t now, uint32_t seen, uint32_t timeout_ms)
{
    return now - seen > timeout_ms;
}

bool zb_avail_need_ping(uint32_t now, uint32_t seen, bool rx_on_idle, bool active, bool removed)
{
    return !removed && active && rx_on_idle && now - seen >= ZB_AVAIL_PING_MS;
}

uint32_t zb_poll_interval_ms(const cJSON *dev_opt, const cJSON *desc_opt, uint8_t ep, bool multi)
{
    char key[24];
    if (multi)
        snprintf(key, sizeof(key), "pollInterval_%u", ep);
    else
        snprintf(key, sizeof(key), "pollInterval");
    const cJSON *v = dev_opt ? cJSON_GetObjectItemCaseSensitive(dev_opt, key) : NULL;
    if (!v && desc_opt)
        v = cJSON_GetObjectItemCaseSensitive(desc_opt, key);
    double s = cJSON_IsNumber(v) ? v->valuedouble : 0;
    return s > 0 && s < 4000000 ? (uint32_t)(s * 1000 + 0.5) : 0; // homed round(value * 1000)
}

bool zb_poll_due(uint32_t now, uint32_t last, uint32_t interval_ms)
{
    return interval_ms && now - last >= interval_ms;
}

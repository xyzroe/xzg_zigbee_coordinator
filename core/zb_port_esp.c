// ESP-IDF implementation of core/zb_port.h
#include "zb_port.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#ifndef CONFIG_XZG_ZIGBEE_FS_ROOT // component built without this option
#define CONFIG_XZG_ZIGBEE_FS_ROOT ZB_FS_ROOT_DEFAULT
#endif

uint32_t zb_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
uint32_t zb_unix(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec > 1600000000 ? (uint32_t)tv.tv_sec : 0;
}
void zb_sleep(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }
uint32_t zb_rand(void) { return esp_random(); }
zb_sem_t *zb_sem_new(void) { return (zb_sem_t *)xSemaphoreCreateBinary(); }
bool zb_sem_take(zb_sem_t *s, uint32_t ms) { return xSemaphoreTake((SemaphoreHandle_t)s, pdMS_TO_TICKS(ms)) == pdTRUE; }
void zb_sem_give(zb_sem_t *s) { xSemaphoreGive((SemaphoreHandle_t)s); }
void zb_sem_reset(zb_sem_t *s) { xSemaphoreTake((SemaphoreHandle_t)s, 0); }
zb_mutex_t *zb_mutex_new(void) { return (zb_mutex_t *)xSemaphoreCreateMutex(); }
void zb_mutex_lock(zb_mutex_t *m) { xSemaphoreTake((SemaphoreHandle_t)m, portMAX_DELAY); }
void zb_mutex_unlock(zb_mutex_t *m) { xSemaphoreGive((SemaphoreHandle_t)m); }
zb_queue_t *zb_queue_new(size_t item, size_t depth) { return (zb_queue_t *)xQueueCreate(depth, item); }
bool zb_queue_send(zb_queue_t *q, const void *item, uint32_t ms) { return xQueueSend((QueueHandle_t)q, item, pdMS_TO_TICKS(ms)) == pdTRUE; }
bool zb_queue_recv(zb_queue_t *q, void *item, uint32_t ms) { return xQueueReceive((QueueHandle_t)q, item, pdMS_TO_TICKS(ms)) == pdTRUE; }
bool zb_task(const char *name, void (*fn)(void *), void *arg, uint32_t stack, int prio)
{
    return xTaskCreate(fn, name, stack, arg, prio, NULL) == pdPASS;
}
void zb_task_exit(void) { vTaskDelete(NULL); }
void *zb_malloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    return p ? p : malloc(n);
}
void *zb_calloc(size_t n, size_t s)
{
    void *p = heap_caps_calloc(n, s, MALLOC_CAP_SPIRAM);
    return p ? p : calloc(n, s);
}
void zb_free(void *p) { free(p); }
bool zb_heap_room(size_t n) { return heap_caps_get_free_size(MALLOC_CAP_8BIT) >= n + ZB_HEAP_RESERVE; } // internal RAM + PSRAM

#define ZB_NVS_NS "xzg_zb"
bool zb_kv_get(const char *key, void *buf, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(ZB_NVS_NS, NVS_READONLY, &h) != ESP_OK)
        return false;
    size_t l = len;
    esp_err_t e = nvs_get_blob(h, key, buf, &l);
    nvs_close(h);
    return e == ESP_OK && l == len;
}
bool zb_kv_set(const char *key, const void *buf, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(ZB_NVS_NS, NVS_READWRITE, &h) != ESP_OK)
        return false;
    esp_err_t e = nvs_set_blob(h, key, buf, len);
    if (e == ESP_OK)
        e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}
static char s_root[64] = CONFIG_XZG_ZIGBEE_FS_ROOT;
void zb_port_set_root(const char *r) // run-time base directory (xzg_zigbee_config_t.fs_root), copied
{
    snprintf(s_root, sizeof(s_root), "%s", r && *r ? r : CONFIG_XZG_ZIGBEE_FS_ROOT);
}
const char *zb_fs_root(void) { return s_root; }
static size_t (*s_fs_free)(void);
void zb_port_set_fs_free(size_t (*fn)(void)) { s_fs_free = fn; }
static volatile uint8_t s_fs_full;
static uint32_t s_fs_check;
bool zb_fs_room(size_t len, size_t reserve)
{
    size_t f = s_fs_free ? s_fs_free() : SIZE_MAX;
    if (f - len >= ZB_FS_RESERVE_CACHE && f >= len) s_fs_full = ZB_FS_OK;
    if (f >= len && f - len >= reserve) return true;
    s_fs_full = f < ZB_FS_RESERVE_DB + ZB_FS_MARGIN || reserve <= ZB_FS_RESERVE_DB ? ZB_FS_FULL : ZB_FS_NO_CACHE;
    return false;
}
int zb_fs_state(void) // refused writes set it; space freed since then is noticed here, checked at most once per 10 s
{
    if (s_fs_full && zb_ms() - s_fs_check > 10000)
    {
        s_fs_check = zb_ms();
        size_t f = s_fs_free ? s_fs_free() : SIZE_MAX;
        s_fs_full = f >= ZB_FS_RESERVE_CACHE + ZB_FS_MARGIN ? ZB_FS_OK : f >= ZB_FS_RESERVE_DB + ZB_FS_MARGIN ? ZB_FS_NO_CACHE : ZB_FS_FULL;
    }
    return s_fs_full;
}

void zb_log(char lvl, const char *tag, const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    switch (lvl) {
    case 'E': ESP_LOGE(tag, "%s", b); break;
    case 'W': ESP_LOGW(tag, "%s", b); break;
    case 'I': ESP_LOGI(tag, "%s", b); break;
    default: ESP_LOGD(tag, "%s", b); break;
    }
}

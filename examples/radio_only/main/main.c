// Radio helpers only (CONFIG_XZG_ZIGBEE_RADIO, no coordinator): probe the radio on UART1 and print what it is.
#include "zb_radio.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define RADIO_UART UART_NUM_1
#define PIN_TX 4
#define PIN_RX 5
#define PIN_RST 6 // active low
#define PIN_BSL 7 // active low

static int u_write(void *c, const uint8_t *d, size_t n) { return uart_write_bytes(RADIO_UART, d, n); }
static int u_read(void *c, uint8_t *d, size_t n, int ms) { return uart_read_bytes(RADIO_UART, d, n, pdMS_TO_TICKS(ms)); }
static bool u_baud(void *c, int baud) { uart_flush_input(RADIO_UART); return uart_set_baudrate(RADIO_UART, baud) == ESP_OK; }
static bool u_line(void *c, zb_radio_line_t l, int st)
{
    int pin = l == ZB_RADIO_LINE_RST ? PIN_RST : PIN_BSL;
    if (st == ZB_RADIO_RELEASE)
        return gpio_set_direction(pin, GPIO_MODE_INPUT) == ESP_OK;
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    return gpio_set_level(pin, st == ZB_RADIO_ASSERT ? 0 : 1) == ESP_OK;
}
static void u_log(void *c, const char *m) { ESP_LOGI("radio", "%s", m); }

void app_main(void)
{
    const uart_config_t cfg = {.baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                               .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    uart_driver_install(RADIO_UART, 1024, 0, 0, NULL, 0);
    uart_param_config(RADIO_UART, &cfg);
    uart_set_pin(RADIO_UART, PIN_TX, PIN_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    const zb_radio_io_t io = {.write = u_write, .read = u_read, .line = u_line, .set_baud = u_baud, .log = u_log};
    zb_radio_detect_t d;
    zb_radio_detect(&io, &(zb_radio_detect_cfg_t){.want = ZB_RADIO_ANY, .may_reset = true}, &d);
    zb_radio_info_t inf;
    char ieee[24];
    if (d.proto != ZB_RADIO_ANY && !d.boot_only && u_baud(NULL, d.baud) && zb_radio_probe(&io, d.proto, true, &inf)) {
        zb_radio_ieee_str(inf.ieee, ieee, sizeof(ieee));
        ESP_LOGI("radio", "%s: %s, chip %s, ieee %s", zb_radio_proto_name(d.proto), inf.fw, inf.chip, ieee);
    }
}

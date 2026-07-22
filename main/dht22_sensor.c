#include "dht22_sensor.h"

#include <math.h>
#include <stdint.h>
#include "app_config.h"
#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* This file keeps its historical name for compatibility, but the connected
 * module is a DHT11. RMT timestamps every pulse in hardware at 1us resolution.
 */
static const char *TAG = "dht11_rmt";

#define DHT11_RMT_RESOLUTION_HZ 1000000U
#define DHT11_RMT_SYMBOL_CAPACITY 64U
#define DHT11_RESPONSE_MIN_US 60U
#define DHT11_RESPONSE_MAX_US 100U
#define DHT11_BIT_LOW_MIN_US 35U
#define DHT11_BIT_LOW_MAX_US 75U
#define DHT11_BIT_ONE_MIN_US 50U

typedef struct {
    uint16_t duration_us;
    uint8_t level;
} dht11_pulse_t;

static rmt_channel_handle_t s_rx_channel;
static rmt_symbol_word_t s_rx_symbols[DHT11_RMT_SYMBOL_CAPACITY];
static SemaphoreHandle_t s_read_mutex;
static TaskHandle_t s_waiting_task;
static volatile size_t s_received_symbol_count;

static bool dht11_rmt_rx_done(
    rmt_channel_handle_t channel,
    const rmt_rx_done_event_data_t *event,
    void *user_data
)
{
    (void)channel;
    (void)user_data;

    BaseType_t task_woken = pdFALSE;
    s_received_symbol_count = event->num_symbols;
    if (s_waiting_task != NULL) {
        vTaskNotifyGiveFromISR(s_waiting_task, &task_woken);
    }
    return task_woken == pdTRUE;
}

static size_t dht11_expand_pulses(dht11_pulse_t *pulses, size_t capacity)
{
    size_t count = 0;
    for (size_t i = 0; i < s_received_symbol_count && count + 1 < capacity; i++) {
        rmt_symbol_word_t symbol = s_rx_symbols[i];
        if (symbol.duration0 != 0) {
            pulses[count++] = (dht11_pulse_t){
                .duration_us = symbol.duration0,
                .level = symbol.level0,
            };
        }
        if (symbol.duration1 != 0) {
            pulses[count++] = (dht11_pulse_t){
                .duration_us = symbol.duration1,
                .level = symbol.level1,
            };
        }
    }
    return count;
}

static bool dht11_is_between(uint16_t value, uint16_t minimum, uint16_t maximum)
{
    return value >= minimum && value <= maximum;
}

static esp_err_t dht11_decode_frame(dht22_reading_t *out_reading)
{
    dht11_pulse_t pulses[DHT11_RMT_SYMBOL_CAPACITY * 2] = {0};
    size_t pulse_count = dht11_expand_pulses(pulses, DHT11_RMT_SYMBOL_CAPACITY * 2);

    size_t response_index = pulse_count;
    for (size_t i = 0; i + 1 < pulse_count; i++) {
        if (pulses[i].level == 0 && pulses[i + 1].level == 1 &&
            dht11_is_between(pulses[i].duration_us, DHT11_RESPONSE_MIN_US, DHT11_RESPONSE_MAX_US) &&
            dht11_is_between(pulses[i + 1].duration_us, DHT11_RESPONSE_MIN_US, DHT11_RESPONSE_MAX_US)) {
            response_index = i;
            break;
        }
    }
    if (response_index == pulse_count) {
        ESP_LOGW(TAG, "DHT11 response pulse not found (symbols=%u)", (unsigned)s_received_symbol_count);
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t data[5] = {0};
    size_t pulse_index = response_index + 2;
    for (int bit = 0; bit < 40; bit++) {
        if (pulse_index + 1 >= pulse_count ||
            pulses[pulse_index].level != 0 || pulses[pulse_index + 1].level != 1 ||
            !dht11_is_between(pulses[pulse_index].duration_us, DHT11_BIT_LOW_MIN_US, DHT11_BIT_LOW_MAX_US)) {
            ESP_LOGW(TAG, "DHT11 data pulse malformed at bit %d (symbols=%u)", bit, (unsigned)s_received_symbol_count);
            return ESP_ERR_INVALID_RESPONSE;
        }

        data[bit / 8] <<= 1;
        if (pulses[pulse_index + 1].duration_us >= DHT11_BIT_ONE_MIN_US) {
            data[bit / 8] |= 1U;
        }
        pulse_index += 2;
    }

    uint8_t checksum = (uint8_t)(data[0] + data[1] + data[2] + data[3]);
    if (checksum != data[4]) {
        ESP_LOGW(
            TAG,
            "DHT11 checksum mismatch: raw=%02X:%02X:%02X:%02X:%02X expected=%02X",
            data[0], data[1], data[2], data[3], data[4], checksum
        );
        return ESP_ERR_INVALID_CRC;
    }

    out_reading->humidity_percent = (float)data[0] + ((float)data[1] / 10.0f);
    out_reading->temperature_c = (float)data[2] + ((float)data[3] / 10.0f);
    if (!isfinite(out_reading->temperature_c) || !isfinite(out_reading->humidity_percent) ||
        out_reading->temperature_c < 0.0f || out_reading->temperature_c > 50.0f ||
        out_reading->humidity_percent < 20.0f || out_reading->humidity_percent > 90.0f) {
        ESP_LOGW(
            TAG,
            "DHT11 value out of range: raw=%02X:%02X:%02X:%02X:%02X temp=%.1fC humidity=%.1f%%",
            data[0], data[1], data[2], data[3], data[4],
            out_reading->temperature_c, out_reading->humidity_percent
        );
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(TAG, "DHT11 temperature=%.1fC humidity=%.1f%%", out_reading->temperature_c, out_reading->humidity_percent);
    return ESP_OK;
}

esp_err_t dht22_sensor_init(void)
{
#if APP_DHT22_ENABLED
    gpio_config_t data_gpio_config = {
        .pin_bit_mask = 1ULL << APP_DHT22_GPIO,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&data_gpio_config);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(APP_DHT22_GPIO, 1);

    s_read_mutex = xSemaphoreCreateMutex();
    if (s_read_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    rmt_rx_channel_config_t rx_config = {
        .gpio_num = APP_DHT22_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = DHT11_RMT_RESOLUTION_HZ,
        .mem_block_symbols = DHT11_RMT_SYMBOL_CAPACITY,
        .intr_priority = 0,
        .flags = {0},
    };
    err = rmt_new_rx_channel(&rx_config, &s_rx_channel);
    if (err != ESP_OK) {
        return err;
    }
    rmt_rx_event_callbacks_t callbacks = {
        .on_recv_done = dht11_rmt_rx_done,
    };
    err = rmt_rx_register_event_callbacks(s_rx_channel, &callbacks, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = rmt_enable(s_rx_channel);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI(TAG, "DHT11 RMT receiver ready on GPIO%d", APP_DHT22_GPIO);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t dht22_sensor_read(dht22_reading_t *out_reading)
{
#if APP_DHT22_ENABLED
    if (out_reading == NULL || s_read_mutex == NULL || s_rx_channel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_read_mutex, pdMS_TO_TICKS(APP_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t err = ESP_OK;
    s_received_symbol_count = 0;
    s_waiting_task = xTaskGetCurrentTaskHandle();

    gpio_set_direction(APP_DHT22_GPIO, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_level(APP_DHT22_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(APP_DHT22_START_MS));

    rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 1000,
        .signal_range_max_ns = 200000,
        .flags = {0},
    };
    err = rmt_receive(s_rx_channel, s_rx_symbols, sizeof(s_rx_symbols), &receive_config);
    if (err == ESP_OK) {
        gpio_set_level(APP_DHT22_GPIO, 1);
        esp_rom_delay_us(40);
        gpio_set_direction(APP_DHT22_GPIO, GPIO_MODE_INPUT);
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10)) == 0) {
            err = ESP_ERR_TIMEOUT;
        }
    }
    s_waiting_task = NULL;
    gpio_set_direction(APP_DHT22_GPIO, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_level(APP_DHT22_GPIO, 1);

    if (err == ESP_OK) {
        err = dht11_decode_frame(out_reading);
    } else {
        ESP_LOGW(TAG, "DHT11 RMT capture failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s_read_mutex);
    return err;
#else
    (void)out_reading;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

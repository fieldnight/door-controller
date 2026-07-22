#include "passage_monitor.h"

#include <stdbool.h>
#include <stdio.h>
#include "app_config.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "passage_stats.h"
#include "system_health.h"

static const char *TAG = "passage";

typedef enum {
    PASSAGE_WAITING_FOR_FIRST_SENSOR = 0,
    PASSAGE_FIRST_SENSOR_ACTIVE,
    PASSAGE_SECOND_SENSOR_ACTIVE_FIRST,
    PASSAGE_WAITING_FOR_CLEAR,
} passage_state_t;

typedef struct {
    passage_state_t state;
    TickType_t sequence_started;
} passage_tracker_t;

static passage_monitor_status_t s_status;
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;

const char *passage_event_name(passage_event_t event)
{
    switch (event) {
    case PASSAGE_EVENT_ENTRANCE_IN:
        return "entrance_in";
    case PASSAGE_EVENT_ENTRANCE_OUT:
        return "entrance_out";
    case PASSAGE_EVENT_EXIT_IN:
        return "exit_in";
    case PASSAGE_EVENT_EXIT_OUT:
        return "exit_out";
    case PASSAGE_EVENT_NONE:
    default:
        return "none";
    }
}

static int update_passage(
    passage_tracker_t *tracker,
    bool first_detected,
    bool second_detected,
    TickType_t now,
    TickType_t timeout
)
{
    switch (tracker->state) {
    case PASSAGE_WAITING_FOR_FIRST_SENSOR:
        if (first_detected && !second_detected) {
            tracker->state = PASSAGE_FIRST_SENSOR_ACTIVE;
            tracker->sequence_started = now;
        } else if (second_detected && !first_detected) {
            tracker->state = PASSAGE_SECOND_SENSOR_ACTIVE_FIRST;
            tracker->sequence_started = now;
        }
        break;

    case PASSAGE_FIRST_SENSOR_ACTIVE:
        if (second_detected) {
            tracker->state = PASSAGE_WAITING_FOR_CLEAR;
            return 1;
        }
        if ((now - tracker->sequence_started) > timeout) {
            tracker->state = PASSAGE_WAITING_FOR_FIRST_SENSOR;
        }
        break;

    case PASSAGE_SECOND_SENSOR_ACTIVE_FIRST:
        if (first_detected) {
            tracker->state = PASSAGE_WAITING_FOR_CLEAR;
            return 2;
        }
        if ((now - tracker->sequence_started) > timeout) {
            tracker->state = PASSAGE_WAITING_FOR_FIRST_SENSOR;
        }
        break;

    case PASSAGE_WAITING_FOR_CLEAR:
        if (!first_detected && !second_detected) {
            tracker->state = PASSAGE_WAITING_FOR_FIRST_SENSOR;
        }
        break;
    }

    return 0;
}

esp_err_t passage_monitor_init(void)
{
    gpio_config_t input_config = {
        .pin_bit_mask = (1ULL << APP_ENTRANCE_SENSOR_1_GPIO) |
                        (1ULL << APP_ENTRANCE_SENSOR_2_GPIO) |
                        (1ULL << APP_EXIT_SENSOR_1_GPIO) |
                        (1ULL << APP_EXIT_SENSOR_2_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&input_config), TAG, "gpio_config failed");

    ESP_LOGI(
        TAG,
        "TCRT sensors: entrance GPIO%d->GPIO%d, exit GPIO%d->GPIO%d, active=%d, sample=%dms, timeout=%dms",
        APP_ENTRANCE_SENSOR_1_GPIO,
        APP_ENTRANCE_SENSOR_2_GPIO,
        APP_EXIT_SENSOR_1_GPIO,
        APP_EXIT_SENSOR_2_GPIO,
        APP_TCRT_ACTIVE_LEVEL,
        APP_TCRT_SAMPLE_MS,
        APP_TCRT_SEQUENCE_MS
    );
    puts("TCRT5000_READY");
    return ESP_OK;
}

void passage_monitor_get_status(passage_monitor_status_t *out_status)
{
    if (out_status == NULL) {
        return;
    }

    taskENTER_CRITICAL(&s_status_lock);
    *out_status = s_status;
    taskEXIT_CRITICAL(&s_status_lock);
}

static void record_status(
    int entrance_sensor_1,
    int entrance_sensor_2,
    int exit_sensor_1,
    int exit_sensor_2,
    passage_event_t event
)
{
    taskENTER_CRITICAL(&s_status_lock);

    s_status.entrance_sensor_1_level = entrance_sensor_1;
    s_status.entrance_sensor_2_level = entrance_sensor_2;
    s_status.exit_sensor_1_level = exit_sensor_1;
    s_status.exit_sensor_2_level = exit_sensor_2;

    if (event != PASSAGE_EVENT_NONE) {
        s_status.last_event = event;
        switch (event) {
        case PASSAGE_EVENT_ENTRANCE_IN:
            s_status.entrance_in_count++;
            break;
        case PASSAGE_EVENT_ENTRANCE_OUT:
            s_status.entrance_out_count++;
            break;
        case PASSAGE_EVENT_EXIT_IN:
            s_status.exit_in_count++;
            break;
        case PASSAGE_EVENT_EXIT_OUT:
            s_status.exit_out_count++;
            break;
        case PASSAGE_EVENT_NONE:
        default:
            break;
        }
    }

    taskEXIT_CRITICAL(&s_status_lock);
}

static void log_event(passage_event_t event)
{
    passage_monitor_status_t status = {0};
    passage_monitor_get_status(&status);

    ESP_LOGI(
        TAG,
        "passage=%s sensors=%d,%d,%d,%d counts entrance_in=%u entrance_out=%u exit_in=%u exit_out=%u",
        passage_event_name(event),
        status.entrance_sensor_1_level,
        status.entrance_sensor_2_level,
        status.exit_sensor_1_level,
        status.exit_sensor_2_level,
        (unsigned)status.entrance_in_count,
        (unsigned)status.entrance_out_count,
        (unsigned)status.exit_in_count,
        (unsigned)status.exit_out_count
    );
}

void passage_monitor_task(void *arg)
{
    (void)arg;

    system_health_watch_current_task("passage_task");

    passage_tracker_t entrance = { .state = PASSAGE_WAITING_FOR_FIRST_SENSOR };
    passage_tracker_t exit = { .state = PASSAGE_WAITING_FOR_FIRST_SENSOR };
    const TickType_t sequence_timeout = pdMS_TO_TICKS(APP_TCRT_SEQUENCE_MS);

    while (true) {
        system_health_feed_watchdog();

        int entrance_sensor_1 = gpio_get_level(APP_ENTRANCE_SENSOR_1_GPIO);
        int entrance_sensor_2 = gpio_get_level(APP_ENTRANCE_SENSOR_2_GPIO);
        int exit_sensor_1 = gpio_get_level(APP_EXIT_SENSOR_1_GPIO);
        int exit_sensor_2 = gpio_get_level(APP_EXIT_SENSOR_2_GPIO);

        TickType_t now = xTaskGetTickCount();
        passage_event_t event = PASSAGE_EVENT_NONE;

        int entrance_direction = update_passage(
            &entrance,
            entrance_sensor_1 == APP_TCRT_ACTIVE_LEVEL,
            entrance_sensor_2 == APP_TCRT_ACTIVE_LEVEL,
            now,
            sequence_timeout
        );
        if (entrance_direction == 1) {
            event = PASSAGE_EVENT_ENTRANCE_IN;
        } else if (entrance_direction == 2) {
            event = PASSAGE_EVENT_ENTRANCE_OUT;
        }

        int exit_direction = update_passage(
            &exit,
            exit_sensor_1 == APP_TCRT_ACTIVE_LEVEL,
            exit_sensor_2 == APP_TCRT_ACTIVE_LEVEL,
            now,
            sequence_timeout
        );
        if (exit_direction == 1) {
            event = PASSAGE_EVENT_EXIT_OUT;
        } else if (exit_direction == 2) {
            event = PASSAGE_EVENT_EXIT_IN;
        }

        record_status(entrance_sensor_1, entrance_sensor_2, exit_sensor_1, exit_sensor_2, event);
        if (event != PASSAGE_EVENT_NONE) {
            passage_stats_record_event(event);
            log_event(event);
            ESP_ERROR_CHECK_WITHOUT_ABORT(nfc_payload_apply_active_count_rule());
        }

        vTaskDelay(pdMS_TO_TICKS(APP_TCRT_SAMPLE_MS));
    }
}

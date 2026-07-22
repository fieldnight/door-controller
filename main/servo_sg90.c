#include "servo_sg90.h"

#include "app_config.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SERVO_LEDC_TIMER       LEDC_TIMER_0
#define SERVO_LEDC_MODE        LEDC_LOW_SPEED_MODE
#define SERVO_LEDC_CHANNEL     LEDC_CHANNEL_0
#define SERVO_PWM_FREQ_HZ      50
#define SERVO_DUTY_RESOLUTION  LEDC_TIMER_16_BIT
#define SERVO_PWM_PERIOD_US    20000

static const char *TAG = "servo_sg90";
static int s_current_degree = APP_SERVO_CLOSED_DEGREE;

static uint32_t pulse_us_to_duty(int pulse_us)
{
    const uint32_t max_duty = (1U << SERVO_DUTY_RESOLUTION) - 1U;
    return (uint32_t)((pulse_us * max_duty) / SERVO_PWM_PERIOD_US);
}

static int clamp_degree(int degree)
{
    if (degree < 0) {
        return 0;
    }
    if (degree > 180) {
        return 180;
    }
    return degree;
}

esp_err_t servo_sg90_init(void)
{
    ledc_timer_config_t timer_config = {
        .speed_mode = SERVO_LEDC_MODE,
        .timer_num = SERVO_LEDC_TIMER,
        .duty_resolution = SERVO_DUTY_RESOLUTION,
        .freq_hz = SERVO_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_config), TAG, "ledc_timer_config failed");

    ledc_channel_config_t channel_config = {
        .gpio_num = APP_SERVO_GPIO,
        .speed_mode = SERVO_LEDC_MODE,
        .channel = SERVO_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = SERVO_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel_config), TAG, "ledc_channel_config failed");

    esp_err_t err = servo_sg90_close();
    if (err == ESP_OK) {
        ESP_LOGI(
            TAG,
            "PWM ready on GPIO%d. The SG90 has no position-feedback wire: firmware can confirm PWM output, not physical rotation.",
            APP_SERVO_GPIO
        );
    } else {
        ESP_LOGE(TAG, "initial closed-position PWM command failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t servo_sg90_set_angle(int degree)
{
    degree = clamp_degree(degree);

    int pulse_us = APP_SERVO_MIN_US +
                   ((APP_SERVO_MAX_US - APP_SERVO_MIN_US) * degree) / 180;
    uint32_t duty = pulse_us_to_duty(pulse_us);

    ESP_LOGI(TAG, "servo angle=%d degree pulse=%d us", degree, pulse_us);
    ESP_RETURN_ON_ERROR(ledc_set_duty(SERVO_LEDC_MODE, SERVO_LEDC_CHANNEL, duty), TAG, "ledc_set_duty failed");

    esp_err_t err = ledc_update_duty(SERVO_LEDC_MODE, SERVO_LEDC_CHANNEL);
    if (err == ESP_OK) {
        s_current_degree = degree;
        ESP_LOGI(
            TAG,
            "PWM command delivered (GPIO%d, %d deg). If the horn did not move, check servo 5V supply/current and shared GND; this servo cannot report a mechanical fault.",
            APP_SERVO_GPIO,
            degree
        );
    } else {
        ESP_LOGE(TAG, "PWM update failed at %d deg: %s", degree, esp_err_to_name(err));
    }
    return err;
}

esp_err_t servo_sg90_open(void)
{
    return servo_sg90_set_angle(APP_SERVO_OPEN_DEGREE);
}

esp_err_t servo_sg90_close(void)
{
    return servo_sg90_set_angle(APP_SERVO_CLOSED_DEGREE);
}

esp_err_t servo_sg90_close_entrance(void)
{
    return servo_sg90_set_angle(APP_SERVO_ENTRANCE_CLOSED_DEGREE);
}

esp_err_t servo_sg90_close_exit(void)
{
    return servo_sg90_set_angle(APP_SERVO_EXIT_CLOSED_DEGREE);
}

int servo_sg90_get_angle(void)
{
    return s_current_degree;
}

esp_err_t servo_sg90_acknowledge(void)
{
    /*
     * Physical acknowledgement for app-delivered NFC settings.
     * It wiggles around the current final position and returns to that position,
     * so the door state remains open/closed/scheduled as already applied.
     */
    const int base = s_current_degree;
    int low = clamp_degree(base - APP_SERVO_ACK_DEGREES);
    int high = clamp_degree(base + APP_SERVO_ACK_DEGREES);

    if (low == base && high == base) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "servo acknowledge around %d degree low=%d high=%d", base, low, high);

    if (low != base) {
        ESP_RETURN_ON_ERROR(servo_sg90_set_angle(low), TAG, "ack low failed");
        vTaskDelay(pdMS_TO_TICKS(APP_SERVO_ACK_HOLD_MS));
    }

    if (high != base) {
        ESP_RETURN_ON_ERROR(servo_sg90_set_angle(high), TAG, "ack high failed");
        vTaskDelay(pdMS_TO_TICKS(APP_SERVO_ACK_HOLD_MS));
    }

    ESP_RETURN_ON_ERROR(servo_sg90_set_angle(base), TAG, "ack return failed");
    vTaskDelay(pdMS_TO_TICKS(APP_SERVO_ACK_HOLD_MS));

    return ESP_OK;
}

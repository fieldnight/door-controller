#include "servo_sg90.h"

#include "app_config.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"

/* ESP32의 LEDC 기능은 PWM 신호를 만들어주는 하드웨어 기능입니다. */
#define SERVO_LEDC_TIMER       LEDC_TIMER_0
/* LOW_SPEED_MODE는 일반 GPIO PWM에 충분하고 안정적인 모드입니다. */
#define SERVO_LEDC_MODE        LEDC_LOW_SPEED_MODE
/* LEDC 채널 0번을 서보 신호 출력에 사용합니다. */
#define SERVO_LEDC_CHANNEL     LEDC_CHANNEL_0
/* 일반 서보모터는 50Hz PWM을 사용합니다. 즉 1초에 50번 신호를 보냅니다. */
#define SERVO_PWM_FREQ_HZ      50
/* PWM duty 값을 16비트 정밀도로 계산합니다. */
#define SERVO_DUTY_RESOLUTION  LEDC_TIMER_16_BIT
/* 50Hz의 한 주기는 20,000us입니다. */
#define SERVO_PWM_PERIOD_US    20000

static const char *TAG = "servo_sg90";

static uint32_t pulse_us_to_duty(int pulse_us)
{
    /* 16비트 PWM에서 duty 최대값은 65535입니다. */
    const uint32_t max_duty = (1U << SERVO_DUTY_RESOLUTION) - 1U;
    /* 펄스 폭(us)을 LEDC가 이해하는 duty 숫자로 바꿉니다. */
    return (uint32_t)((pulse_us * max_duty) / SERVO_PWM_PERIOD_US);
}

static int clamp_degree(int degree)
{
    /* 서보 명령이 0도보다 작으면 0도로 고정합니다. */
    if (degree < 0) {
        return 0;
    }
    /* 서보 명령이 180도보다 크면 180도로 고정합니다. */
    if (degree > 180) {
        return 180;
    }
    /* 정상 범위라면 그대로 사용합니다. */
    return degree;
}

esp_err_t servo_sg90_init(void)
{
    /* PWM 타이머 설정: 50Hz, 16비트 정밀도, 자동 클럭 선택입니다. */
    ledc_timer_config_t timer_config = {
        .speed_mode = SERVO_LEDC_MODE,
        .timer_num = SERVO_LEDC_TIMER,
        .duty_resolution = SERVO_DUTY_RESOLUTION,
        .freq_hz = SERVO_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    /* 타이머 설정에 실패하면 에러를 반환합니다. */
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_config), TAG, "ledc_timer_config failed");

    /* PWM 출력 채널 설정: 실제 GPIO13으로 PWM이 나가게 연결합니다. */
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
    /* 채널 설정에 실패하면 에러를 반환합니다. */
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel_config), TAG, "ledc_channel_config failed");

    /* 부팅 직후에는 문을 닫힌 각도로 보내 안전한 기본 상태를 만듭니다. */
    return servo_sg90_close();
}

esp_err_t servo_sg90_set_angle(int degree)
{
    /* 사용자가 angle -10, angle 999처럼 넣어도 0~180 범위로 잘라냅니다. */
    degree = clamp_degree(degree);

    /* 각도를 500us~2500us 사이의 펄스 폭으로 변환합니다. */
    int pulse_us = APP_SERVO_MIN_US +
                   ((APP_SERVO_MAX_US - APP_SERVO_MIN_US) * degree) / 180;
    /* 펄스 폭을 LEDC duty 값으로 변환합니다. */
    uint32_t duty = pulse_us_to_duty(pulse_us);

    /* 모니터에서 어떤 각도/펄스를 보냈는지 확인할 수 있게 로그를 찍습니다. */
    ESP_LOGI(TAG, "servo angle=%d degree pulse=%d us", degree, pulse_us);
    /* 계산한 duty 값을 LEDC 채널에 설정합니다. */
    ESP_RETURN_ON_ERROR(ledc_set_duty(SERVO_LEDC_MODE, SERVO_LEDC_CHANNEL, duty), TAG, "ledc_set_duty failed");
    /* 설정한 duty 값을 실제 GPIO 출력에 반영합니다. */
    return ledc_update_duty(SERVO_LEDC_MODE, SERVO_LEDC_CHANNEL);
}

esp_err_t servo_sg90_open(void)
{
    /* open 명령은 app_config.h에 정한 열림 각도로 이동합니다. 기본값은 90도입니다. */
    return servo_sg90_set_angle(APP_SERVO_OPEN_DEGREE);
}

esp_err_t servo_sg90_close(void)
{
    /* close 명령은 app_config.h에 정한 닫힘 각도로 이동합니다. 기본값은 0도입니다. */
    return servo_sg90_set_angle(APP_SERVO_CLOSED_DEGREE);
}

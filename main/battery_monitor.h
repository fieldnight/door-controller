#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/*
 * 배터리 전압 측정 결과를 담는 구조체입니다.
 *
 * adc_mv:
 *   ESP32 ADC 핀에 실제로 들어온 전압입니다.
 *
 * battery_mv:
 *   저항 분배 비율을 되돌려 계산한 배터리 원래 전압입니다.
 *
 * raw:
 *   ADC가 직접 읽은 원본 숫자입니다. 보정/배선 문제를 볼 때 도움이 됩니다.
 *
 * calibrated:
 *   ESP32 내부 보정값(eFuse)을 사용해서 mV로 바꿨는지 표시합니다.
 */
typedef struct {
    int raw;
    int adc_mv;
    int battery_mv;
    bool calibrated;
} battery_reading_t;

/* ADC 하드웨어와 보정 기능을 초기화합니다. */
esp_err_t battery_monitor_init(void);

/* 배터리 전압을 한 번 읽습니다. */
esp_err_t battery_monitor_read(battery_reading_t *out_reading);

/* 사람이 읽기 좋게 현재 배터리 상태를 출력합니다. */
void battery_monitor_print(void);

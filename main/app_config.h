#pragma once

#include "driver/gpio.h"
#include "driver/i2c_types.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_oneshot.h"

/*
 * 이 파일은 "하드웨어 설정표"입니다.
 * 센서 핀을 바꾸거나, 서보 각도를 바꾸고 싶으면 거의 여기만 수정하면 됩니다.
 *
 * ESP32 보드에 적힌 P21, P22, P5 같은 이름은 ESP-IDF 코드에서 GPIO_NUM_21, GPIO_NUM_22, GPIO_NUM_5 처럼 씁니다.
 */

/* DS3231 RTC는 I2C 통신을 사용합니다. I2C_NUM_0은 ESP32 안에 있는 첫 번째 I2C 장치를 쓰겠다는 뜻입니다. */


#define APP_I2C_PORT              I2C_NUM_0
/* DS3231의 SDA 선은 ESP32 GPIO21(P21)에 연결합니다. */
#define APP_I2C_SDA_GPIO          GPIO_NUM_21
/* DS3231의 SCL 선은 ESP32 GPIO22(P22)에 연결합니다. */
#define APP_I2C_SCL_GPIO          GPIO_NUM_22
/* I2C 통신 속도입니다. 100kHz는 안정적인 기본 속도입니다. */
#define APP_I2C_FREQ_HZ           100000

/* RFID-RC522는 SPI 통신을 사용합니다. */
/* SPI3_HOST는 ESP32의 VSPI 버스를 쓰겠다는 뜻입니다. */
#define APP_RFID_SPI_HOST         SPI3_HOST
/* RC522 MISO -> ESP32 GPIO19 */
#define APP_RFID_MISO_GPIO        GPIO_NUM_19
/* RC522 MOSI -> ESP32 GPIO23 */
#define APP_RFID_MOSI_GPIO        GPIO_NUM_23
/* RC522 SCK -> ESP32 GPIO18 */
#define APP_RFID_SCLK_GPIO        GPIO_NUM_18
/* RC522 SDA/SS/CS -> ESP32 GPIO5 */
#define APP_RFID_CS_GPIO          GPIO_NUM_5
/* RC522 RST -> ESP32 GPIO27 */
#define APP_RFID_RST_GPIO         GPIO_NUM_27

/* RC522 NFC 리더를 초기화하고 계속 폴링합니다. */
#define APP_RFID_RC522_ENABLED    1

/* SG90 서보모터의 주황색/노란색 신호선은 GPIO13(P13)에 연결합니다. */
#define APP_SERVO_GPIO            GPIO_NUM_13

/*
 * SG90 서보 각도 설정입니다.
 * close 명령은 0도, open 명령은 90도로 움직이게 해두었습니다.
 * 실제 문 구조에 따라 90도가 부족하면 APP_SERVO_OPEN_DEGREE를 120, 150 등으로 바꾸면 됩니다.
 */
#define APP_SERVO_CLOSED_DEGREE   0
#define APP_SERVO_OPEN_DEGREE     90
/* 0도에 해당하는 PWM 펄스 폭입니다. SG90은 보통 500us 근처를 0도로 봅니다. */
#define APP_SERVO_MIN_US          500
/* 180도에 해당하는 PWM 펄스 폭입니다. SG90은 보통 2500us 근처를 180도로 봅니다. */
#define APP_SERVO_MAX_US          2500

/* RFID를 몇 ms마다 한 번씩 확인할지 정합니다. */
#define APP_RFID_POLL_MS          200
/* 스케줄 시간을 몇 ms마다 한 번씩 확인할지 정합니다. 1000ms = 1초입니다. */
#define APP_SCHEDULE_POLL_MS      1000

/* RTC가 빠졌을 때 같은 경고가 모니터를 도배하지 않도록 제한하는 시간입니다. */
#define APP_RTC_WARN_INTERVAL_MS  30000

/* Mutex를 무한정 기다리지 않기 위한 제한 시간입니다. */
#define APP_MUTEX_TIMEOUT_MS      1000

/* Task watchdog 제한 시간입니다. RFID/HCE 통신이 잠깐 느릴 수 있어 넉넉하게 둡니다. */
#define APP_TASK_WDT_TIMEOUT_MS   10000

/* FreeRTOS task stack 크기입니다. health 명령으로 실제 여유량을 보며 조정합니다. */
#define APP_SCHEDULE_TASK_STACK   4096
#define APP_RFID_TASK_STACK       4096
#define APP_CONSOLE_TASK_STACK    4096

/*
 * 배터리 전압 측정 설정입니다.
 *
 * ESP32 ADC 핀에는 배터리를 절대 직접 연결하면 안 됩니다.
 * ADC 입력은 3.3V를 넘으면 위험하므로 반드시 저항 2개로 전압을 나누어 넣어야 합니다.
 *
 * 기본값은 GPIO34(ADC1_CH6)에 아래처럼 연결하는 것을 가정합니다.
 *
 *   배터리 + ---- 100k ---- GPIO34 ---- 47k ---- GND
 *
 * 이 경우 ESP32가 GPIO34에서 읽은 전압에 (100k + 47k) / 47k 를 곱하면
 * 실제 배터리 전압에 가까운 값이 됩니다.
 */
#define APP_BATTERY_MONITOR_ENABLED     1
#define APP_BATTERY_ADC_UNIT            ADC_UNIT_1
#define APP_BATTERY_ADC_CHANNEL         ADC_CHANNEL_6
#define APP_BATTERY_ADC_ATTEN           ADC_ATTEN_DB_12
#define APP_BATTERY_DIVIDER_TOP_OHM     100000
#define APP_BATTERY_DIVIDER_BOTTOM_OHM  47000
#define APP_BATTERY_SAMPLE_COUNT        16

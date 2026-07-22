#pragma once

#include "driver/gpio.h"
#include "driver/i2c_types.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_oneshot.h"

/*
 * Hardware pin map for the bumblebee disposable hive door opener.
 *
 * Board labels such as P16/P4/P19 are ESP32 GPIO numbers:
 * P16 == GPIO16, P4 == GPIO4, and so on.
 */

/* TCRT5000 / HW-006 passage sensors.
 *
 * Each tunnel uses two sensors. Direction is determined by the order in which
 * the two sensors are blocked:
 *   entrance tunnel: sensor 1 -> sensor 2 = entrance-in
 *                    sensor 2 -> sensor 1 = entrance-out
 *   exit tunnel:     sensor 1 -> sensor 2 = exit-out
 *                    sensor 2 -> sensor 1 = exit-in
 */
#define APP_ENTRANCE_SENSOR_1_GPIO GPIO_NUM_16
#define APP_ENTRANCE_SENSOR_2_GPIO GPIO_NUM_4
#define APP_EXIT_SENSOR_1_GPIO     GPIO_NUM_17
#define APP_EXIT_SENSOR_2_GPIO     GPIO_NUM_18
#define APP_TCRT_ACTIVE_LEVEL      0
#define APP_TCRT_SAMPLE_MS         20
#define APP_TCRT_SEQUENCE_MS       2500

/* DS3231 / HW-084 RTC over I2C. */
#define APP_I2C_PORT              I2C_NUM_0
#define APP_I2C_SDA_GPIO          GPIO_NUM_21
#define APP_I2C_SCL_GPIO          GPIO_NUM_22
#define APP_I2C_FREQ_HZ           100000

/* RFID-RC522 over SPI. IRQ is not connected. */
#define APP_RFID_SPI_HOST         SPI3_HOST
#define APP_RFID_CS_GPIO          GPIO_NUM_27
#define APP_RFID_SCLK_GPIO        GPIO_NUM_25
#define APP_RFID_MOSI_GPIO        GPIO_NUM_26
#define APP_RFID_MISO_GPIO        GPIO_NUM_32
#define APP_RFID_RST_GPIO         GPIO_NUM_33
#define APP_RFID_RC522_ENABLED    1

/* SG90 servo. */
#define APP_SERVO_GPIO            GPIO_NUM_19
#define APP_SERVO_CLOSED_DEGREE   0
#define APP_SERVO_OPEN_DEGREE     90
/* One orange plate is used as a three-position gate:
 *   left hole  = exit
 *   right hole = entrance
 * Tune these two angles on the real enclosure if the plate is reversed.
 */
#define APP_SERVO_EXIT_CLOSED_DEGREE     45
#define APP_SERVO_ENTRANCE_CLOSED_DEGREE 135
#define APP_SERVO_MIN_US          500
#define APP_SERVO_MAX_US          2500
#define APP_SERVO_ACK_DEGREES     15
#define APP_SERVO_ACK_HOLD_MS     120

/* Polling intervals. */
#define APP_RFID_POLL_MS          200
#define APP_SCHEDULE_POLL_MS      1000
#define APP_RTC_WARN_INTERVAL_MS  30000

/* DHT11 temperature/humidity sensor.
 * DHT11 uses one DATA line. Connect the 3-pin sensor DATA/OUT/SIG line here.
 */
#define APP_DHT22_ENABLED         1
#define APP_DHT22_GPIO            GPIO_NUM_13
#define APP_DHT22_WARMUP_MS       2000
#define APP_DHT22_SAMPLE_MS       600000
#define APP_DHT22_START_MS        20
#define APP_DHT22_READ_TIMEOUT_US 150

/* Mutex/task safety settings. */
#define APP_MUTEX_TIMEOUT_MS      1000
#define APP_TASK_WDT_TIMEOUT_MS   10000
#define APP_SCHEDULE_TASK_STACK   4096
#define APP_RFID_TASK_STACK       8192
#define APP_CONSOLE_TASK_STACK    4096
#define APP_PASSAGE_TASK_STACK    4096
#define APP_CLIMATE_TASK_STACK    4096

/* Battery-life measurement is intentionally disabled for this wiring revision. */
#define APP_BATTERY_MONITOR_ENABLED     0
#define APP_BATTERY_ADC_UNIT            ADC_UNIT_1
#define APP_BATTERY_ADC_CHANNEL         ADC_CHANNEL_6
#define APP_BATTERY_ADC_ATTEN           ADC_ATTEN_DB_12
#define APP_BATTERY_DIVIDER_TOP_OHM     100000
#define APP_BATTERY_DIVIDER_BOTTOM_OHM  47000
#define APP_BATTERY_SAMPLE_COUNT        16

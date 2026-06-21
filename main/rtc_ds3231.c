#include "rtc_ds3231.h"

#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "driver/i2c.h"
#include "esp_check.h"
#include "esp_log.h"

/* DS3231 RTC 모듈의 I2C 주소입니다. 대부분의 DS3231은 0x68을 씁니다. */
#define DS3231_ADDR          0x68
/* 시간 데이터가 시작되는 레지스터 주소입니다. 초, 분, 시, 요일, 일, 월, 년 순서로 읽습니다. */
#define DS3231_REG_SECONDS   0x00
/* 제어 레지스터입니다. 여기서는 RTC 발진기 동작을 기본 상태로 맞추는 데 씁니다. */
#define DS3231_REG_CONTROL   0x0E

static const char *TAG = "rtc_ds3231";

static uint8_t dec_to_bcd(int value)
{
    /* DS3231은 21 같은 숫자를 0x21 형태의 BCD로 저장하므로 변환이 필요합니다. */
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

static int bcd_to_dec(uint8_t value)
{
    /* DS3231에서 읽은 BCD 값을 사람이 쓰는 10진수로 바꿉니다. */
    return ((value >> 4) * 10) + (value & 0x0F);
}

esp_err_t rtc_ds3231_init(void)
{
    /* ESP32 I2C 설정 구조체입니다. SDA/SCL 핀과 통신 속도를 지정합니다. */
    i2c_config_t config = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = APP_I2C_SDA_GPIO,
        .scl_io_num = APP_I2C_SCL_GPIO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = APP_I2C_FREQ_HZ,
        .clk_flags = 0,
    };

    /* 위에서 만든 I2C 설정을 ESP-IDF 드라이버에 적용합니다. */
    ESP_RETURN_ON_ERROR(i2c_param_config(APP_I2C_PORT, &config), TAG, "i2c_param_config failed");
    /* I2C 드라이버를 설치합니다. 이미 설치되어 있으면 그 상태를 정상으로 봅니다. */
    esp_err_t install_result = i2c_driver_install(APP_I2C_PORT, config.mode, 0, 0, 0);
    if (install_result != ESP_OK && install_result != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "i2c_driver_install failed: %s", esp_err_to_name(install_result));
        return install_result;
    }

    /* 제어 레지스터에 0x00을 써서 DS3231을 일반 동작 상태로 둡니다. */
    uint8_t data[2] = { DS3231_REG_CONTROL, 0x00 };
    /* 실제로 DS3231에 한 번 써봅니다. 이게 실패하면 배선/VCC/GND 문제일 가능성이 큽니다. */
    return i2c_master_write_to_device(APP_I2C_PORT, DS3231_ADDR, data, sizeof(data), pdMS_TO_TICKS(100));
}

esp_err_t rtc_ds3231_get_time(rtc_datetime_t *out_time)
{
    /* 결과를 담을 포인터가 NULL이면 잘못된 호출입니다. */
    if (out_time == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 0x00 레지스터부터 7바이트를 읽겠다는 뜻입니다. */
    uint8_t reg = DS3231_REG_SECONDS;
    /* 초, 분, 시, 요일, 일, 월, 년 총 7바이트를 받을 배열입니다. */
    uint8_t data[7] = {0};
    /* DS3231에 시작 주소를 쓰고, 바로 이어서 7바이트를 읽습니다. */
    ESP_RETURN_ON_ERROR(
        i2c_master_write_read_device(APP_I2C_PORT, DS3231_ADDR, &reg, 1, data, sizeof(data), pdMS_TO_TICKS(100)),
        TAG,
        "read time failed"
    );

    /* 초 레지스터의 최상위 비트는 제어 비트라서 0x7F로 필요한 부분만 남깁니다. */
    out_time->second = bcd_to_dec(data[0] & 0x7F);
    /* 분 값도 BCD에서 10진수로 바꿉니다. */
    out_time->minute = bcd_to_dec(data[1] & 0x7F);
    /* 시 값은 24시간 모드 기준으로 읽습니다. */
    out_time->hour = bcd_to_dec(data[2] & 0x3F); /* 24-hour mode */
    /* 날짜 값을 읽습니다. */
    out_time->day = bcd_to_dec(data[4] & 0x3F);
    /* 월 값을 읽습니다. */
    out_time->month = bcd_to_dec(data[5] & 0x1F);
    /* DS3231은 00~99년만 저장하므로 2000을 더해 2026 같은 형태로 만듭니다. */
    out_time->year = 2000 + bcd_to_dec(data[6]);

    /* 읽은 시간이 말이 되는 범위인지 검사합니다. */
    return rtc_datetime_is_valid(out_time) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t rtc_ds3231_set_time(const rtc_datetime_t *time)
{
    /* 사용자가 넣은 시간이 말이 안 되면 RTC에 쓰지 않습니다. */
    if (!rtc_datetime_is_valid(time)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 요일 계산을 위해 C 표준 시간 구조체로 잠깐 변환합니다. */
    struct tm tm_time = {
        .tm_year = time->year - 1900,
        .tm_mon = time->month - 1,
        .tm_mday = time->day,
    };
    /* mktime을 호출하면 tm_wday 필드에 요일이 계산됩니다. */
    mktime(&tm_time);
    /* DS3231 요일은 1~7 규칙을 쓰므로 tm_wday(0~6)에 1을 더합니다. */
    int ds3231_day_of_week = tm_time.tm_wday + 1; /* DS3231 convention: 1-7 */

    /* DS3231에 쓸 데이터입니다. 첫 바이트는 시작 레지스터, 뒤에는 실제 시간 값입니다. */
    uint8_t data[8] = {
        DS3231_REG_SECONDS,
        dec_to_bcd(time->second),
        dec_to_bcd(time->minute),
        dec_to_bcd(time->hour),
        dec_to_bcd(ds3231_day_of_week),
        dec_to_bcd(time->day),
        dec_to_bcd(time->month),
        dec_to_bcd(time->year - 2000),
    };

    /* 변환한 시간 데이터를 DS3231에 씁니다. */
    return i2c_master_write_to_device(APP_I2C_PORT, DS3231_ADDR, data, sizeof(data), pdMS_TO_TICKS(100));
}

bool rtc_datetime_is_valid(const rtc_datetime_t *time)
{
    /* 포인터가 비어 있으면 유효한 시간이 아닙니다. */
    if (time == NULL) {
        return false;
    }
    /* 프로젝트에서는 2024~2099년만 정상 범위로 봅니다. */
    if (time->year < 2024 || time->year > 2099) {
        return false;
    }
    /* 월/일 범위를 간단히 검사합니다. */
    if (time->month < 1 || time->month > 12 || time->day < 1 || time->day > 31) {
        return false;
    }
    /* 시/분/초 범위를 검사합니다. */
    if (time->hour < 0 || time->hour > 23 || time->minute < 0 || time->minute > 59 || time->second < 0 || time->second > 59) {
        return false;
    }

    /* 위 검사를 모두 통과하면 일단 사용할 수 있는 시간으로 봅니다. */
    return true;
}

void rtc_datetime_to_string(const rtc_datetime_t *time, char *buffer, size_t buffer_len)
{
    /* 출력 버퍼가 없으면 아무것도 하지 않습니다. */
    if (buffer == NULL || buffer_len == 0) {
        return;
    }
    /* 시간 포인터가 없으면 "(null)"이라고 표시합니다. */
    if (time == NULL) {
        snprintf(buffer, buffer_len, "(null)");
        return;
    }

    /* 사람이 읽기 쉬운 YYYY-MM-DD HH:MM:SS 형식 문자열로 만듭니다. */
    snprintf(
        buffer,
        buffer_len,
        "%04d-%02d-%02d %02d:%02d:%02d",
        time->year,
        time->month,
        time->day,
        time->hour,
        time->minute,
        time->second
    );
}

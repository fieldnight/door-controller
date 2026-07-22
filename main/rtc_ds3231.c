#include "rtc_ds3231.h"

#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* DS3231 RTC 모듈은 I2C 주소 0x68을 사용합니다. */
#define DS3231_ADDR          0x68
/* DS3231에서 초/분/시/날짜 정보가 시작되는 첫 레지스터 주소입니다. */
#define DS3231_REG_SECONDS   0x00
/* DS3231 제어 레지스터입니다. 기본 동작 상태로 맞출 때 사용합니다. */
#define DS3231_REG_CONTROL   0x0E
/* I2C 한 번 통신을 최대 100ms까지만 기다립니다. 센서가 빠져 있어도 무한 대기하지 않게 하기 위함입니다. */
#define DS3231_I2C_TIMEOUT_MS 100

static const char *TAG = "rtc_ds3231";

/*
 * 새 ESP-IDF I2C 드라이버는 "버스"와 "장치"를 핸들 포인터로 관리합니다.
 *
 * s_i2c_bus:
 *   ESP32의 I2C 선 묶음입니다. 여기서는 SDA=GPIO21, SCL=GPIO22 한 세트를 뜻합니다.
 *
 * s_ds3231_dev:
 *   그 I2C 선에 연결된 DS3231 RTC 한 개를 뜻합니다.
 *
 * static 전역 변수로 둔 이유:
 *   init()에서 한 번 만든 뒤, get_time()과 set_time()에서 계속 재사용해야 하기 때문입니다.
 */
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_ds3231_dev = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;

static bool lock_i2c(void)
{
    return s_i2c_mutex != NULL &&
           xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(DS3231_I2C_TIMEOUT_MS)) == pdTRUE;
}

static void unlock_i2c(void)
{
    if (s_i2c_mutex != NULL) {
        xSemaphoreGive(s_i2c_mutex);
    }
}

static uint8_t dec_to_bcd(int value)
{
    /*
     * DS3231은 21 같은 숫자를 일반 정수 21로 저장하지 않고 0x21 형태의 BCD로 저장합니다.
     * 예: 59 -> 0x59
     */
    return (uint8_t)(((value / 10) << 4) | (value % 10));
}

static int bcd_to_dec(uint8_t value)
{
    /*
     * DS3231에서 읽은 BCD 값을 사람이 쓰는 10진수로 되돌립니다.
     * 예: 0x59 -> 59
     */
    return ((value >> 4) * 10) + (value & 0x0F);
}

esp_err_t rtc_ds3231_init(void)
{
    /*
     * 이미 초기화되어 있으면 다시 만들지 않습니다.
     * 임베디드에서는 같은 드라이버를 중복 생성하면 메모리 낭비나 충돌이 생길 수 있습니다.
     */
    if (s_ds3231_dev != NULL) {
        return ESP_OK;
    }

    /*
     * I2C 버스 설정입니다.
     * 쉽게 말하면 "ESP32의 어떤 핀을 RTC 통신선으로 쓸지" 정하는 부분입니다.
     */
    i2c_master_bus_config_t bus_config = {
        .i2c_port = APP_I2C_PORT,
        .sda_io_num = APP_I2C_SDA_GPIO,
        .scl_io_num = APP_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    /*
     * 위 설정으로 실제 I2C 버스를 생성합니다.
     * 성공하면 s_i2c_bus에 "앞으로 이 버스를 써라"라는 핸들이 들어갑니다.
     */
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &s_i2c_bus), TAG, "i2c_new_master_bus failed");

    /*
     * DS3231이라는 I2C 장치를 버스에 등록합니다.
     * 주소 0x68, 7비트 주소 방식, 100kHz 속도를 사용합니다.
     */
    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = DS3231_ADDR,
        .scl_speed_hz = APP_I2C_FREQ_HZ,
    };

    /*
     * 성공하면 s_ds3231_dev에 "DS3231 장치 핸들"이 들어갑니다.
     * 이후부터는 주소를 매번 직접 쓰지 않고 이 핸들로 읽고 씁니다.
     */
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_config, &s_ds3231_dev), TAG, "i2c add DS3231 failed");

    if (s_i2c_mutex == NULL) {
        s_i2c_mutex = xSemaphoreCreateMutex();
        if (s_i2c_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    /*
     * DS3231 제어 레지스터를 기본값 0x00으로 맞춥니다.
     * 배열 첫 바이트는 "쓸 레지스터 주소", 두 번째 바이트는 "쓸 값"입니다.
     */
    uint8_t data[2] = { DS3231_REG_CONTROL, 0x00 };

    /*
     * 실제로 DS3231에 2바이트를 보냅니다.
     * 여기서 실패하면 VCC/GND/SDA/SCL 배선 문제일 가능성이 큽니다.
     */
    if (!lock_i2c()) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = i2c_master_transmit(s_ds3231_dev, data, sizeof(data), DS3231_I2C_TIMEOUT_MS);
    unlock_i2c();
    ESP_RETURN_ON_ERROR(err, TAG, "write control failed");

    /*
     * 백업 배터리가 없었던 새 RTC는 2000년 등 프로젝트 범위 밖의 값을 가질 수 있습니다.
     * 폰 payload는 시/분만 보내므로 날짜가 무효하면 상대 날짜 계산용 기준일을 한 번 넣습니다.
     */
    rtc_datetime_t current;
    esp_err_t clock_read_err = rtc_ds3231_get_time(&current);
    /*
     * rtc_ds3231_get_time()은 I2C 전송은 성공했어도 RTC의 날짜가 프로젝트
     * 범위 밖이면 ESP_ERR_INVALID_RESPONSE를 반환한다. 새 RTC(백업 배터리
     * 미장착/방전 포함)는 보통 2000년으로 시작하므로, 이때 기준 시각을
     * 기록해 두고 다음 NFC 카드의 휴대폰 시간으로 정확히 보정한다.
     */
    if (clock_read_err == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW(
            TAG,
            "RTC replied at I2C address 0x%02X, but its calendar is invalid (new module / flat backup battery likely). Writing baseline time.",
            DS3231_ADDR
        );
        const rtc_datetime_t baseline = {
            .year = 2024,
            .month = 1,
            .day = 1,
            .hour = 0,
            .minute = 0,
            .second = 0,
        };
        esp_err_t baseline_err = rtc_ds3231_set_time(&baseline);
        if (baseline_err == ESP_OK) {
            ESP_LOGI(TAG, "RTC baseline written. Present time will be corrected by the next phone NFC time APDU.");
        } else {
            ESP_LOGE(TAG, "RTC replied but baseline write failed: %s", esp_err_to_name(baseline_err));
        }
        return baseline_err;
    }
    return ESP_OK;
}

esp_err_t rtc_ds3231_get_time(rtc_datetime_t *out_time)
{
    /* 결과를 담을 포인터가 없으면 함수가 값을 넣을 곳이 없으므로 에러를 반환합니다. */
    if (out_time == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* RTC 장치가 초기화되지 않았다면 읽을 수 없으므로 에러를 반환합니다. */
    if (s_ds3231_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 0x00 레지스터부터 읽겠다고 DS3231에 알려줄 주소 바이트입니다. */
    uint8_t reg = DS3231_REG_SECONDS;
    /* DS3231에서 초, 분, 시, 요일, 일, 월, 년 총 7바이트를 받습니다. */
    uint8_t data[7] = {0};

    /*
     * i2c_master_transmit_receive()는 "먼저 주소를 보내고, 이어서 데이터를 읽는" 함수입니다.
     * DS3231 같은 레지스터 기반 센서에서 가장 흔하게 쓰는 읽기 방식입니다.
     */
    if (!lock_i2c()) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = i2c_master_transmit_receive(
        s_ds3231_dev,
        &reg,
        1,
        data,
        sizeof(data),
        DS3231_I2C_TIMEOUT_MS
    );
    unlock_i2c();
    ESP_RETURN_ON_ERROR(err, TAG, "read time failed");

    /* 초 레지스터의 최상위 비트는 시간 값이 아니므로 0x7F로 가리고 읽습니다. */
    out_time->second = bcd_to_dec(data[0] & 0x7F);
    /* 분 값도 BCD에서 10진수로 바꿉니다. */
    out_time->minute = bcd_to_dec(data[1] & 0x7F);
    /* 시 값은 24시간 모드 기준으로 읽습니다. */
    out_time->hour = bcd_to_dec(data[2] & 0x3F);
    /* 날짜, 월, 년도 순서대로 구조체에 넣습니다. */
    out_time->day = bcd_to_dec(data[4] & 0x3F);
    out_time->month = bcd_to_dec(data[5] & 0x1F);
    out_time->year = 2000 + bcd_to_dec(data[6]);

    /* 말이 안 되는 시간이 읽혔다면 배선이나 RTC 데이터 이상으로 보고 에러를 반환합니다. */
    if (!rtc_datetime_is_valid(out_time)) {
        ESP_LOGW(
            TAG,
            "RTC I2C read completed but decoded calendar is invalid: %04d-%02d-%02d %02d:%02d:%02d",
            out_time->year,
            out_time->month,
            out_time->day,
            out_time->hour,
            out_time->minute,
            out_time->second
        );
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t rtc_ds3231_set_time(const rtc_datetime_t *time)
{
    /* 사용자가 넣은 시간이 말이 되는 범위인지 먼저 검사합니다. */
    if (!rtc_datetime_is_valid(time)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* RTC 장치가 초기화되지 않았다면 쓸 수 없으므로 에러를 반환합니다. */
    if (s_ds3231_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /*
     * DS3231에는 요일 값도 들어갑니다.
     * 사용자가 요일을 직접 입력하지 않아도 되도록 C 표준 함수 mktime()으로 요일을 계산합니다.
     */
    struct tm tm_time = {
        .tm_year = time->year - 1900,
        .tm_mon = time->month - 1,
        .tm_mday = time->day,
    };
    mktime(&tm_time);

    /*
     * tm_wday는 0~6이고 DS3231 요일 칸은 보통 1~7을 씁니다.
     * 그래서 1을 더해서 저장합니다.
     */
    int ds3231_day_of_week = tm_time.tm_wday + 1;

    /*
     * DS3231에 쓸 데이터 배열입니다.
     * 첫 바이트는 시작 레지스터 주소이고, 뒤의 7바이트가 실제 시간 값입니다.
     */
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
    if (!lock_i2c()) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = i2c_master_transmit(s_ds3231_dev, data, sizeof(data), DS3231_I2C_TIMEOUT_MS);
    unlock_i2c();
    return err;
}

esp_err_t rtc_ds3231_set_clock(int hour, int minute)
{
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return ESP_ERR_INVALID_ARG;
    }

    rtc_datetime_t time = {
        .year = 2024,
        .month = 1,
        .day = 1,
        .hour = hour,
        .minute = minute,
        .second = 0,
    };

    rtc_datetime_t current;
    if (rtc_ds3231_get_time(&current) == ESP_OK && rtc_datetime_is_valid(&current)) {
        time.year = current.year;
        time.month = current.month;
        time.day = current.day;
    }

    return rtc_ds3231_set_time(&time);
}

bool rtc_datetime_is_valid(const rtc_datetime_t *time)
{
    /* 포인터가 비어 있으면 검사할 시간이 없으므로 false입니다. */
    if (time == NULL) {
        return false;
    }
    /* 이 프로젝트에서는 2024~2099년을 정상 범위로 봅니다. */
    if (time->year < 2024 || time->year > 2099) {
        return false;
    }
    /* 월과 날짜가 기본 범위를 벗어나면 잘못된 시간입니다. */
    if (time->month < 1 || time->month > 12 || time->day < 1 || time->day > 31) {
        return false;
    }
    /* 시, 분, 초가 정상 범위를 벗어나면 잘못된 시간입니다. */
    if (time->hour < 0 || time->hour > 23 || time->minute < 0 || time->minute > 59 || time->second < 0 || time->second > 59) {
        return false;
    }

    return true;
}

void rtc_datetime_to_string(const rtc_datetime_t *time, char *buffer, size_t buffer_len)
{
    /* 출력 버퍼가 없으면 문자열을 만들 수 없으므로 아무것도 하지 않습니다. */
    if (buffer == NULL || buffer_len == 0) {
        return;
    }
    /* 시간 포인터가 없으면 디버깅하기 쉽게 "(null)"이라고 적습니다. */
    if (time == NULL) {
        snprintf(buffer, buffer_len, "(null)");
        return;
    }

    /* 사람이 읽기 쉬운 YYYY-MM-DD HH:MM:SS 형식으로 바꿉니다. */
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

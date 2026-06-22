#include "nfc_payload.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"

/*
 * 모바일 HCE payload 규격입니다.
 *
 * 기본 형식:
 *   WBEE|title|mode|start|end
 *
 * 현재 지원하는 mode:
 *   open             start 시간에 매일 open
 *   close            end 시간에 매일 close
 *   cycle            start 시간 open + end 시간 close
 *   open_now         찍는 즉시 open
 *   close_now        찍는 즉시 close
 *   alternate_days   이틀 단위 반복. start는 close_first 또는 open_first
 *   window           start~end 시간에만 open. 예: 09:00~14:00
 *   lock_days        start에 적은 일수만큼 close 유지 후 open. 예: start=3
 *
 * 실제 기본 카드 5개 예:
 *   WBEE|바로열기|open_now||
 *   WBEE|바로닫기|close_now||
 *   WBEE|격일반복|alternate_days|close_first|
 *   WBEE|오전개방|window|09:00|14:00
 *   WBEE|농약잠금|lock_days|3|
 */

static bool parse_hhmm(const char *text, int *out_hour, int *out_minute)
{
    /* 시간이 비어 있으면 실패입니다. */
    if (text == NULL || out_hour == NULL || out_minute == NULL || text[0] == '\0') {
        return false;
    }

    /* HH:MM 형태를 hour와 minute 숫자로 나눕니다. */
    int hour = 0;
    int minute = 0;
    if (sscanf(text, "%d:%d", &hour, &minute) != 2) {
        return false;
    }

    /* 시간 범위가 말이 되는지 확인합니다. */
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }

    *out_hour = hour;
    *out_minute = minute;
    return true;
}

static bool parse_positive_int(const char *text, int *out_value)
{
    /* lock_days의 3 같은 값을 읽는 함수입니다. */
    if (text == NULL || text[0] == '\0' || out_value == NULL) {
        return false;
    }

    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value <= 0 || value > 365) {
        return false;
    }

    *out_value = (int)value;
    return true;
}

static esp_err_t parse_mode(const char *text, nfc_payload_mode_t *out_mode)
{
    /* mode 문자열을 C enum 값으로 바꿉니다. */
    if (text == NULL || out_mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(text, "open") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_OPEN;
        return ESP_OK;
    }
    if (strcmp(text, "close") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_CLOSE;
        return ESP_OK;
    }
    if (strcmp(text, "cycle") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_CYCLE;
        return ESP_OK;
    }
    if (strcmp(text, "open_now") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_OPEN_NOW;
        return ESP_OK;
    }
    if (strcmp(text, "close_now") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_CLOSE_NOW;
        return ESP_OK;
    }
    if (strcmp(text, "alternate_days") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_ALTERNATE_DAYS;
        return ESP_OK;
    }
    if (strcmp(text, "window") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_WINDOW;
        return ESP_OK;
    }
    if (strcmp(text, "lock_days") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_LOCK_DAYS;
        return ESP_OK;
    }

    return ESP_ERR_INVALID_ARG;
}

static void split_payload_fields(char *copy, char **fields, size_t field_count)
{
    /*
     * strtok_r는 빈 필드를 건너뛰는 특성이 있어서 "close_now||" 같은 payload를 다루기 불편합니다.
     * 그래서 여기서는 | 문자를 직접 찾아서 빈 칸도 하나의 필드로 유지합니다.
     */
    char *cursor = copy;

    for (size_t i = 0; i < field_count; i++) {
        fields[i] = cursor;
        char *separator = strchr(cursor, '|');
        if (separator == NULL) {
            for (size_t j = i + 1; j < field_count; j++) {
                fields[j] = "";
            }
            return;
        }
        *separator = '\0';
        cursor = separator + 1;
    }
}

static bool time_is_in_window(const rtc_datetime_t *now, const nfc_payload_t *payload)
{
    /* 현재 시간이 window 시작~끝 사이인지 확인합니다. */
    int now_minutes = now->hour * 60 + now->minute;
    int start_minutes = payload->start_hour * 60 + payload->start_minute;
    int end_minutes = payload->end_hour * 60 + payload->end_minute;

    if (start_minutes <= end_minutes) {
        return now_minutes >= start_minutes && now_minutes < end_minutes;
    }

    /*
     * 혹시 22:00~06:00처럼 자정을 넘어가는 window가 생기면,
     * 시작 이후 또는 끝 이전이면 열린 시간으로 봅니다.
     */
    return now_minutes >= start_minutes || now_minutes < end_minutes;
}

esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload)
{
    /* 입력 문자열과 결과 구조체가 모두 있어야 합니다. */
    if (text == NULL || out_payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 원본 문자열을 직접 자르지 않기 위해 복사본을 만듭니다. */
    char copy[NFC_PAYLOAD_MAX_LEN] = {0};
    size_t text_len = strnlen(text, sizeof(copy));
    if (text_len == 0 || text_len >= sizeof(copy)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(copy, text, text_len);

    /* WBEE, title, mode, start, end 총 5칸으로 나눕니다. */
    char *fields[5] = {0};
    split_payload_fields(copy, fields, 5);

    const char *prefix = fields[0];
    const char *title = fields[1];
    const char *mode_text = fields[2];
    const char *start_text = fields[3];
    const char *end_text = fields[4];

    /* 우리 시스템 payload는 반드시 WBEE로 시작해야 합니다. */
    if (prefix == NULL || strcmp(prefix, "WBEE") != 0 || title == NULL || title[0] == '\0' ||
        mode_text == NULL || mode_text[0] == '\0') {
        return ESP_ERR_INVALID_RESPONSE;
    }

    memset(out_payload, 0, sizeof(*out_payload));
    snprintf(out_payload->title, sizeof(out_payload->title), "%s", title);

    esp_err_t mode_result = parse_mode(mode_text, &out_payload->mode);
    if (mode_result != ESP_OK) {
        return mode_result;
    }

    /* mode별로 필요한 값을 검사합니다. */
    switch (out_payload->mode) {
    case NFC_PAYLOAD_MODE_OPEN:
        if (!parse_hhmm(start_text, &out_payload->start_hour, &out_payload->start_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case NFC_PAYLOAD_MODE_CLOSE:
        if (!parse_hhmm(end_text, &out_payload->end_hour, &out_payload->end_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case NFC_PAYLOAD_MODE_CYCLE:
    case NFC_PAYLOAD_MODE_WINDOW:
        if (!parse_hhmm(start_text, &out_payload->start_hour, &out_payload->start_minute) ||
            !parse_hhmm(end_text, &out_payload->end_hour, &out_payload->end_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case NFC_PAYLOAD_MODE_OPEN_NOW:
    case NFC_PAYLOAD_MODE_CLOSE_NOW:
        /* 즉시 동작 카드는 추가 시간이 필요 없습니다. */
        break;
    case NFC_PAYLOAD_MODE_ALTERNATE_DAYS:
        /*
         * close_first: 찍은 날은 닫힘, 다음 날은 열림
         * open_first: 찍은 날은 열림, 다음 날은 닫힘
         */
        if (start_text == NULL || start_text[0] == '\0' || strcmp(start_text, "close_first") == 0) {
            out_payload->close_first = true;
        } else if (strcmp(start_text, "open_first") == 0) {
            out_payload->close_first = false;
        } else {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case NFC_PAYLOAD_MODE_LOCK_DAYS:
        if (!parse_positive_int(start_text, &out_payload->days)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

esp_err_t nfc_payload_apply(const nfc_payload_t *payload)
{
    /* payload가 없으면 적용할 수 없습니다. */
    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    switch (payload->mode) {
    case NFC_PAYLOAD_MODE_OPEN:
        /* 매일 start 시간에 open합니다. */
        return schedule_set_daily(payload->start_hour, payload->start_minute, SCHEDULE_ACTION_OPEN);

    case NFC_PAYLOAD_MODE_CLOSE:
        /* 매일 end 시간에 close합니다. */
        return schedule_set_daily(payload->end_hour, payload->end_minute, SCHEDULE_ACTION_CLOSE);

    case NFC_PAYLOAD_MODE_CYCLE:
        /* 매일 start 시간 open, end 시간 close입니다. */
        return schedule_set_cycle(payload->start_hour, payload->start_minute, payload->end_hour, payload->end_minute);

    case NFC_PAYLOAD_MODE_OPEN_NOW:
        /* 찍는 즉시 열고, 이전 예약은 끕니다. */
        schedule_disable();
        return servo_sg90_open();

    case NFC_PAYLOAD_MODE_CLOSE_NOW:
        /* 찍는 즉시 닫고, 이전 예약은 끕니다. */
        schedule_disable();
        return servo_sg90_close();

    case NFC_PAYLOAD_MODE_WINDOW: {
        /*
         * 매일 start~end 사이만 열립니다.
         * 스케줄을 저장한 뒤, 지금 시간이 그 창 안이면 즉시 열고 아니면 즉시 닫습니다.
         */
        esp_err_t schedule_result = schedule_set_cycle(
            payload->start_hour,
            payload->start_minute,
            payload->end_hour,
            payload->end_minute
        );
        if (schedule_result != ESP_OK) {
            return schedule_result;
        }

        rtc_datetime_t now;
        esp_err_t rtc_result = rtc_ds3231_get_time(&now);
        if (rtc_result != ESP_OK) {
            return schedule_result;
        }

        return time_is_in_window(&now, payload) ? servo_sg90_open() : servo_sg90_close();
    }

    case NFC_PAYLOAD_MODE_ALTERNATE_DAYS: {
        /*
         * 이틀 단위 반복입니다.
         * close_first면 찍은 날은 닫고, 다음 날은 열고, 그 다음 날은 닫습니다.
         */
        rtc_datetime_t now;
        esp_err_t rtc_result = rtc_ds3231_get_time(&now);
        if (rtc_result != ESP_OK) {
            return rtc_result;
        }

        esp_err_t schedule_result = schedule_set_alternate_days(&now, payload->close_first);
        if (schedule_result != ESP_OK) {
            return schedule_result;
        }

        return payload->close_first ? servo_sg90_close() : servo_sg90_open();
    }

    case NFC_PAYLOAD_MODE_LOCK_DAYS: {
        /*
         * 농약 살포 같은 상황입니다.
         * 찍는 즉시 닫고, 지정한 일수 뒤 같은 시각에 자동으로 엽니다.
         */
        rtc_datetime_t now;
        esp_err_t rtc_result = rtc_ds3231_get_time(&now);
        if (rtc_result != ESP_OK) {
            return rtc_result;
        }

        esp_err_t schedule_result = schedule_set_lock_days(&now, payload->days);
        if (schedule_result != ESP_OK) {
            return schedule_result;
        }

        return servo_sg90_close();
    }

    default:
        return ESP_ERR_INVALID_ARG;
    }
}

const char *nfc_payload_mode_name(nfc_payload_mode_t mode)
{
    switch (mode) {
    case NFC_PAYLOAD_MODE_OPEN:
        return "open";
    case NFC_PAYLOAD_MODE_CLOSE:
        return "close";
    case NFC_PAYLOAD_MODE_CYCLE:
        return "cycle";
    case NFC_PAYLOAD_MODE_OPEN_NOW:
        return "open_now";
    case NFC_PAYLOAD_MODE_CLOSE_NOW:
        return "close_now";
    case NFC_PAYLOAD_MODE_ALTERNATE_DAYS:
        return "alternate_days";
    case NFC_PAYLOAD_MODE_WINDOW:
        return "window";
    case NFC_PAYLOAD_MODE_LOCK_DAYS:
        return "lock_days";
    default:
        return "unknown";
    }
}

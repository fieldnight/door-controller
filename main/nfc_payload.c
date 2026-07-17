#include "nfc_payload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"

#define NFC_PAYLOAD_FIELD_COUNT 7

static bool parse_hhmm(const char *text, int *out_hour, int *out_minute)
{
    if (text == NULL || text[0] == '\0' || out_hour == NULL || out_minute == NULL) {
        return false;
    }
    int hour;
    int minute;
    char trailing;
    if (sscanf(text, "%d:%d%c", &hour, &minute, &trailing) != 2 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }
    *out_hour = hour;
    *out_minute = minute;
    return true;
}

static bool parse_positive_int(const char *text, int *out_value)
{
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

static bool parse_repeat(const char *text, bool default_value, bool *out_repeat)
{
    if (out_repeat == NULL) {
        return false;
    }
    if (text == NULL || text[0] == '\0') {
        *out_repeat = default_value;
        return true;
    }
    if (strcmp(text, "1") == 0) {
        *out_repeat = true;
        return true;
    }
    if (strcmp(text, "0") == 0) {
        *out_repeat = false;
        return true;
    }
    return false;
}

static esp_err_t parse_mode(const char *text, nfc_payload_mode_t *out_mode)
{
    if (text == NULL || out_mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(text, "open_now") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_OPEN_NOW;
    } else if (strcmp(text, "close_now") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_CLOSE_NOW;
    } else if (strcmp(text, "open_at") == 0 || strcmp(text, "open") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_OPEN_AT;
    } else if (strcmp(text, "close_at") == 0 || strcmp(text, "close") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_CLOSE_AT;
    } else if (strcmp(text, "window") == 0 || strcmp(text, "cycle") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_WINDOW;
    } else if (strcmp(text, "alternate_24h") == 0 || strcmp(text, "alternate_days") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_ALTERNATE_24H;
    } else if (strcmp(text, "lock_days") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_LOCK_DAYS;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static void split_payload_fields(char *copy, char **fields, size_t field_count)
{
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

esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload)
{
    if (text == NULL || out_payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char copy[NFC_PAYLOAD_MAX_LEN] = {0};
    size_t text_len = strnlen(text, sizeof(copy));
    if (text_len == 0 || text_len >= sizeof(copy)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(copy, text, text_len);

    char *fields[NFC_PAYLOAD_FIELD_COUNT] = {0};
    split_payload_fields(copy, fields, NFC_PAYLOAD_FIELD_COUNT);
    if (strcmp(fields[0], "WBEE") != 0 ||
        fields[1][0] == '\0' ||
        fields[2][0] == '\0') {
        return ESP_ERR_INVALID_RESPONSE;
    }

    memset(out_payload, 0, sizeof(*out_payload));
    snprintf(out_payload->title, sizeof(out_payload->title), "%s", fields[1]);
    ESP_RETURN_ON_ERROR(parse_mode(fields[2], &out_payload->mode), "nfc_payload", "invalid mode");

    bool default_repeat =
        out_payload->mode == NFC_PAYLOAD_MODE_WINDOW ||
        out_payload->mode == NFC_PAYLOAD_MODE_ALTERNATE_24H;
    if (!parse_repeat(fields[5], default_repeat, &out_payload->repeat)) {
        return ESP_ERR_INVALID_ARG;
    }

    switch (out_payload->mode) {
    case NFC_PAYLOAD_MODE_OPEN_NOW:
    case NFC_PAYLOAD_MODE_CLOSE_NOW:
        return ESP_OK;

    case NFC_PAYLOAD_MODE_OPEN_AT:
        if (!parse_hhmm(fields[3], &out_payload->start_hour, &out_payload->start_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;

    case NFC_PAYLOAD_MODE_CLOSE_AT:
        if (!parse_hhmm(fields[4], &out_payload->end_hour, &out_payload->end_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;

    case NFC_PAYLOAD_MODE_WINDOW:
        if (!parse_hhmm(fields[3], &out_payload->start_hour, &out_payload->start_minute) ||
            !parse_hhmm(fields[4], &out_payload->end_hour, &out_payload->end_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;

    case NFC_PAYLOAD_MODE_ALTERNATE_24H:
        if (fields[3][0] == '\0' || strcmp(fields[3], "close_first") == 0) {
            out_payload->close_first = true;
        } else if (strcmp(fields[3], "open_first") == 0) {
            out_payload->close_first = false;
        } else {
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;

    case NFC_PAYLOAD_MODE_LOCK_DAYS:
        if (!parse_positive_int(fields[3], &out_payload->days)) {
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    }

    if (!parse_hhmm(fields[6], &out_payload->phone_hour, &out_payload->phone_minute)) {
        return ESP_ERR_INVALID_ARG;
    }
    out_payload->has_phone_time = true;
    return ESP_OK;
}

static esp_err_t sync_phone_clock_and_read_now(
    const nfc_payload_t *payload,
    rtc_datetime_t *out_now
)
{
    if (!payload->has_phone_time) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(
        rtc_ds3231_set_clock(payload->phone_hour, payload->phone_minute),
        "nfc_payload",
        "RTC clock sync failed"
    );
    return rtc_ds3231_get_time(out_now);
}

esp_err_t nfc_payload_apply(const nfc_payload_t *payload)
{
    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (payload->mode == NFC_PAYLOAD_MODE_OPEN_NOW) {
        return servo_sg90_open();
    }
    if (payload->mode == NFC_PAYLOAD_MODE_CLOSE_NOW) {
        return servo_sg90_close();
    }

    rtc_datetime_t now;
    esp_err_t err;

    if (payload->mode == NFC_PAYLOAD_MODE_OPEN_AT ||
        payload->mode == NFC_PAYLOAD_MODE_CLOSE_AT ||
        payload->mode == NFC_PAYLOAD_MODE_WINDOW) {
        err = sync_phone_clock_and_read_now(payload, &now);
    } else {
        err = rtc_ds3231_get_time(&now);
    }
    if (err != ESP_OK || !rtc_datetime_is_valid(&now)) {
        return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
    }

    switch (payload->mode) {
    case NFC_PAYLOAD_MODE_OPEN_AT:
        return schedule_set_at(
            &now,
            payload->start_hour,
            payload->start_minute,
            SCHEDULE_ACTION_OPEN,
            payload->repeat
        );

    case NFC_PAYLOAD_MODE_CLOSE_AT:
        return schedule_set_at(
            &now,
            payload->end_hour,
            payload->end_minute,
            SCHEDULE_ACTION_CLOSE,
            payload->repeat
        );

    case NFC_PAYLOAD_MODE_WINDOW: {
        ESP_RETURN_ON_ERROR(
            schedule_set_window(
                &now,
                payload->start_hour,
                payload->start_minute,
                payload->end_hour,
                payload->end_minute,
                payload->repeat
            ),
            "nfc_payload",
            "window schedule failed"
        );
        schedule_action_t action;
        if (schedule_get_recovery_action(&now, &action)) {
            return action == SCHEDULE_ACTION_OPEN ? servo_sg90_open() : servo_sg90_close();
        }
        return servo_sg90_close();
    }

    case NFC_PAYLOAD_MODE_ALTERNATE_24H:
        ESP_RETURN_ON_ERROR(
            schedule_set_alternate_24h(&now, payload->close_first, payload->repeat),
            "nfc_payload",
            "alternate schedule failed"
        );
        return payload->close_first ? servo_sg90_close() : servo_sg90_open();

    case NFC_PAYLOAD_MODE_LOCK_DAYS:
        ESP_RETURN_ON_ERROR(
            schedule_set_lock_days(&now, payload->days),
            "nfc_payload",
            "lock schedule failed"
        );
        return servo_sg90_close();

    default:
        return ESP_ERR_INVALID_ARG;
    }
}

const char *nfc_payload_mode_name(nfc_payload_mode_t mode)
{
    switch (mode) {
    case NFC_PAYLOAD_MODE_OPEN_NOW:
        return "open_now";
    case NFC_PAYLOAD_MODE_CLOSE_NOW:
        return "close_now";
    case NFC_PAYLOAD_MODE_OPEN_AT:
        return "open_at";
    case NFC_PAYLOAD_MODE_CLOSE_AT:
        return "close_at";
    case NFC_PAYLOAD_MODE_WINDOW:
        return "window";
    case NFC_PAYLOAD_MODE_ALTERNATE_24H:
        return "alternate_24h";
    case NFC_PAYLOAD_MODE_LOCK_DAYS:
        return "lock_days";
    default:
        return "unknown";
    }
}

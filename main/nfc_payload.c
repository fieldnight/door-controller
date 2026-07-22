#include "nfc_payload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "passage_monitor.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"

#define NFC_PAYLOAD_FIELD_COUNT 7

static const char *TAG = "nfc_payload";

typedef struct {
    bool enabled;
    nfc_payload_mode_t mode;
    char count_target[NFC_PAYLOAD_COUNT_TARGET_MAX_LEN];
    int count_threshold;
} active_count_rule_t;

static active_count_rule_t s_active_count_rule;
static portMUX_TYPE s_active_count_rule_lock = portMUX_INITIALIZER_UNLOCKED;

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

static bool parse_count_threshold(const char *text, int *out_value)
{
    if (text == NULL || text[0] == '\0' || out_value == NULL) {
        return false;
    }
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value <= 0 || value > 999999) {
        return false;
    }
    *out_value = (int)value;
    return true;
}

static bool is_count_target(const char *text)
{
    return text != NULL &&
           (strcmp(text, "entrance_in") == 0 ||
            strcmp(text, "entrance_out") == 0 ||
            strcmp(text, "exit_in") == 0 ||
            strcmp(text, "exit_out") == 0);
}

static bool is_count_limit_mode(nfc_payload_mode_t mode)
{
    return mode == NFC_PAYLOAD_MODE_ACTIVITY_BOOST ||
           mode == NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD ||
           mode == NFC_PAYLOAD_MODE_RETURN_LIMIT;
}

static uint32_t count_value_for_target(
    const passage_monitor_status_t *status,
    const char *target
)
{
    if (strcmp(target, "entrance_in") == 0) {
        return status->entrance_in_count;
    }
    if (strcmp(target, "entrance_out") == 0) {
        return status->entrance_out_count;
    }
    if (strcmp(target, "exit_in") == 0) {
        return status->exit_in_count;
    }
    if (strcmp(target, "exit_out") == 0) {
        return status->exit_out_count;
    }
    return 0;
}

static void set_active_count_rule(const nfc_payload_t *payload)
{
    taskENTER_CRITICAL(&s_active_count_rule_lock);
    s_active_count_rule.enabled = true;
    s_active_count_rule.mode = payload->mode;
    snprintf(
        s_active_count_rule.count_target,
        sizeof(s_active_count_rule.count_target),
        "%s",
        payload->count_target
    );
    s_active_count_rule.count_threshold = payload->count_threshold;
    taskEXIT_CRITICAL(&s_active_count_rule_lock);
}

static void clear_active_count_rule(void)
{
    taskENTER_CRITICAL(&s_active_count_rule_lock);
    memset(&s_active_count_rule, 0, sizeof(s_active_count_rule));
    taskEXIT_CRITICAL(&s_active_count_rule_lock);
}

static esp_err_t apply_count_rule(const active_count_rule_t *rule)
{
    passage_monitor_status_t status = {0};
    passage_monitor_get_status(&status);
    uint32_t count = count_value_for_target(&status, rule->count_target);

    /*
     * One servo plate controls both holes:
     * - left hole  = exit
     * - right hole = entrance
     * We only choose one of three servo positions here: open, close entrance,
     * or close exit. The angle values live in app_config.h for field tuning.
     */
    switch (rule->mode) {
    case NFC_PAYLOAD_MODE_ACTIVITY_BOOST:
        ESP_LOGI(
            TAG,
            "activity rule: exit target=%s count=%u threshold=%d",
            rule->count_target,
            (unsigned)count,
            rule->count_threshold
        );
        return count < (uint32_t)rule->count_threshold
            ? servo_sg90_close_entrance()
            : servo_sg90_open();

    case NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD:
        ESP_LOGI(
            TAG,
            "overpollination rule: exit target=%s count=%u threshold=%d",
            rule->count_target,
            (unsigned)count,
            rule->count_threshold
        );
        return count >= (uint32_t)rule->count_threshold
            ? servo_sg90_close_exit()
            : servo_sg90_open();

    case NFC_PAYLOAD_MODE_RETURN_LIMIT:
        ESP_LOGI(
            TAG,
            "return limit rule: entrance target=%s count=%u threshold=%d",
            rule->count_target,
            (unsigned)count,
            rule->count_threshold
        );
        return count >= (uint32_t)rule->count_threshold
            ? servo_sg90_close_entrance()
            : servo_sg90_open();

    default:
        return ESP_ERR_INVALID_ARG;
    }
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
    } else if (strcmp(text, "count_status") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_COUNT_STATUS;
    } else if (strcmp(text, "activity_boost") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_ACTIVITY_BOOST;
    } else if (strcmp(text, "overpollination_guard") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD;
    } else if (strcmp(text, "return_limit") == 0) {
        *out_mode = NFC_PAYLOAD_MODE_RETURN_LIMIT;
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
    case NFC_PAYLOAD_MODE_COUNT_STATUS:
        return ESP_OK;

    case NFC_PAYLOAD_MODE_ACTIVITY_BOOST:
    case NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD:
    case NFC_PAYLOAD_MODE_RETURN_LIMIT:
        if (!is_count_target(fields[3]) ||
            !parse_count_threshold(fields[4], &out_payload->count_threshold)) {
            return ESP_ERR_INVALID_ARG;
        }
        snprintf(out_payload->count_target, sizeof(out_payload->count_target), "%s", fields[3]);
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

    /*
     * Phone time now comes from the dedicated HCE 0x54 APDU. Keep accepting
     * the seventh field only for legacy cards, but do not require it.
     */
    if (fields[6][0] != '\0') {
        if (!parse_hhmm(fields[6], &out_payload->phone_hour, &out_payload->phone_minute)) {
            return ESP_ERR_INVALID_ARG;
        }
        out_payload->has_phone_time = true;
    }
    return ESP_OK;
}

esp_err_t nfc_payload_apply(const nfc_payload_t *payload)
{
    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 통계 카드는 조회 전용이다. 기존 문 스케줄·서보 위치·활성 규칙을 절대 변경하지 않는다. */
    if (payload->mode == NFC_PAYLOAD_MODE_COUNT_STATUS) {
        return ESP_OK;
    }

    /* 새 제어 카드는 기존 시간성 카드·농약 방제·카운트 규칙을 완전히 교체한다. */
    schedule_disable();
    clear_active_count_rule();

    if (payload->mode == NFC_PAYLOAD_MODE_OPEN_NOW) {
        return servo_sg90_open();
    }
    if (payload->mode == NFC_PAYLOAD_MODE_CLOSE_NOW) {
        return servo_sg90_close();
    }
    if (is_count_limit_mode(payload->mode)) {
        set_active_count_rule(payload);
        ESP_LOGI(
            TAG,
            "bee count rule activated: mode=%s target=%s threshold=%d",
            nfc_payload_mode_name(payload->mode),
            payload->count_target,
            payload->count_threshold
        );
        return nfc_payload_apply_active_count_rule();
    }

    rtc_datetime_t now;
    esp_err_t err;

    /*
     * app_main already requests the phone time using the separate HCE APDU
     * (INS 0x54) before this function is called. The seventh payload field is
     * intentionally empty now, so every time-based mode reads that calibrated
     * RTC directly instead of requiring legacy payload time data.
     */
    err = rtc_ds3231_get_time(&now);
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

esp_err_t nfc_payload_apply_active_count_rule(void)
{
    active_count_rule_t rule = {0};

    taskENTER_CRITICAL(&s_active_count_rule_lock);
    rule = s_active_count_rule;
    taskEXIT_CRITICAL(&s_active_count_rule_lock);

    if (!rule.enabled) {
        return ESP_OK;
    }
    return apply_count_rule(&rule);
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
    case NFC_PAYLOAD_MODE_COUNT_STATUS:
        return "count_status";
    case NFC_PAYLOAD_MODE_ACTIVITY_BOOST:
        return "activity_boost";
    case NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD:
        return "overpollination_guard";
    case NFC_PAYLOAD_MODE_RETURN_LIMIT:
        return "return_limit";
    default:
        return "unknown";
    }
}

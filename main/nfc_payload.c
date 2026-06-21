#include "nfc_payload.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "schedule.h"

/*
 * 모바일 HCE payload 규격입니다.
 *
 * 형식:
 *   WBEE|title|mode|start|end
 *
 * 예시:
 *   WBEE|벌통1|cycle|07:00|18:00
 *   WBEE|벌통2|open|08:30|
 *   WBEE|벌통3|close||19:20
 *
 * mode:
 *   open  = start 시간에 open
 *   close = end 시간에 close
 *   cycle = start 시간에 open, end 시간에 close
 */

static bool parse_hhmm(const char *text, int *out_hour, int *out_minute)
{
    /* 시간이 비어 있으면 실패입니다. */
    if (text == NULL || out_hour == NULL || out_minute == NULL || text[0] == '\0') {
        return false;
    }

    /* HH:MM 형태를 숫자 2개로 나눠 읽습니다. */
    int hour = 0;
    int minute = 0;
    if (sscanf(text, "%d:%d", &hour, &minute) != 2) {
        return false;
    }

    /* 시간 범위를 검사합니다. */
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }

    /* 결과를 호출자에게 돌려줍니다. */
    *out_hour = hour;
    *out_minute = minute;
    return true;
}

static esp_err_t parse_mode(const char *text, nfc_payload_mode_t *out_mode)
{
    /* mode 포인터가 없으면 잘못된 호출입니다. */
    if (text == NULL || out_mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 문자열 mode를 enum 값으로 바꿉니다. */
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

    /* 모르는 mode면 payload 형식 오류입니다. */
    return ESP_ERR_INVALID_ARG;
}

esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload)
{
    /* 입력 문자열과 결과 구조체가 모두 있어야 합니다. */
    if (text == NULL || out_payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* strtok_r가 문자열을 잘라내므로 원본 대신 복사본을 사용합니다. */
    char copy[NFC_PAYLOAD_MAX_LEN] = {0};
    size_t text_len = strnlen(text, sizeof(copy));
    if (text_len == 0 || text_len >= sizeof(copy)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(copy, text, text_len);

    /* payload 필드 5개를 | 기준으로 분리합니다. */
    char *saveptr = NULL;
    char *prefix = strtok_r(copy, "|", &saveptr);
    char *title = strtok_r(NULL, "|", &saveptr);
    char *mode_text = strtok_r(NULL, "|", &saveptr);
    char *start_text = strtok_r(NULL, "|", &saveptr);
    char *end_text = strtok_r(NULL, "|", &saveptr);

    /* 우리 시스템 payload는 반드시 WBEE로 시작해야 합니다. */
    if (prefix == NULL || strcmp(prefix, "WBEE") != 0 || title == NULL || mode_text == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* 결과 구조체를 0으로 초기화합니다. */
    memset(out_payload, 0, sizeof(*out_payload));
    snprintf(out_payload->title, sizeof(out_payload->title), "%s", title);

    /* mode 문자열을 enum으로 변환합니다. */
    esp_err_t mode_result = parse_mode(mode_text, &out_payload->mode);
    if (mode_result != ESP_OK) {
        return mode_result;
    }

    /* mode에 따라 필요한 시간 필드를 검사합니다. */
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
        if (!parse_hhmm(start_text, &out_payload->start_hour, &out_payload->start_minute) ||
            !parse_hhmm(end_text, &out_payload->end_hour, &out_payload->end_minute)) {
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

    /* payload mode에 따라 스케줄 저장 방식을 고릅니다. */
    switch (payload->mode) {
    case NFC_PAYLOAD_MODE_OPEN:
        return schedule_set_daily(payload->start_hour, payload->start_minute, SCHEDULE_ACTION_OPEN);
    case NFC_PAYLOAD_MODE_CLOSE:
        return schedule_set_daily(payload->end_hour, payload->end_minute, SCHEDULE_ACTION_CLOSE);
    case NFC_PAYLOAD_MODE_CYCLE:
        return schedule_set_cycle(payload->start_hour, payload->start_minute, payload->end_hour, payload->end_minute);
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

const char *nfc_payload_mode_name(nfc_payload_mode_t mode)
{
    /* 로그에 출력할 mode 이름입니다. */
    switch (mode) {
    case NFC_PAYLOAD_MODE_OPEN:
        return "open";
    case NFC_PAYLOAD_MODE_CLOSE:
        return "close";
    case NFC_PAYLOAD_MODE_CYCLE:
        return "cycle";
    default:
        return "unknown";
    }
}

#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* 모바일 HCE가 ESP32로 보내는 payload 최대 길이입니다. */
#define NFC_PAYLOAD_MAX_LEN 120
/* 카드 제목 최대 길이입니다. */
#define NFC_PAYLOAD_TITLE_MAX_LEN 64
#define NFC_PAYLOAD_COUNT_TARGET_MAX_LEN 16

/*
 * payload가 표현할 수 있는 동작 모드입니다.
 *
 * open_now/close_now는 즉시 동작이며 나머지는 RTC 스케줄입니다.
 */
typedef enum {
    NFC_PAYLOAD_MODE_OPEN_NOW = 0,
    NFC_PAYLOAD_MODE_CLOSE_NOW,
    NFC_PAYLOAD_MODE_OPEN_AT,
    NFC_PAYLOAD_MODE_CLOSE_AT,
    NFC_PAYLOAD_MODE_WINDOW,
    NFC_PAYLOAD_MODE_ALTERNATE_24H,
    NFC_PAYLOAD_MODE_LOCK_DAYS,
    NFC_PAYLOAD_MODE_COUNT_STATUS,
    NFC_PAYLOAD_MODE_ACTIVITY_BOOST,
    NFC_PAYLOAD_MODE_OVERPOLLINATION_GUARD,
    NFC_PAYLOAD_MODE_RETURN_LIMIT,
} nfc_payload_mode_t;

/*
 * 모바일 NFC 카드 1장이 가진 정보를 ESP32에서 쓰기 편하게 바꾼 구조체입니다.
 */
typedef struct {
    char title[NFC_PAYLOAD_TITLE_MAX_LEN];
    nfc_payload_mode_t mode;
    int start_hour;
    int start_minute;
    int end_hour;
    int end_minute;
    int days;
    bool close_first;
    bool repeat;
    bool has_phone_time;
    int phone_hour;
    int phone_minute;
    char count_target[NFC_PAYLOAD_COUNT_TARGET_MAX_LEN];
    int count_threshold;
} nfc_payload_t;

esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload);
esp_err_t nfc_payload_apply(const nfc_payload_t *payload);
esp_err_t nfc_payload_apply_active_count_rule(void);
const char *nfc_payload_mode_name(nfc_payload_mode_t mode);

#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* 모바일 HCE가 ESP32로 보내는 payload 최대 길이입니다. */
#define NFC_PAYLOAD_MAX_LEN 96
/* 카드 제목 최대 길이입니다. */
#define NFC_PAYLOAD_TITLE_MAX_LEN 32

/*
 * payload가 표현할 수 있는 동작 모드입니다.
 *
 * open / close / cycle은 예전 테스트용 예약 모드입니다.
 * open_now / close_now / alternate_days / window / lock_days는 실제 카드 5개용 모드입니다.
 */
typedef enum {
    NFC_PAYLOAD_MODE_OPEN = 0,
    NFC_PAYLOAD_MODE_CLOSE,
    NFC_PAYLOAD_MODE_CYCLE,
    NFC_PAYLOAD_MODE_OPEN_NOW,
    NFC_PAYLOAD_MODE_CLOSE_NOW,
    NFC_PAYLOAD_MODE_ALTERNATE_DAYS,
    NFC_PAYLOAD_MODE_WINDOW,
    NFC_PAYLOAD_MODE_LOCK_DAYS,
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
} nfc_payload_t;

esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload);
esp_err_t nfc_payload_apply(const nfc_payload_t *payload);
const char *nfc_payload_mode_name(nfc_payload_mode_t mode);

#pragma once

#include "esp_err.h"

/* 모바일 HCE가 ESP32에 보내야 하는 payload 최대 길이입니다. */
#define NFC_PAYLOAD_MAX_LEN 96
/* 카드 제목 최대 길이입니다. 너무 길면 ESP32 메모리와 로그가 지저분해집니다. */
#define NFC_PAYLOAD_TITLE_MAX_LEN 32

/* 모바일 payload가 표현하는 동작 모드입니다. */
typedef enum {
    NFC_PAYLOAD_MODE_OPEN = 0,  /* 단일 open 시간 */
    NFC_PAYLOAD_MODE_CLOSE,     /* 단일 close 시간 */
    NFC_PAYLOAD_MODE_CYCLE,     /* 시작 시간 open + 끝 시간 close */
} nfc_payload_mode_t;

/* 모바일 NFC 카드 1장이 가진 의미를 ESP32에서 쓰기 좋게 바꾼 구조체입니다. */
typedef struct {
    char title[NFC_PAYLOAD_TITLE_MAX_LEN]; /* 카드 제목 */
    nfc_payload_mode_t mode;               /* open / close / cycle */
    int start_hour;                        /* open 또는 cycle 시작 시 */
    int start_minute;                      /* open 또는 cycle 시작 분 */
    int end_hour;                          /* close 또는 cycle 끝 시 */
    int end_minute;                        /* close 또는 cycle 끝 분 */
} nfc_payload_t;

/* payload 문자열을 구조체로 파싱합니다. */
esp_err_t nfc_payload_parse(const char *text, nfc_payload_t *out_payload);

/* 파싱된 payload를 현재 스케줄에 적용합니다. */
esp_err_t nfc_payload_apply(const nfc_payload_t *payload);

/* payload 모드를 로그용 문자열로 바꿉니다. */
const char *nfc_payload_mode_name(nfc_payload_mode_t mode);

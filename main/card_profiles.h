#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "rfid_rc522.h"

/* 카드가 할 일을 나타내는 종류입니다. */
typedef enum {
    CARD_MODE_OPEN_ONCE = 0,  /* 지정 시간에 open 한 번 */
    CARD_MODE_CLOSE_ONCE,     /* 지정 시간에 close 한 번 */
    CARD_MODE_CYCLE,          /* 시작 시간 open + 끝 시간 close */
} card_mode_t;

/* 카드 하나에 연결할 설정 데이터입니다. */
typedef struct {
    const char *title;                 /* 사람이 알아볼 카드 이름 */
    card_mode_t mode;                  /* open 단일 / close 단일 / 여닫기 */
    uint8_t uid[RFID_UID_MAX_LEN];      /* 실제 RFID 카드 UID 바이트 */
    size_t uid_len;                    /* UID 길이 */
    int start_hour;                    /* open 단일 또는 cycle 시작 시 */
    int start_minute;                  /* open 단일 또는 cycle 시작 분 */
    int end_hour;                      /* close 단일 또는 cycle 끝 시 */
    int end_minute;                    /* close 단일 또는 cycle 끝 분 */
} card_profile_t;

/* UID에 맞는 카드 설정을 찾습니다. 못 찾으면 NULL을 반환합니다. */
const card_profile_t *card_profiles_find_by_uid(const rfid_uid_t *uid);

/* 카드 설정을 현재 스케줄에 적용합니다. */
esp_err_t card_profiles_apply(const card_profile_t *profile);

/* 카드 모드를 로그/출력용 문자열로 바꿉니다. */
const char *card_mode_name(card_mode_t mode);

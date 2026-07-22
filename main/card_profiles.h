#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "rfid_rc522.h"

/* HCE payload가 없는 실물 카드가 실행할 수 있는 즉시 동작입니다. */
typedef enum {
    CARD_MODE_OPEN_NOW = 0,
    CARD_MODE_CLOSE_NOW,
} card_mode_t;

/* 실물 카드 UID 하나와 해당 동작의 매핑입니다. */
typedef struct {
    const char *title;
    card_mode_t mode;
    uint8_t uid[RFID_UID_MAX_LEN];
    size_t uid_len;
} card_profile_t;

/* UID에 맞는 등록 카드를 찾습니다. 등록되지 않았으면 NULL을 반환합니다. */
const card_profile_t *card_profiles_find_by_uid(const rfid_uid_t *uid);

/* 등록 카드 동작을 즉시 적용합니다. */
esp_err_t card_profiles_apply(const card_profile_t *profile);

/* 카드 모드를 로그/출력용 문자열로 변환합니다. */
const char *card_mode_name(card_mode_t mode);

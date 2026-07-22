#include "card_profiles.h"

#include <string.h>
#include "servo_sg90.h"

/*
 * HCE payload가 없는 실물 RFID/NFC 카드용 고정 UID 목록입니다.
 *
 * 모바일 앱/폰 HCE는 여전히 payload가 우선이고, 아래 목록은 payload가 없는
 * 물리 카드일 때만 사용합니다. 등록되지 않은 UID는 아무 동작도 하지 않습니다.
 */
static const card_profile_t s_card_profiles[] = {
    {
        .title = "physical card open now",
        .mode = CARD_MODE_OPEN_NOW,
        .uid = {0x2B, 0x3C, 0xF8, 0x06},
        .uid_len = 4,
    },
    {
        .title = "physical card close now",
        .mode = CARD_MODE_CLOSE_NOW,
        .uid = {0xCA, 0xF2, 0xF9, 0x06},
        .uid_len = 4,
    },
};

const card_profile_t *card_profiles_find_by_uid(const rfid_uid_t *uid)
{
    if (uid == NULL || uid->length == 0) {
        return NULL;
    }

    for (size_t i = 0; i < sizeof(s_card_profiles) / sizeof(s_card_profiles[0]); i++) {
        const card_profile_t *profile = &s_card_profiles[i];
        if (profile->uid_len == uid->length &&
            memcmp(profile->uid, uid->bytes, uid->length) == 0) {
            return profile;
        }
    }

    return NULL;
}

esp_err_t card_profiles_apply(const card_profile_t *profile)
{
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    switch (profile->mode) {
    case CARD_MODE_OPEN_NOW:
        return servo_sg90_open();
    case CARD_MODE_CLOSE_NOW:
        return servo_sg90_close();
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

const char *card_mode_name(card_mode_t mode)
{
    switch (mode) {
    case CARD_MODE_OPEN_NOW:
        return "open_now";
    case CARD_MODE_CLOSE_NOW:
        return "close_now";
    default:
        return "unknown";
    }
}

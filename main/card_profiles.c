#include "card_profiles.h"

#include <string.h>
#include "schedule.h"

/*
 * 여기가 "고정 카드 5개"를 등록하는 표입니다.
 *
 * 지금 실제로 읽힌 카드 UID:
 *   01:07:47:40
 *
 * 나머지 카드 4개도 리더기에 대면 UID가 뜹니다.
 * 그 UID를 아래 TODO 자리에 {0xAA, 0xBB, 0xCC, 0xDD} 형태로 채우면 됩니다.
 */
static const card_profile_t s_card_profiles[] = {
    {
        .title = "card-1 cycle sample",
        .mode = CARD_MODE_CYCLE,
        .uid = {0x01, 0x07, 0x47, 0x40},
        .uid_len = 4,
        .start_hour = 7,
        .start_minute = 0,
        .end_hour = 18,
        .end_minute = 0,
    },
    {
        .title = "card-2 open sample",
        .mode = CARD_MODE_OPEN_ONCE,
        .uid = {0x00, 0x00, 0x00, 0x00}, /* TODO: 2번 카드 UID로 교체 */
        .uid_len = 0,                    /* TODO: UID 넣은 뒤 4로 변경 */
        .start_hour = 8,
        .start_minute = 0,
        .end_hour = 0,
        .end_minute = 0,
    },
    {
        .title = "card-3 close sample",
        .mode = CARD_MODE_CLOSE_ONCE,
        .uid = {0x00, 0x00, 0x00, 0x00}, /* TODO: 3번 카드 UID로 교체 */
        .uid_len = 0,                    /* TODO: UID 넣은 뒤 4로 변경 */
        .start_hour = 0,
        .start_minute = 0,
        .end_hour = 19,
        .end_minute = 0,
    },
    {
        .title = "card-4 cycle sample",
        .mode = CARD_MODE_CYCLE,
        .uid = {0x00, 0x00, 0x00, 0x00}, /* TODO: 4번 카드 UID로 교체 */
        .uid_len = 0,                    /* TODO: UID 넣은 뒤 4로 변경 */
        .start_hour = 6,
        .start_minute = 30,
        .end_hour = 17,
        .end_minute = 30,
    },
    {
        .title = "card-5 cycle sample",
        .mode = CARD_MODE_CYCLE,
        .uid = {0x00, 0x00, 0x00, 0x00}, /* TODO: 5번 카드 UID로 교체 */
        .uid_len = 0,                    /* TODO: UID 넣은 뒤 4로 변경 */
        .start_hour = 9,
        .start_minute = 0,
        .end_hour = 20,
        .end_minute = 0,
    },
};

const card_profile_t *card_profiles_find_by_uid(const rfid_uid_t *uid)
{
    /* UID가 비어 있으면 어떤 카드인지 찾을 수 없습니다. */
    if (uid == NULL || uid->length == 0) {
        return NULL;
    }

    /* 등록된 카드 표를 처음부터 끝까지 훑습니다. */
    for (size_t i = 0; i < sizeof(s_card_profiles) / sizeof(s_card_profiles[0]); i++) {
        const card_profile_t *profile = &s_card_profiles[i];
        /* uid_len이 0인 항목은 아직 등록 안 된 빈 자리입니다. */
        if (profile->uid_len == 0) {
            continue;
        }
        /* 길이가 같고 바이트가 모두 같으면 같은 카드입니다. */
        if (profile->uid_len == uid->length &&
            memcmp(profile->uid, uid->bytes, uid->length) == 0) {
            return profile;
        }
    }

    /* 끝까지 못 찾으면 등록되지 않은 카드입니다. */
    return NULL;
}

esp_err_t card_profiles_apply(const card_profile_t *profile)
{
    /* 설정이 없으면 잘못된 호출입니다. */
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 카드 모드에 따라 스케줄 저장 방식을 다르게 합니다. */
    switch (profile->mode) {
    case CARD_MODE_OPEN_ONCE:
        return schedule_set_daily(profile->start_hour, profile->start_minute, SCHEDULE_ACTION_OPEN);
    case CARD_MODE_CLOSE_ONCE:
        return schedule_set_daily(profile->end_hour, profile->end_minute, SCHEDULE_ACTION_CLOSE);
    case CARD_MODE_CYCLE:
        return schedule_set_cycle(profile->start_hour, profile->start_minute, profile->end_hour, profile->end_minute);
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

const char *card_mode_name(card_mode_t mode)
{
    /* 로그에 보여줄 카드 모드 이름입니다. */
    switch (mode) {
    case CARD_MODE_OPEN_ONCE:
        return "open";
    case CARD_MODE_CLOSE_ONCE:
        return "close";
    case CARD_MODE_CYCLE:
        return "cycle";
    default:
        return "unknown";
    }
}

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "rtc_ds3231.h"

/*
 * 서보가 실제로 해야 하는 동작입니다.
 * OPEN은 문 열기, CLOSE는 문 닫기입니다.
 */
typedef enum {
    SCHEDULE_ACTION_OPEN = 0,
    SCHEDULE_ACTION_CLOSE,
} schedule_action_t;

/* 현재 저장된 스케줄의 종류입니다. */
typedef enum {
    SCHEDULE_MODE_DISABLED = 0,
    SCHEDULE_MODE_DAILY_EVENTS,
    SCHEDULE_MODE_ALTERNATE_24H,
    SCHEDULE_MODE_LOCK_UNTIL,
} schedule_mode_t;

/* 특정 시각의 동작입니다. repeat_daily=false이면 run_at에 한 번만 실행됩니다. */
typedef struct {
    bool enabled;
    bool repeat_daily;
    int hour;
    int minute;
    schedule_action_t action;
    rtc_datetime_t run_at;
    int last_run_year;
    int last_run_month;
    int last_run_day;
} daily_schedule_t;

/*
 * schedule 명령에서 현재 상태를 사람이 읽기 좋게 보여주기 위한 요약 정보입니다.
 */
typedef struct {
    schedule_mode_t mode;
    daily_schedule_t daily[2];
    bool repeat;
    bool alternate_close_first;
    int alternate_phase;
    rtc_datetime_t alternate_started_at;
    rtc_datetime_t alternate_next_at;
    bool lock_active;
    rtc_datetime_t unlock_at;
} schedule_status_t;

esp_err_t schedule_init(void);

esp_err_t schedule_set_at(
    const rtc_datetime_t *now,
    int hour,
    int minute,
    schedule_action_t action,
    bool repeat
);
esp_err_t schedule_set_window(
    const rtc_datetime_t *now,
    int open_hour,
    int open_minute,
    int close_hour,
    int close_minute,
    bool repeat
);
esp_err_t schedule_set_alternate_24h(
    const rtc_datetime_t *now,
    bool close_first,
    bool repeat
);

/* 콘솔과 고정 UID 카드의 이전 호출을 위한 매일 반복 호환 함수입니다. */
esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action);
esp_err_t schedule_set_cycle(int open_hour, int open_minute, int close_hour, int close_minute);
esp_err_t schedule_set_lock_days(const rtc_datetime_t *now, int days);

void schedule_disable(void);

daily_schedule_t schedule_get_copy(void);
size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count);
void schedule_get_status(schedule_status_t *out_status);

bool schedule_should_run_now(const rtc_datetime_t *now, daily_schedule_t *out_schedule);

/*
 * 재부팅 직후 현재 시각을 기준으로 문이 열려 있어야 하는지 닫혀 있어야 하는지 계산합니다.
 * 저장된 스케줄을 단순히 읽는 것에서 끝내지 않고 실제 서보 상태까지 이어가기 위한 함수입니다.
 */
bool schedule_get_recovery_action(const rtc_datetime_t *now, schedule_action_t *out_action);

const char *schedule_action_name(schedule_action_t action);
const char *schedule_mode_name(schedule_mode_t mode);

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

/*
 * 현재 스케줄 엔진이 어떤 방식으로 동작 중인지 나타냅니다.
 * DISABLED는 예약 없음, DAILY_EVENTS는 매일 특정 시각 동작,
 * ALTERNATE_DAYS는 하루 열림/하루 닫힘 반복,
 * LOCK_UNTIL은 특정 날짜/시간까지 닫힘 유지입니다.
 */
typedef enum {
    SCHEDULE_MODE_DISABLED = 0,
    SCHEDULE_MODE_DAILY_EVENTS,
    SCHEDULE_MODE_ALTERNATE_DAYS,
    SCHEDULE_MODE_LOCK_UNTIL,
} schedule_mode_t;

/*
 * 매일 실행되는 단일 이벤트 1개입니다.
 * 예: 매일 09:00 open, 매일 14:00 close
 */
typedef struct {
    bool enabled;
    int hour;
    int minute;
    schedule_action_t action;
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
    bool alternate_close_first;
    int alternate_base_day_index;
    int alternate_last_run_day_index;
    bool lock_active;
    rtc_datetime_t unlock_at;
} schedule_status_t;

esp_err_t schedule_init(void);

esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action);
esp_err_t schedule_set_cycle(int open_hour, int open_minute, int close_hour, int close_minute);
esp_err_t schedule_set_alternate_days(const rtc_datetime_t *base_time, bool close_first);
esp_err_t schedule_set_lock_days(const rtc_datetime_t *now, int days);

void schedule_disable(void);

daily_schedule_t schedule_get_copy(void);
size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count);
void schedule_get_status(schedule_status_t *out_status);

bool schedule_should_run_now(const rtc_datetime_t *now, daily_schedule_t *out_schedule);

const char *schedule_action_name(schedule_action_t action);
const char *schedule_mode_name(schedule_mode_t mode);

#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "rtc_ds3231.h"

typedef enum {
    SCHEDULE_ACTION_OPEN = 0,
    SCHEDULE_ACTION_CLOSE,
} schedule_action_t;

typedef struct {
    bool enabled;
    int hour;
    int minute;
    schedule_action_t action;
    int last_run_year;
    int last_run_month;
    int last_run_day;
} daily_schedule_t;

esp_err_t schedule_init(void);
esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action);
esp_err_t schedule_set_cycle(int open_hour, int open_minute, int close_hour, int close_minute);
void schedule_disable(void);
daily_schedule_t schedule_get_copy(void);
size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count);
bool schedule_should_run_now(const rtc_datetime_t *now, daily_schedule_t *out_schedule);
const char *schedule_action_name(schedule_action_t action);

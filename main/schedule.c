#include "schedule.h"

#include <string.h>
#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/*
 * daily 이벤트는 최대 2개까지 저장합니다.
 * 오전 9시에 열고 오후 2시에 닫는 window 모드는 open 1개 + close 1개가 필요합니다.
 */
#define SCHEDULE_SLOT_COUNT 2

static const char *TAG = "schedule";

/* 여러 task가 동시에 스케줄을 읽고 바꿀 수 있으므로 mutex로 보호합니다. */
static SemaphoreHandle_t s_lock;

/* 현재 스케줄 엔진의 큰 모드입니다. */
static schedule_mode_t s_mode = SCHEDULE_MODE_DISABLED;

/* 매일 특정 시각에 실행하는 이벤트 배열입니다. */
static daily_schedule_t s_schedules[SCHEDULE_SLOT_COUNT];

/* 격일 모드의 기준 날짜입니다. 이 날짜부터 0일, 1일, 2일...을 셉니다. */
static int s_alternate_base_day_index = 0;
/* true면 기준 날짜가 닫힘 날, false면 기준 날짜가 열림 날입니다. */
static bool s_alternate_close_first = true;
/* 격일 모드에서 오늘 이미 open/close를 실행했는지 기억하는 날짜 번호입니다. */
static int s_alternate_last_run_day_index = -1;

/* 농약 살포 같은 이유로 며칠간 닫아두는 모드가 켜져 있는지 나타냅니다. */
static bool s_lock_active = false;
/* 닫힘 유지가 끝나는 정확한 날짜/시간입니다. */
static rtc_datetime_t s_unlock_at;

static bool lock_schedule(const char *caller)
{
    /*
     * mutex를 무한정 기다리면 아주 드문 꼬임 상황에서 task가 영원히 멈출 수 있습니다.
     * 제품용 코드는 제한 시간 안에 잠금을 못 얻으면 실패로 빠져나오게 하는 편이 안전합니다.
     */
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "lock requested before init: %s", caller);
        return false;
    }

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(APP_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "mutex timeout in %s", caller);
        return false;
    }
    return true;
}

static void unlock_schedule(void)
{
    xSemaphoreGive(s_lock);
}

static bool is_leap_year(int year)
{
    /* 4로 나누어지고, 100으로 나누어지지 않거나 400으로 나누어지면 윤년입니다. */
    return ((year % 4) == 0 && (year % 100) != 0) || ((year % 400) == 0);
}

static int days_in_month(int year, int month)
{
    /* 각 달이 며칠까지 있는지 알려주는 표입니다. 2월은 윤년이면 29일입니다. */
    static const int days[] = {
        31, 28, 31, 30, 31, 30,
        31, 31, 30, 31, 30, 31,
    };

    if (month == 2 && is_leap_year(year)) {
        return 29;
    }
    return days[month - 1];
}

static int date_to_day_index(const rtc_datetime_t *time)
{
    /*
     * 날짜를 "며칠째인지" 숫자로 바꿉니다.
     * 예를 들어 2026-06-22와 2026-06-23은 숫자가 1 차이 납니다.
     * 이 숫자가 있으면 "3일 뒤", "격일" 계산이 쉬워집니다.
     */
    int day_index = 0;

    for (int year = 2000; year < time->year; year++) {
        day_index += is_leap_year(year) ? 366 : 365;
    }

    for (int month = 1; month < time->month; month++) {
        day_index += days_in_month(time->year, month);
    }

    return day_index + (time->day - 1);
}

static rtc_datetime_t add_days(const rtc_datetime_t *time, int days)
{
    /*
     * 날짜에 days일을 더합니다.
     * 시간/분/초는 그대로 유지하므로, 2026-06-22 15:10에 3일을 더하면
     * 2026-06-25 15:10이 됩니다.
     */
    rtc_datetime_t result = *time;

    for (int i = 0; i < days; i++) {
        result.day++;
        if (result.day > days_in_month(result.year, result.month)) {
            result.day = 1;
            result.month++;
            if (result.month > 12) {
                result.month = 1;
                result.year++;
            }
        }
    }

    return result;
}

static bool datetime_is_on_or_after(const rtc_datetime_t *now, const rtc_datetime_t *target)
{
    /* 날짜를 먼저 비교하고, 같은 날짜라면 시/분/초를 비교합니다. */
    int now_day = date_to_day_index(now);
    int target_day = date_to_day_index(target);

    if (now_day != target_day) {
        return now_day > target_day;
    }
    if (now->hour != target->hour) {
        return now->hour > target->hour;
    }
    if (now->minute != target->minute) {
        return now->minute > target->minute;
    }
    return now->second >= target->second;
}

static void clear_daily_events(void)
{
    /* daily 이벤트 2칸을 모두 빈 상태로 되돌립니다. */
    memset(s_schedules, 0, sizeof(s_schedules));
}

esp_err_t schedule_init(void)
{
    /* 스케줄 데이터를 안전하게 보호하기 위한 mutex를 만듭니다. */
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* 처음 켜졌을 때는 예약이 없는 상태입니다. */
    schedule_disable();
    return ESP_OK;
}

esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action)
{
    /* 시간이 말이 되는 범위인지 확인합니다. */
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    /* 단일 daily 이벤트를 넣을 때는 기존 모드를 모두 지우고 첫 번째 칸만 씁니다. */
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_lock_active = false;
    clear_daily_events();

    s_schedules[0].enabled = true;
    s_schedules[0].hour = hour;
    s_schedules[0].minute = minute;
    s_schedules[0].action = action;
    s_schedules[0].last_run_year = 0;
    s_schedules[0].last_run_month = 0;
    s_schedules[0].last_run_day = 0;

    unlock_schedule();
    return ESP_OK;
}

esp_err_t schedule_set_cycle(int open_hour, int open_minute, int close_hour, int close_minute)
{
    /* open 시간과 close 시간이 모두 정상 범위인지 확인합니다. */
    if (open_hour < 0 || open_hour > 23 || open_minute < 0 || open_minute > 59 ||
        close_hour < 0 || close_hour > 23 || close_minute < 0 || close_minute > 59) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    /* cycle/window 모드는 매일 open 1개, close 1개를 저장합니다. */
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_lock_active = false;

    s_schedules[0] = (daily_schedule_t) {
        .enabled = true,
        .hour = open_hour,
        .minute = open_minute,
        .action = SCHEDULE_ACTION_OPEN,
    };
    s_schedules[1] = (daily_schedule_t) {
        .enabled = true,
        .hour = close_hour,
        .minute = close_minute,
        .action = SCHEDULE_ACTION_CLOSE,
    };

    unlock_schedule();
    return ESP_OK;
}

esp_err_t schedule_set_alternate_days(const rtc_datetime_t *base_time, bool close_first)
{
    /* 격일 계산은 기준 날짜가 꼭 필요합니다. */
    if (!rtc_datetime_is_valid(base_time)) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    /* 다른 daily 이벤트와 잠금 모드를 끄고 격일 모드로 전환합니다. */
    clear_daily_events();
    s_mode = SCHEDULE_MODE_ALTERNATE_DAYS;
    s_lock_active = false;
    s_alternate_base_day_index = date_to_day_index(base_time);
    s_alternate_close_first = close_first;
    s_alternate_last_run_day_index = s_alternate_base_day_index;

    unlock_schedule();
    return ESP_OK;
}

esp_err_t schedule_set_lock_days(const rtc_datetime_t *now, int days)
{
    /* 1일 이상 잠금만 허용합니다. 지금 요구사항은 3일 잠금입니다. */
    if (!rtc_datetime_is_valid(now) || days <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    /* 다른 모드를 끄고 특정 시각까지 닫힘 유지 모드로 전환합니다. */
    clear_daily_events();
    s_mode = SCHEDULE_MODE_LOCK_UNTIL;
    s_lock_active = true;
    s_unlock_at = add_days(now, days);

    unlock_schedule();
    return ESP_OK;
}

void schedule_disable(void)
{
    if (!lock_schedule(__func__)) {
        return;
    }

    /* 모든 예약과 특수 모드를 끕니다. */
    s_mode = SCHEDULE_MODE_DISABLED;
    s_lock_active = false;
    s_alternate_last_run_day_index = -1;
    clear_daily_events();

    unlock_schedule();
}

daily_schedule_t schedule_get_copy(void)
{
    /* 예전 코드 호환용입니다. 첫 번째 daily 이벤트만 복사해서 반환합니다. */
    daily_schedule_t copy = {0};
    if (!lock_schedule(__func__)) {
        return copy;
    }
    copy = s_schedules[0];
    unlock_schedule();
    return copy;
}

size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count)
{
    /* daily 이벤트 목록을 최대 max_count개까지 복사합니다. */
    if (out_schedules == NULL || max_count == 0) {
        return 0;
    }

    size_t count = max_count < SCHEDULE_SLOT_COUNT ? max_count : SCHEDULE_SLOT_COUNT;
    if (!lock_schedule(__func__)) {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        out_schedules[i] = s_schedules[i];
    }
    unlock_schedule();

    return count;
}

void schedule_get_status(schedule_status_t *out_status)
{
    /* 콘솔에서 현재 스케줄 상태를 보여주기 위해 전체 상태를 복사합니다. */
    if (out_status == NULL) {
        return;
    }

    if (!lock_schedule(__func__)) {
        memset(out_status, 0, sizeof(*out_status));
        out_status->mode = SCHEDULE_MODE_DISABLED;
        return;
    }

    memset(out_status, 0, sizeof(*out_status));
    out_status->mode = s_mode;
    out_status->daily[0] = s_schedules[0];
    out_status->daily[1] = s_schedules[1];
    out_status->alternate_close_first = s_alternate_close_first;
    out_status->alternate_base_day_index = s_alternate_base_day_index;
    out_status->alternate_last_run_day_index = s_alternate_last_run_day_index;
    out_status->lock_active = s_lock_active;
    out_status->unlock_at = s_unlock_at;

    unlock_schedule();
}

bool schedule_should_run_now(const rtc_datetime_t *now, daily_schedule_t *out_schedule)
{
    /* 현재 시간이 없으면 아무 것도 판단할 수 없습니다. */
    if (now == NULL) {
        return false;
    }

    bool should_run = false;
    daily_schedule_t result = {0};

    if (!lock_schedule(__func__)) {
        return false;
    }

    if (s_mode == SCHEDULE_MODE_DAILY_EVENTS) {
        /* 매일 특정 시각에 실행되는 open/close 이벤트를 확인합니다. */
        for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
            daily_schedule_t *schedule = &s_schedules[i];
            bool already_ran_today =
                schedule->last_run_year == now->year &&
                schedule->last_run_month == now->month &&
                schedule->last_run_day == now->day;

            if (schedule->enabled &&
                !already_ran_today &&
                now->hour == schedule->hour &&
                now->minute == schedule->minute) {
                schedule->last_run_year = now->year;
                schedule->last_run_month = now->month;
                schedule->last_run_day = now->day;
                result = *schedule;
                should_run = true;
                break;
            }
        }
    } else if (s_mode == SCHEDULE_MODE_ALTERNATE_DAYS) {
        /*
         * 격일 모드는 하루 전체가 열림 또는 닫힘입니다.
         * 날짜가 바뀌었거나 모드를 처음 적용한 뒤 첫 확인이면 오늘 상태를 한 번 실행합니다.
         */
        int today = date_to_day_index(now);
        if (today != s_alternate_last_run_day_index) {
            int offset = today - s_alternate_base_day_index;
            bool even_day = (offset % 2) == 0;
            bool close_today = s_alternate_close_first ? even_day : !even_day;

            result.enabled = true;
            result.hour = now->hour;
            result.minute = now->minute;
            result.action = close_today ? SCHEDULE_ACTION_CLOSE : SCHEDULE_ACTION_OPEN;
            result.last_run_year = now->year;
            result.last_run_month = now->month;
            result.last_run_day = now->day;

            s_alternate_last_run_day_index = today;
            should_run = true;
        }
    } else if (s_mode == SCHEDULE_MODE_LOCK_UNTIL && s_lock_active) {
        /*
         * 잠금 모드는 unlock_at이 되기 전까지 닫힘을 유지합니다.
         * unlock_at이 지나면 한 번 open을 실행하고 모드를 종료합니다.
         */
        if (datetime_is_on_or_after(now, &s_unlock_at)) {
            result.enabled = true;
            result.hour = now->hour;
            result.minute = now->minute;
            result.action = SCHEDULE_ACTION_OPEN;
            result.last_run_year = now->year;
            result.last_run_month = now->month;
            result.last_run_day = now->day;

            s_lock_active = false;
            s_mode = SCHEDULE_MODE_DISABLED;
            should_run = true;
        }
    }

    unlock_schedule();

    if (should_run && out_schedule != NULL) {
        *out_schedule = result;
    }
    return should_run;
}

const char *schedule_action_name(schedule_action_t action)
{
    switch (action) {
    case SCHEDULE_ACTION_OPEN:
        return "open";
    case SCHEDULE_ACTION_CLOSE:
        return "close";
    default:
        return "unknown";
    }
}

const char *schedule_mode_name(schedule_mode_t mode)
{
    switch (mode) {
    case SCHEDULE_MODE_DISABLED:
        return "disabled";
    case SCHEDULE_MODE_DAILY_EVENTS:
        return "daily_events";
    case SCHEDULE_MODE_ALTERNATE_DAYS:
        return "alternate_days";
    case SCHEDULE_MODE_LOCK_UNTIL:
        return "lock_until";
    default:
        return "unknown";
    }
}

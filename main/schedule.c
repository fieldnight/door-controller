#include "schedule.h"

#include <stdint.h>
#include <string.h>
#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#define SCHEDULE_SLOT_COUNT 2
#define SCHEDULE_NVS_NAMESPACE "schedule"
#define SCHEDULE_NVS_KEY       "state"
#define SCHEDULE_NVS_MAGIC     0x57424545U
#define SCHEDULE_NVS_VERSION   2U

static const char *TAG = "schedule";
static SemaphoreHandle_t s_lock;
static schedule_mode_t s_mode = SCHEDULE_MODE_DISABLED;
static daily_schedule_t s_schedules[SCHEDULE_SLOT_COUNT];
static bool s_repeat;
static bool s_alternate_close_first = true;
static int s_alternate_phase;
static rtc_datetime_t s_alternate_started_at;
static rtc_datetime_t s_alternate_next_at;
static bool s_lock_active;
static rtc_datetime_t s_unlock_at;

typedef struct {
    uint32_t magic;
    uint32_t version;
    int32_t mode;
    daily_schedule_t daily[SCHEDULE_SLOT_COUNT];
    bool repeat;
    bool alternate_close_first;
    int32_t alternate_phase;
    rtc_datetime_t alternate_started_at;
    rtc_datetime_t alternate_next_at;
    bool lock_active;
    rtc_datetime_t unlock_at;
} schedule_persisted_state_t;

static bool lock_schedule(const char *caller)
{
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
    return ((year % 4) == 0 && (year % 100) != 0) || ((year % 400) == 0);
}

static int days_in_month(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && is_leap_year(year)) {
        return 29;
    }
    return days[month - 1];
}

static rtc_datetime_t add_days(const rtc_datetime_t *time, int days)
{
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
    for (int i = 0; i > days; i--) {
        result.day--;
        if (result.day < 1) {
            result.month--;
            if (result.month < 1) {
                result.month = 12;
                result.year--;
            }
            result.day = days_in_month(result.year, result.month);
        }
    }
    return result;
}

static int compare_datetime(const rtc_datetime_t *a, const rtc_datetime_t *b)
{
    const int a_values[] = {a->year, a->month, a->day, a->hour, a->minute, a->second};
    const int b_values[] = {b->year, b->month, b->day, b->hour, b->minute, b->second};
    for (size_t i = 0; i < sizeof(a_values) / sizeof(a_values[0]); i++) {
        if (a_values[i] < b_values[i]) {
            return -1;
        }
        if (a_values[i] > b_values[i]) {
            return 1;
        }
    }
    return 0;
}

static rtc_datetime_t at_time(const rtc_datetime_t *date, int hour, int minute)
{
    rtc_datetime_t result = *date;
    result.hour = hour;
    result.minute = minute;
    result.second = 0;
    return result;
}

static rtc_datetime_t next_occurrence(
    const rtc_datetime_t *now,
    int hour,
    int minute
)
{
    rtc_datetime_t result = at_time(now, hour, minute);
    if (compare_datetime(&result, now) < 0) {
        result = add_days(&result, 1);
    }
    return result;
}

static void clear_state_locked(void)
{
    s_mode = SCHEDULE_MODE_DISABLED;
    memset(s_schedules, 0, sizeof(s_schedules));
    s_repeat = false;
    s_alternate_close_first = true;
    s_alternate_phase = 0;
    memset(&s_alternate_started_at, 0, sizeof(s_alternate_started_at));
    memset(&s_alternate_next_at, 0, sizeof(s_alternate_next_at));
    s_lock_active = false;
    memset(&s_unlock_at, 0, sizeof(s_unlock_at));
}

static esp_err_t persist_schedule_locked(void)
{
    schedule_persisted_state_t state = {
        .magic = SCHEDULE_NVS_MAGIC,
        .version = SCHEDULE_NVS_VERSION,
        .mode = (int32_t)s_mode,
        .repeat = s_repeat,
        .alternate_close_first = s_alternate_close_first,
        .alternate_phase = s_alternate_phase,
        .alternate_started_at = s_alternate_started_at,
        .alternate_next_at = s_alternate_next_at,
        .lock_active = s_lock_active,
        .unlock_at = s_unlock_at,
    };
    memcpy(state.daily, s_schedules, sizeof(state.daily));

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SCHEDULE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, SCHEDULE_NVS_KEY, &state, sizeof(state));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t restore_schedule_locked(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SCHEDULE_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    schedule_persisted_state_t state = {0};
    size_t size = sizeof(state);
    err = nvs_get_blob(handle, SCHEDULE_NVS_KEY, &state, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        return err;
    }
    if (size != sizeof(state) ||
        state.magic != SCHEDULE_NVS_MAGIC ||
        state.version != SCHEDULE_NVS_VERSION ||
        state.mode < SCHEDULE_MODE_DISABLED ||
        state.mode > SCHEDULE_MODE_LOCK_UNTIL) {
        return ESP_ERR_INVALID_VERSION;
    }

    s_mode = (schedule_mode_t)state.mode;
    memcpy(s_schedules, state.daily, sizeof(s_schedules));
    s_repeat = state.repeat;
    s_alternate_close_first = state.alternate_close_first;
    s_alternate_phase = state.alternate_phase;
    s_alternate_started_at = state.alternate_started_at;
    s_alternate_next_at = state.alternate_next_at;
    s_lock_active = state.lock_active;
    s_unlock_at = state.unlock_at;

    for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
        if (s_schedules[i].repeat_daily) {
            s_schedules[i].last_run_year = 0;
            s_schedules[i].last_run_month = 0;
            s_schedules[i].last_run_day = 0;
        }
    }
    return ESP_OK;
}

static bool valid_hhmm(int hour, int minute)
{
    return hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

static void set_event(
    daily_schedule_t *event,
    const rtc_datetime_t *run_at,
    int hour,
    int minute,
    schedule_action_t action,
    bool repeat
)
{
    *event = (daily_schedule_t) {
        .enabled = true,
        .repeat_daily = repeat,
        .hour = hour,
        .minute = minute,
        .action = action,
    };
    if (run_at != NULL) {
        event->run_at = *run_at;
    }
}

esp_err_t schedule_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    clear_state_locked();

    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = restore_schedule_locked();
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, "old or invalid schedule discarded: %s", esp_err_to_name(err));
        clear_state_locked();
        err = persist_schedule_locked();
    }
    unlock_schedule();
    return err;
}

esp_err_t schedule_set_at(
    const rtc_datetime_t *now,
    int hour,
    int minute,
    schedule_action_t action,
    bool repeat
)
{
    if (!rtc_datetime_is_valid(now) || !valid_hhmm(hour, minute)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    clear_state_locked();
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_repeat = repeat;
    rtc_datetime_t run_at = next_occurrence(now, hour, minute);
    set_event(&s_schedules[0], &run_at, hour, minute, action, repeat);

    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

static void resolve_one_shot_window(
    const rtc_datetime_t *now,
    int open_hour,
    int open_minute,
    int close_hour,
    int close_minute,
    rtc_datetime_t *out_open,
    rtc_datetime_t *out_close
)
{
    int now_minutes = now->hour * 60 + now->minute;
    int open_minutes = open_hour * 60 + open_minute;
    int close_minutes = close_hour * 60 + close_minute;
    rtc_datetime_t open_at = at_time(now, open_hour, open_minute);
    rtc_datetime_t close_at = at_time(now, close_hour, close_minute);

    if (open_minutes == close_minutes) {
        if (compare_datetime(&open_at, now) > 0) {
            open_at = add_days(&open_at, -1);
        }
        close_at = add_days(&open_at, 1);
    } else if (open_minutes < close_minutes) {
        if (now_minutes < open_minutes) {
            /* 오늘의 창이 아직 시작하지 않았습니다. */
        } else if (now_minutes < close_minutes) {
            /* 오늘의 창 안입니다. */
        } else {
            open_at = add_days(&open_at, 1);
            close_at = add_days(&close_at, 1);
        }
    } else {
        if (now_minutes >= open_minutes) {
            close_at = add_days(&close_at, 1);
        } else if (now_minutes < close_minutes) {
            open_at = add_days(&open_at, -1);
        }
    }

    *out_open = open_at;
    *out_close = close_at;
}

esp_err_t schedule_set_window(
    const rtc_datetime_t *now,
    int open_hour,
    int open_minute,
    int close_hour,
    int close_minute,
    bool repeat
)
{
    if (!rtc_datetime_is_valid(now) ||
        !valid_hhmm(open_hour, open_minute) ||
        !valid_hhmm(close_hour, close_minute)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    clear_state_locked();
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_repeat = repeat;

    if (repeat) {
        set_event(&s_schedules[0], NULL, open_hour, open_minute, SCHEDULE_ACTION_OPEN, true);
        if (open_hour != close_hour || open_minute != close_minute) {
            set_event(&s_schedules[1], NULL, close_hour, close_minute, SCHEDULE_ACTION_CLOSE, true);
        }
    } else {
        rtc_datetime_t open_at;
        rtc_datetime_t close_at;
        resolve_one_shot_window(
            now,
            open_hour,
            open_minute,
            close_hour,
            close_minute,
            &open_at,
            &close_at
        );
        set_event(&s_schedules[0], &open_at, open_hour, open_minute, SCHEDULE_ACTION_OPEN, false);
        set_event(&s_schedules[1], &close_at, close_hour, close_minute, SCHEDULE_ACTION_CLOSE, false);
    }

    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

esp_err_t schedule_set_alternate_24h(
    const rtc_datetime_t *now,
    bool close_first,
    bool repeat
)
{
    if (!rtc_datetime_is_valid(now)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    clear_state_locked();
    s_mode = SCHEDULE_MODE_ALTERNATE_24H;
    s_repeat = repeat;
    s_alternate_close_first = close_first;
    s_alternate_phase = 0;
    s_alternate_started_at = *now;
    s_alternate_next_at = add_days(now, 1);

    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

esp_err_t schedule_set_lock_days(const rtc_datetime_t *now, int days)
{
    if (!rtc_datetime_is_valid(now) || days <= 0 || days > 365) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }

    clear_state_locked();
    s_mode = SCHEDULE_MODE_LOCK_UNTIL;
    s_lock_active = true;
    s_unlock_at = add_days(now, days);

    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action)
{
    if (!valid_hhmm(hour, minute)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }
    clear_state_locked();
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_repeat = true;
    set_event(&s_schedules[0], NULL, hour, minute, action, true);
    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

esp_err_t schedule_set_cycle(
    int open_hour,
    int open_minute,
    int close_hour,
    int close_minute
)
{
    if (!valid_hhmm(open_hour, open_minute) || !valid_hhmm(close_hour, close_minute)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lock_schedule(__func__)) {
        return ESP_ERR_TIMEOUT;
    }
    clear_state_locked();
    s_mode = SCHEDULE_MODE_DAILY_EVENTS;
    s_repeat = true;
    set_event(&s_schedules[0], NULL, open_hour, open_minute, SCHEDULE_ACTION_OPEN, true);
    set_event(&s_schedules[1], NULL, close_hour, close_minute, SCHEDULE_ACTION_CLOSE, true);
    esp_err_t err = persist_schedule_locked();
    unlock_schedule();
    return err;
}

void schedule_disable(void)
{
    if (!lock_schedule(__func__)) {
        return;
    }
    clear_state_locked();
    ESP_ERROR_CHECK_WITHOUT_ABORT(persist_schedule_locked());
    unlock_schedule();
}

daily_schedule_t schedule_get_copy(void)
{
    daily_schedule_t result = {0};
    if (!lock_schedule(__func__)) {
        return result;
    }
    result = s_schedules[0];
    unlock_schedule();
    return result;
}

size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count)
{
    if (out_schedules == NULL || max_count == 0) {
        return 0;
    }
    size_t count = max_count < SCHEDULE_SLOT_COUNT ? max_count : SCHEDULE_SLOT_COUNT;
    if (!lock_schedule(__func__)) {
        return 0;
    }
    memcpy(out_schedules, s_schedules, count * sizeof(*out_schedules));
    unlock_schedule();
    return count;
}

void schedule_get_status(schedule_status_t *out_status)
{
    if (out_status == NULL) {
        return;
    }
    memset(out_status, 0, sizeof(*out_status));
    if (!lock_schedule(__func__)) {
        return;
    }
    out_status->mode = s_mode;
    memcpy(out_status->daily, s_schedules, sizeof(s_schedules));
    out_status->repeat = s_repeat;
    out_status->alternate_close_first = s_alternate_close_first;
    out_status->alternate_phase = s_alternate_phase;
    out_status->alternate_started_at = s_alternate_started_at;
    out_status->alternate_next_at = s_alternate_next_at;
    out_status->lock_active = s_lock_active;
    out_status->unlock_at = s_unlock_at;
    unlock_schedule();
}

static schedule_action_t alternate_action_for_phase(int phase)
{
    bool first_phase = (phase % 2) == 0;
    bool close = s_alternate_close_first ? first_phase : !first_phase;
    return close ? SCHEDULE_ACTION_CLOSE : SCHEDULE_ACTION_OPEN;
}

bool schedule_get_recovery_action(
    const rtc_datetime_t *now,
    schedule_action_t *out_action
)
{
    if (!rtc_datetime_is_valid(now) || out_action == NULL || !lock_schedule(__func__)) {
        return false;
    }

    bool found = false;
    schedule_action_t action = SCHEDULE_ACTION_CLOSE;

    if (s_mode == SCHEDULE_MODE_DAILY_EVENTS) {
        if (s_repeat) {
            int now_minutes = now->hour * 60 + now->minute;
            int latest_before = -1;
            int latest_any = -1;
            for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                if (!s_schedules[i].enabled) {
                    continue;
                }
                int minutes = s_schedules[i].hour * 60 + s_schedules[i].minute;
                if (minutes > latest_any) {
                    latest_any = minutes;
                }
                if (minutes <= now_minutes && minutes > latest_before) {
                    latest_before = minutes;
                    action = s_schedules[i].action;
                    found = true;
                }
            }
            if (!found && latest_any >= 0) {
                for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                    int minutes = s_schedules[i].hour * 60 + s_schedules[i].minute;
                    if (s_schedules[i].enabled && minutes == latest_any) {
                        action = s_schedules[i].action;
                        found = true;
                        break;
                    }
                }
            }
        } else {
            int selected = -1;
            for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                if (s_schedules[i].enabled &&
                    compare_datetime(&s_schedules[i].run_at, now) <= 0 &&
                    (selected < 0 ||
                     compare_datetime(&s_schedules[i].run_at, &s_schedules[selected].run_at) > 0)) {
                    selected = (int)i;
                }
            }
            if (selected >= 0) {
                action = s_schedules[selected].action;
                found = true;
            }
        }
    } else if (s_mode == SCHEDULE_MODE_ALTERNATE_24H) {
        int phase = 0;
        rtc_datetime_t boundary = s_alternate_next_at;
        while (compare_datetime(now, &boundary) >= 0) {
            phase++;
            boundary = add_days(&boundary, 1);
            if (!s_repeat && phase >= 1) {
                break;
            }
        }
        action = alternate_action_for_phase(phase);
        found = true;
    } else if (s_mode == SCHEDULE_MODE_LOCK_UNTIL &&
               s_lock_active &&
               compare_datetime(now, &s_unlock_at) < 0) {
        action = SCHEDULE_ACTION_CLOSE;
        found = true;
    }

    unlock_schedule();
    if (found) {
        *out_action = action;
    }
    return found;
}

static bool no_enabled_events(void)
{
    for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
        if (s_schedules[i].enabled) {
            return false;
        }
    }
    return true;
}

bool schedule_should_run_now(
    const rtc_datetime_t *now,
    daily_schedule_t *out_schedule
)
{
    if (!rtc_datetime_is_valid(now) || !lock_schedule(__func__)) {
        return false;
    }

    bool should_run = false;
    bool state_changed = false;
    daily_schedule_t result = {0};

    if (s_mode == SCHEDULE_MODE_DAILY_EVENTS) {
        if (s_repeat) {
            for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                daily_schedule_t *event = &s_schedules[i];
                bool ran_today =
                    event->last_run_year == now->year &&
                    event->last_run_month == now->month &&
                    event->last_run_day == now->day;
                if (event->enabled && !ran_today &&
                    event->hour == now->hour && event->minute == now->minute) {
                    event->last_run_year = now->year;
                    event->last_run_month = now->month;
                    event->last_run_day = now->day;
                    result = *event;
                    should_run = true;
                    break;
                }
            }
        } else {
            int latest_due = -1;
            for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                daily_schedule_t *event = &s_schedules[i];
                if (event->enabled && compare_datetime(&event->run_at, now) <= 0) {
                    if (latest_due < 0 ||
                        compare_datetime(&event->run_at, &s_schedules[latest_due].run_at) > 0) {
                        latest_due = (int)i;
                    }
                }
            }
            if (latest_due >= 0) {
                result = s_schedules[latest_due];
                should_run = true;
                for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
                    if (s_schedules[i].enabled &&
                        compare_datetime(&s_schedules[i].run_at, now) <= 0) {
                        s_schedules[i].enabled = false;
                        state_changed = true;
                    }
                }
                if (no_enabled_events()) {
                    s_mode = SCHEDULE_MODE_DISABLED;
                }
            }
        }
    } else if (s_mode == SCHEDULE_MODE_ALTERNATE_24H) {
        if (compare_datetime(now, &s_alternate_next_at) >= 0) {
            if (!s_repeat) {
                if (s_alternate_phase == 0) {
                    rtc_datetime_t finish_at = add_days(&s_alternate_next_at, 1);
                    s_alternate_phase = 1;
                    result.action = alternate_action_for_phase(1);
                    result.enabled = true;
                    should_run = true;
                    if (compare_datetime(now, &finish_at) >= 0) {
                        s_mode = SCHEDULE_MODE_DISABLED;
                    } else {
                        s_alternate_next_at = finish_at;
                    }
                } else {
                    s_mode = SCHEDULE_MODE_DISABLED;
                }
            } else {
                do {
                    s_alternate_phase++;
                    s_alternate_next_at = add_days(&s_alternate_next_at, 1);
                } while (compare_datetime(now, &s_alternate_next_at) >= 0);
                result.action = alternate_action_for_phase(s_alternate_phase);
                result.enabled = true;
                should_run = true;
            }
            state_changed = true;
        }
    } else if (s_mode == SCHEDULE_MODE_LOCK_UNTIL &&
               s_lock_active &&
               compare_datetime(now, &s_unlock_at) >= 0) {
        result.enabled = true;
        result.action = SCHEDULE_ACTION_OPEN;
        s_lock_active = false;
        s_mode = SCHEDULE_MODE_DISABLED;
        should_run = true;
        state_changed = true;
    }

    if (state_changed) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(persist_schedule_locked());
    }
    unlock_schedule();

    if (should_run && out_schedule != NULL) {
        *out_schedule = result;
    }
    return should_run;
}

const char *schedule_action_name(schedule_action_t action)
{
    return action == SCHEDULE_ACTION_OPEN ? "open" : "close";
}

const char *schedule_mode_name(schedule_mode_t mode)
{
    switch (mode) {
    case SCHEDULE_MODE_DISABLED:
        return "disabled";
    case SCHEDULE_MODE_DAILY_EVENTS:
        return "timed_events";
    case SCHEDULE_MODE_ALTERNATE_24H:
        return "alternate_24h";
    case SCHEDULE_MODE_LOCK_UNTIL:
        return "lock_until";
    default:
        return "unknown";
    }
}

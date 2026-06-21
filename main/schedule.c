#include "schedule.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* 동시에 저장할 수 있는 하루 스케줄 개수입니다. cycle은 open/close 2개가 필요합니다. */
#define SCHEDULE_SLOT_COUNT 2

/* 여러 태스크가 동시에 스케줄을 읽고/쓰기 때문에 mutex로 보호합니다. */
static SemaphoreHandle_t s_lock;

/* 현재 저장된 스케줄 목록입니다. 처음에는 모두 꺼진 상태입니다. */
static daily_schedule_t s_schedules[SCHEDULE_SLOT_COUNT] = {
    {
        .enabled = false,
        .hour = 7,
        .minute = 0,
        .action = SCHEDULE_ACTION_OPEN,
        .last_run_year = 0,
        .last_run_month = 0,
        .last_run_day = 0,
    },
    {
        .enabled = false,
        .hour = 18,
        .minute = 0,
        .action = SCHEDULE_ACTION_CLOSE,
        .last_run_year = 0,
        .last_run_month = 0,
        .last_run_day = 0,
    },
};

esp_err_t schedule_init(void)
{
    /* 스케줄 데이터를 안전하게 보호하기 위한 mutex를 만듭니다. */
    s_lock = xSemaphoreCreateMutex();
    /* mutex 생성 실패 시 메모리 부족 에러를 반환합니다. */
    return s_lock == NULL ? ESP_ERR_NO_MEM : ESP_OK;
}

esp_err_t schedule_set_daily(int hour, int minute, schedule_action_t action)
{
    /* 시/분 범위가 이상하면 스케줄을 저장하지 않습니다. */
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 여기부터 스케줄 값을 바꾸므로 다른 태스크가 동시에 접근하지 못하게 잠급니다. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* 단일 스케줄을 넣을 때는 기존 2칸을 모두 지우고 첫 번째 칸만 사용합니다. */
    memset(s_schedules, 0, sizeof(s_schedules));
    /* 스케줄을 켭니다. */
    s_schedules[0].enabled = true;
    /* 사용자가 입력한 시각을 저장합니다. */
    s_schedules[0].hour = hour;
    s_schedules[0].minute = minute;
    /* open 또는 close 동작을 저장합니다. */
    s_schedules[0].action = action;
    /* 새 스케줄을 넣었으니 오늘 이미 실행했다는 기록을 지웁니다. */
    s_schedules[0].last_run_year = 0;
    s_schedules[0].last_run_month = 0;
    s_schedules[0].last_run_day = 0;
    /* 스케줄 수정이 끝났으므로 잠금을 풉니다. */
    xSemaphoreGive(s_lock);

    return ESP_OK;
}

esp_err_t schedule_set_cycle(int open_hour, int open_minute, int close_hour, int close_minute)
{
    /* 여닫기 스케줄은 open 시간과 close 시간이 모두 정상 범위여야 합니다. */
    if (open_hour < 0 || open_hour > 23 || open_minute < 0 || open_minute > 59 ||
        close_hour < 0 || close_hour > 23 || close_minute < 0 || close_minute > 59) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 두 칸을 한 번에 바꾸기 위해 잠급니다. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* 첫 번째 칸은 open 스케줄입니다. */
    s_schedules[0] = (daily_schedule_t) {
        .enabled = true,
        .hour = open_hour,
        .minute = open_minute,
        .action = SCHEDULE_ACTION_OPEN,
        .last_run_year = 0,
        .last_run_month = 0,
        .last_run_day = 0,
    };
    /* 두 번째 칸은 close 스케줄입니다. */
    s_schedules[1] = (daily_schedule_t) {
        .enabled = true,
        .hour = close_hour,
        .minute = close_minute,
        .action = SCHEDULE_ACTION_CLOSE,
        .last_run_year = 0,
        .last_run_month = 0,
        .last_run_day = 0,
    };
    xSemaphoreGive(s_lock);

    return ESP_OK;
}

void schedule_disable(void)
{
    /* 스케줄 값을 바꾸기 전에 잠급니다. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* 모든 스케줄 칸을 끕니다. */
    for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
        s_schedules[i].enabled = false;
    }
    /* 수정이 끝났으므로 잠금을 풉니다. */
    xSemaphoreGive(s_lock);
}

daily_schedule_t schedule_get_copy(void)
{
    /* 현재 스케줄을 복사해서 반환하기 위한 임시 변수입니다. */
    daily_schedule_t copy;
    /* 읽는 중에 다른 태스크가 바꾸지 못하게 잠급니다. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    copy = s_schedules[0];
    /* 복사가 끝났으므로 잠금을 풉니다. */
    xSemaphoreGive(s_lock);
    return copy;
}

size_t schedule_get_all(daily_schedule_t *out_schedules, size_t max_count)
{
    /* 출력 배열이 없으면 0개를 반환합니다. */
    if (out_schedules == NULL || max_count == 0) {
        return 0;
    }

    /* 최대 SCHEDULE_SLOT_COUNT개까지만 복사합니다. */
    size_t count = max_count < SCHEDULE_SLOT_COUNT ? max_count : SCHEDULE_SLOT_COUNT;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < count; i++) {
        out_schedules[i] = s_schedules[i];
    }
    xSemaphoreGive(s_lock);

    return count;
}

bool schedule_should_run_now(const rtc_datetime_t *now, daily_schedule_t *out_schedule)
{
    /* 현재 시간이 없으면 판단할 수 없습니다. */
    if (now == NULL) {
        return false;
    }

    /* 기본값은 실행하지 않음입니다. */
    bool should_run = false;

    /* 스케줄 데이터를 읽고 last_run 값을 바꿀 수 있으므로 잠급니다. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < SCHEDULE_SLOT_COUNT; i++) {
        daily_schedule_t *schedule = &s_schedules[i];
        /* 같은 날짜에 이미 실행했는지 확인합니다. 하루에 한 번만 실행하기 위해서입니다. */
        bool already_ran_today =
            schedule->last_run_year == now->year &&
            schedule->last_run_month == now->month &&
            schedule->last_run_day == now->day;

        /* 스케줄이 켜져 있고, 오늘 아직 안 돌았고, 시/분이 일치하면 실행 대상입니다. */
        if (schedule->enabled &&
            !already_ran_today &&
            now->hour == schedule->hour &&
            now->minute == schedule->minute) {
            /* 오늘 실행했다는 기록을 남겨 같은 분에 계속 반복 실행되는 것을 막습니다. */
            schedule->last_run_year = now->year;
            schedule->last_run_month = now->month;
            schedule->last_run_day = now->day;
            should_run = true;
            /* 호출자가 어떤 스케줄이 실행됐는지 알고 싶으면 복사해줍니다. */
            if (out_schedule != NULL) {
                *out_schedule = *schedule;
            }
            break;
        }
    }
    /* 판단이 끝났으므로 잠금을 풉니다. */
    xSemaphoreGive(s_lock);

    return should_run;
}

const char *schedule_action_name(schedule_action_t action)
{
    /* 로그와 콘솔에 보여줄 동작 이름을 문자열로 바꿉니다. */
    switch (action) {
    case SCHEDULE_ACTION_OPEN:
        return "open";
    case SCHEDULE_ACTION_CLOSE:
        return "close";
    default:
        return "unknown";
    }
}

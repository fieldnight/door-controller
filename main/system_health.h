#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 제품에서 오래 살아 있어야 하는 task를 구분하기 위한 번호입니다. */
typedef enum {
    SYSTEM_TASK_SCHEDULE = 0,
    SYSTEM_TASK_RFID,
    SYSTEM_TASK_PASSAGE,
    SYSTEM_TASK_CLIMATE,
    SYSTEM_TASK_CONSOLE,
    SYSTEM_TASK_COUNT,
} system_task_id_t;

/* Task Watchdog을 초기화합니다. 이미 초기화되어 있어도 정상으로 봅니다. */
esp_err_t system_health_init_watchdog(void);

/* 생성된 task handle을 진단용 목록에 저장합니다. */
void system_health_register_task(system_task_id_t id, const char *name, TaskHandle_t handle);

/* 현재 task를 watchdog 감시 대상에 등록합니다. */
void system_health_watch_current_task(const char *name);

/* 현재 task가 살아 있다고 watchdog에 알려줍니다. */
void system_health_feed_watchdog(void);

/* heap과 task stack 여유량을 출력합니다. */
void system_health_print(void);

#include "system_health.h"

#include <stdio.h>
#include "app_config.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"

static const char *TAG = "system_health";

typedef struct {
    const char *name;
    TaskHandle_t handle;
} monitored_task_t;

static monitored_task_t s_tasks[SYSTEM_TASK_COUNT];

esp_err_t system_health_init_watchdog(void)
{
    /*
     * Task Watchdog은 "주기적으로 살아 있다고 신호를 줘야 하는 task"를 감시합니다.
     * trigger_panic=true라서, 감시 대상 task가 멈추면 재부팅/패닉 로그로 문제를 드러냅니다.
     */
    const esp_task_wdt_config_t config = {
        .timeout_ms = APP_TASK_WDT_TIMEOUT_MS,
        .idle_core_mask = 0,
        .trigger_panic = true,
    };

    esp_err_t err = esp_task_wdt_init(&config);
    if (err == ESP_ERR_INVALID_STATE) {
        /* ESP-IDF 설정에 의해 이미 켜져 있을 수도 있으므로 실패로 보지 않습니다. */
        return ESP_OK;
    }
    return err;
}

void system_health_register_task(system_task_id_t id, const char *name, TaskHandle_t handle)
{
    /* task handle은 stack 사용량을 확인할 때 필요합니다. */
    if (id < 0 || id >= SYSTEM_TASK_COUNT) {
        return;
    }

    s_tasks[id].name = name;
    s_tasks[id].handle = handle;
}

void system_health_watch_current_task(const char *name)
{
    /*
     * 현재 실행 중인 task를 watchdog에 등록합니다.
     * 이미 등록된 경우도 있을 수 있으므로 에러는 로그만 남깁니다.
     */
    esp_err_t err = esp_task_wdt_add(NULL);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "watchdog add failed for %s: %s", name, esp_err_to_name(err));
    }
}

void system_health_feed_watchdog(void)
{
    /* 현재 task가 멈추지 않고 살아 있다고 watchdog에 알려줍니다. */
    esp_err_t err = esp_task_wdt_reset();
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "watchdog reset failed: %s", esp_err_to_name(err));
    }
}

void system_health_print(void)
{
    /*
     * heap은 ESP32가 동적으로 사용할 수 있는 RAM입니다.
     * 현재 프로젝트는 동적 할당을 거의 쓰지 않지만, 장기 운용 중 줄어드는지 확인하는 용도입니다.
     */
    printf("\nSystem health:\n");
    printf("  Free heap: %u bytes\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    printf("  Minimum free heap since boot: %u bytes\n", (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
    printf("  Largest free block: %u bytes\n", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    /*
     * stack high-water mark는 "지금까지 가장 위험했던 순간에도 남아 있던 stack 크기"입니다.
     * 숫자가 너무 작으면 stack overflow 위험이 있습니다.
     */
    printf("  Task stack high-water marks:\n");
    for (int i = 0; i < SYSTEM_TASK_COUNT; i++) {
        const monitored_task_t *task = &s_tasks[i];
        if (task->handle == NULL) {
            printf("    %-12s: not created\n", task->name != NULL ? task->name : "(empty)");
            continue;
        }
        printf(
            "    %-12s: %u words free\n",
            task->name,
            (unsigned)uxTaskGetStackHighWaterMark(task->handle)
        );
    }
    printf("\n");
}

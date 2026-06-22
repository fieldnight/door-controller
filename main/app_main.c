#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "card_profiles.h"
#include "console_commands.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "rfid_rc522.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"
#include "system_health.h"

/* 같은 카드/폰을 리더기에 계속 올려두었을 때 같은 동작을 너무 자주 반복하지 않기 위한 시간입니다. */
#define CARD_REPEAT_SUPPRESS_MS 2000

static const char *TAG = "auto_door";

static void run_scheduled_action(schedule_action_t action)
{
    /* 스케줄 결과가 open이면 서보를 열림 각도로 움직입니다. */
    if (action == SCHEDULE_ACTION_OPEN) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_open());
        return;
    }

    /* open이 아니면 close로 보고 서보를 닫힘 각도로 움직입니다. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_close());
}

static void schedule_task(void *arg)
{
    /* FreeRTOS task 인자는 여기서 쓰지 않으므로 명시적으로 무시합니다. */
    (void)arg;

    /* 이 task를 watchdog 감시 대상에 등록합니다. */
    system_health_watch_current_task("schedule_task");

    /* RTC가 빠졌을 때 같은 경고 로그가 계속 도배되지 않도록 마지막 출력 시간을 기억합니다. */
    TickType_t last_rtc_warning_tick = 0;

    while (true) {
        /* 이 task가 멈추지 않고 살아 있다는 신호를 watchdog에 보냅니다. */
        system_health_feed_watchdog();

        /* DS3231 RTC에서 현재 시간을 읽습니다. */
        rtc_datetime_t now;
        esp_err_t err = rtc_ds3231_get_time(&now);
        if (err == ESP_OK) {
            /* 지금 시간이 스케줄 실행 조건과 맞는지 확인합니다. */
            daily_schedule_t schedule;
            if (schedule_should_run_now(&now, &schedule)) {
                char time_text[32];
                rtc_datetime_to_string(&now, time_text, sizeof(time_text));

                ESP_LOGI(TAG, "scheduled action fired at %s: %s", time_text, schedule_action_name(schedule.action));
                run_scheduled_action(schedule.action);
            }
        } else {
            /*
             * RTC가 빠졌거나 배선이 불안정하면 시간 기반 스케줄은 판단할 수 없습니다.
             * 그래도 task는 계속 살려둡니다. 콘솔, RFID, 서보 같은 나머지 기능은 계속 쓸 수 있어야 합니다.
             */
            TickType_t now_tick = xTaskGetTickCount();
            if (last_rtc_warning_tick == 0 ||
                (now_tick - last_rtc_warning_tick) >= pdMS_TO_TICKS(APP_RTC_WARN_INTERVAL_MS)) {
                ESP_LOGW(TAG, "RTC read failed in schedule task: %s", esp_err_to_name(err));
                last_rtc_warning_tick = now_tick;
            }
        }

        /* 1초마다 한 번씩만 스케줄을 확인합니다. */
        vTaskDelay(pdMS_TO_TICKS(APP_SCHEDULE_POLL_MS));
    }
}

static bool uid_is_same(const rfid_uid_t *a, const rfid_uid_t *b)
{
    /* UID 길이와 실제 바이트가 모두 같으면 같은 카드/폰으로 봅니다. */
    return a->length == b->length && memcmp(a->bytes, b->bytes, a->length) == 0;
}

static esp_err_t apply_payload_text(const char *payload_text, const char *uid_text)
{
    /* HCE에서 읽은 문자열 payload를 구조체로 해석합니다. */
    nfc_payload_t payload = {0};
    esp_err_t parse_result = nfc_payload_parse(payload_text, &payload);
    if (parse_result != ESP_OK) {
        ESP_LOGW(TAG, "HCE payload parse failed: %s text=\"%s\"", esp_err_to_name(parse_result), payload_text);
        ESP_ERROR_CHECK_WITHOUT_ABORT(rfid_rc522_send_hce_result("ERR|parse"));
        return parse_result;
    }

    /* 해석된 payload를 실제 스케줄/서보 동작으로 적용합니다. */
    esp_err_t apply_result = nfc_payload_apply(&payload);
    char result_text[48] = {0};
    if (apply_result == ESP_OK) {
        snprintf(result_text, sizeof(result_text), "OK|%s|applied", nfc_payload_mode_name(payload.mode));
    } else {
        snprintf(result_text, sizeof(result_text), "ERR|%s", esp_err_to_name(apply_result));
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(rfid_rc522_send_hce_result(result_text));

    ESP_LOGI(
        TAG,
        "HCE payload applied: uid=%s title=\"%s\" mode=%s start=%02d:%02d end=%02d:%02d result=%s",
        uid_text,
        payload.title,
        nfc_payload_mode_name(payload.mode),
        payload.start_hour,
        payload.start_minute,
        payload.end_hour,
        payload.end_minute,
        esp_err_to_name(apply_result)
    );
    return apply_result;
}

static esp_err_t apply_fixed_uid_fallback(const rfid_uid_t *uid, const char *uid_text, esp_err_t hce_result)
{
    /*
     * 모바일 HCE payload를 못 읽었을 때만 물리 RFID 카드 UID 기반 예비 동작을 확인합니다.
     * 최종 제품이 "폰 payload만 사용"으로 확정되면 이 fallback은 나중에 제거해도 됩니다.
     */
    const card_profile_t *profile = card_profiles_find_by_uid(uid);
    if (profile == NULL) {
        ESP_LOGW(TAG, "no HCE payload and no fixed card profile: UID=%s HCE=%s", uid_text, esp_err_to_name(hce_result));
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t apply_result = card_profiles_apply(profile);
    if (apply_result == ESP_OK) {
        ESP_LOGI(
            TAG,
            "fixed UID fallback applied: title=\"%s\" mode=%s start=%02d:%02d end=%02d:%02d",
            profile->title,
            card_mode_name(profile->mode),
            profile->start_hour,
            profile->start_minute,
            profile->end_hour,
            profile->end_minute
        );
    } else {
        ESP_LOGE(TAG, "fixed UID fallback failed: %s", esp_err_to_name(apply_result));
    }

    return apply_result;
}

static bool create_monitored_task(
    TaskFunction_t task_function,
    const char *task_name,
    uint32_t stack_size,
    UBaseType_t priority,
    system_task_id_t task_id
)
{
    /*
     * task 생성도 실패할 수 있습니다. 예를 들어 RAM이 부족하면 새 task가 만들어지지 않습니다.
     * 그래서 결과를 꼭 확인하고, health 명령에서 볼 수 있도록 task handle을 등록합니다.
     */
    TaskHandle_t handle = NULL;
    BaseType_t result = xTaskCreate(task_function, task_name, stack_size, NULL, priority, &handle);
    if (result != pdPASS || handle == NULL) {
        ESP_LOGE(TAG, "task create failed: %s", task_name);
        return false;
    }

    system_health_register_task(task_id, task_name, handle);
    ESP_LOGI(TAG, "task created: %s stack=%u priority=%u", task_name, (unsigned)stack_size, (unsigned)priority);
    return true;
}

static void rfid_task(void *arg)
{
    /* FreeRTOS task 인자는 여기서 쓰지 않으므로 명시적으로 무시합니다. */
    (void)arg;

    /* 이 task를 watchdog 감시 대상에 등록합니다. */
    system_health_watch_current_task("rfid_task");

    /*
     * 마지막으로 처리한 UID와 payload를 기억합니다.
     * 같은 폰을 계속 대고 있을 때 같은 payload를 1초에 여러 번 적용하지 않기 위한 장치입니다.
     */
    rfid_uid_t last_uid = {0};
    char last_payload[NFC_PAYLOAD_MAX_LEN] = {0};
    TickType_t last_applied_tick = 0;

    while (true) {
        system_health_feed_watchdog();

        /* RC522 앞에 카드/폰이 있는지 확인하고 UID를 읽습니다. */
        rfid_uid_t uid = {0};
        esp_err_t err = rfid_rc522_poll(&uid);
        if (err == ESP_OK) {
            TickType_t now_tick = xTaskGetTickCount();

            char uid_text[RFID_UID_MAX_LEN * 3] = {0};
            rfid_uid_to_string(&uid, uid_text, sizeof(uid_text));

            /*
             * 먼저 모바일 HCE payload를 읽어 봅니다.
             * 같은 폰은 UID가 같아도, 앱에서 선택한 카드 payload는 달라질 수 있으므로 payload를 우선합니다.
             */
            char payload_text[NFC_PAYLOAD_MAX_LEN] = {0};
            esp_err_t hce_result = rfid_rc522_read_hce_payload(payload_text, sizeof(payload_text));
            if (hce_result == ESP_OK) {
                bool same_payload = strcmp(payload_text, last_payload) == 0;
                bool too_soon = (now_tick - last_applied_tick) < pdMS_TO_TICKS(CARD_REPEAT_SUPPRESS_MS);

                if (!same_payload || !too_soon) {
                    ESP_LOGI(TAG, "NFC phone payload detected, UID=%s payload=\"%s\"", uid_text, payload_text);
                    (void)apply_payload_text(payload_text, uid_text);
                    snprintf(last_payload, sizeof(last_payload), "%s", payload_text);
                    last_uid = uid;
                    last_applied_tick = now_tick;
                }
            } else {
                /*
                 * HCE가 아니거나 payload 읽기에 실패한 경우에는 물리 카드 UID fallback을 사용합니다.
                 * 이때는 같은 UID를 짧은 시간에 반복 처리하지 않습니다.
                 */
                bool same_uid = uid_is_same(&uid, &last_uid);
                bool too_soon = (now_tick - last_applied_tick) < pdMS_TO_TICKS(CARD_REPEAT_SUPPRESS_MS);

                if (!same_uid || !too_soon) {
                    ESP_LOGI(TAG, "NFC/RFID target detected, UID=%s", uid_text);
                    (void)apply_fixed_uid_fallback(&uid, uid_text, hce_result);
                    last_payload[0] = '\0';
                    last_uid = uid;
                    last_applied_tick = now_tick;
                }
            }
        }

        /* 정해진 주기마다 카드/폰을 다시 확인합니다. */
        vTaskDelay(pdMS_TO_TICKS(APP_RFID_POLL_MS));
    }
}

void app_main(void)
{
    /*
     * 이 프로젝트는 사용자가 요구한 대로 스케줄을 플래시에 저장하지 않습니다.
     * 즉 전원을 끄면 현재 적용된 스케줄은 사라지고, 다시 NFC payload를 찍어 적용해야 합니다.
     */

    ESP_LOGI(TAG, "automatic door controller starting");
    ESP_LOGI(TAG, "RTC: SDA GPIO%d, SCL GPIO%d", APP_I2C_SDA_GPIO, APP_I2C_SCL_GPIO);
    ESP_LOGI(
        TAG,
        "RFID: SCK GPIO%d, MISO GPIO%d, MOSI GPIO%d, CS GPIO%d, RST GPIO%d",
        APP_RFID_SCLK_GPIO,
        APP_RFID_MISO_GPIO,
        APP_RFID_MOSI_GPIO,
        APP_RFID_CS_GPIO,
        APP_RFID_RST_GPIO
    );
    ESP_LOGI(TAG, "Servo: signal GPIO%d", APP_SERVO_GPIO);

    /* 스케줄 저장소와 watchdog을 먼저 초기화합니다. */
    ESP_ERROR_CHECK(schedule_init());
    ESP_ERROR_CHECK(system_health_init_watchdog());

    /*
     * RTC를 초기화합니다.
     * 실패해도 시스템 전체를 죽이지 않습니다. 콘솔/RFID/서보 테스트는 계속 가능해야 하기 때문입니다.
     */
    esp_err_t rtc_result = rtc_ds3231_init();
    if (rtc_result == ESP_OK) {
        ESP_LOGI(TAG, "DS3231 RTC initialized");
    } else {
        ESP_LOGW(
            TAG,
            "DS3231 RTC not ready: %s. Schedule task will stay alive, but time-based actions need RTC wiring.",
            esp_err_to_name(rtc_result)
        );
    }

    /* 스케줄 task는 RTC 초기화 성공 여부와 관계없이 켭니다. RTC가 안 읽히면 내부에서 조용히 대기합니다. */
    create_monitored_task(schedule_task, "schedule_task", APP_SCHEDULE_TASK_STACK, 5, SYSTEM_TASK_SCHEDULE);

    /* 서보 PWM 기능을 초기화합니다. */
    esp_err_t servo_result = servo_sg90_init();
    if (servo_result == ESP_OK) {
        ESP_LOGI(TAG, "SG90 servo PWM initialized");
    } else {
        ESP_LOGE(TAG, "SG90 servo init failed: %s", esp_err_to_name(servo_result));
    }

    /*
     * RFID-RC522 리더기를 초기화합니다.
     * 정상 연결되면 별도 task에서 계속 카드/폰을 감지합니다.
     */
    esp_err_t rfid_result = rfid_rc522_init();
    if (rfid_result == ESP_OK) {
        ESP_LOGI(TAG, "RFID-RC522 initialized");
        create_monitored_task(rfid_task, "rfid_task", APP_RFID_TASK_STACK, 5, SYSTEM_TASK_RFID);
    } else {
        ESP_LOGW(
            TAG,
            "RFID-RC522 not ready: %s. Card detection is disabled until wiring is fixed.",
            esp_err_to_name(rfid_result)
        );
    }

    /* 마지막으로 사용자가 직접 명령을 입력할 수 있는 콘솔 task를 켭니다. */
    create_monitored_task(console_commands_task, "console_task", APP_CONSOLE_TASK_STACK, 4, SYSTEM_TASK_CONSOLE);
}

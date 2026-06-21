#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "card_profiles.h"
#include "console_commands.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "nvs_flash.h"
#include "rfid_rc522.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"

static const char *TAG = "auto_door";

static void run_scheduled_action(schedule_action_t action)
{
    /* 스케줄이 open이면 서보를 열림 각도로 움직입니다. */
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

    while (true) {
        /* RTC에서 읽은 현재 시간을 담을 변수입니다. */
        rtc_datetime_t now;
        /* DS3231 RTC에서 현재 시간을 읽습니다. */
        esp_err_t err = rtc_ds3231_get_time(&now);
        if (err == ESP_OK) {
            /* 지금 실행해야 하는 스케줄 정보를 받을 변수입니다. */
            daily_schedule_t schedule;
            /* 현재 시간이 저장된 스케줄 시간과 일치하는지 확인합니다. */
            if (schedule_should_run_now(&now, &schedule)) {
                /* 사람이 읽기 좋게 현재 시간을 문자열로 바꿉니다. */
                char time_text[32];
                rtc_datetime_to_string(&now, time_text, sizeof(time_text));
                /* 몇 시에 어떤 동작이 실행됐는지 로그로 남깁니다. */
                ESP_LOGI(TAG, "scheduled action fired at %s: %s", time_text, schedule_action_name(schedule.action));
                /* 실제 서보 open/close 동작을 실행합니다. */
                run_scheduled_action(schedule.action);
            }
        } else {
            /*
             * RTC가 잠깐 빠졌거나 배선이 불안정하면 경고만 찍고 계속 반복합니다.
             * 여기서 프로그램을 멈추면 나머지 콘솔/RFID 기능까지 같이 죽기 때문입니다.
             */
            ESP_LOGW(TAG, "RTC read failed in schedule task: %s", esp_err_to_name(err));
        }

        /* 너무 자주 확인하면 CPU를 낭비하므로 설정된 주기만큼 쉬었다가 다시 확인합니다. */
        vTaskDelay(pdMS_TO_TICKS(APP_SCHEDULE_POLL_MS));
    }
}

static bool uid_is_same(const rfid_uid_t *a, const rfid_uid_t *b)
{
    /* 두 UID의 길이가 같고 실제 바이트 내용도 같으면 같은 카드/폰으로 봅니다. */
    return a->length == b->length && memcmp(a->bytes, b->bytes, a->length) == 0;
}

static void apply_hce_payload_or_fallback_uid(const rfid_uid_t *uid, const char *uid_text)
{
    /*
     * 제품의 메인 정책입니다.
     *
     * 여러 사람이 각자 자기 폰을 찍는 구조에서는 UID를 기준으로 동작을 정하면 안 됩니다.
     * 폰마다 UID가 다를 수도 있고, 같은 폰 안에서 만든 여러 카드가 같은 UID처럼 보일 수도 있습니다.
     *
     * 그래서 ESP32는 "이 폰이 누구냐"보다 "폰이 어떤 payload를 보냈냐"를 먼저 봅니다.
     * 예: WBEE|벌통1|cycle|07:00|18:00
     */
    char payload_text[NFC_PAYLOAD_MAX_LEN] = {0};
    esp_err_t hce_result = rfid_rc522_read_hce_payload(payload_text, sizeof(payload_text));
    if (hce_result == ESP_OK) {
        /* HCE에서 읽은 문자열 payload를 구조체로 파싱합니다. */
        nfc_payload_t payload = {0};
        esp_err_t parse_result = nfc_payload_parse(payload_text, &payload);
        if (parse_result != ESP_OK) {
            ESP_LOGW(TAG, "HCE payload parse failed: %s text=\"%s\"", esp_err_to_name(parse_result), payload_text);
            return;
        }

        /* 파싱된 payload를 실제 스케줄에 적용합니다. */
        esp_err_t apply_result = nfc_payload_apply(&payload);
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
        return;
    }

    /*
     * HCE payload를 못 읽었을 때만 예비 기능으로 물리 RFID 카드 UID를 확인합니다.
     * 최종 제품에서 "폰만 사용"으로 확정하면 이 fallback은 나중에 제거해도 됩니다.
     */
    const card_profile_t *profile = card_profiles_find_by_uid(uid);
    if (profile == NULL) {
        ESP_LOGW(TAG, "no HCE payload and no fixed card profile: UID=%s HCE=%s", uid_text, esp_err_to_name(hce_result));
        return;
    }

    /* 등록된 물리 카드라면 그 카드에 저장된 예비 스케줄을 적용합니다. */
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
}

static void rfid_task(void *arg)
{
    /* FreeRTOS task 인자는 여기서 쓰지 않으므로 명시적으로 무시합니다. */
    (void)arg;

    /* 마지막으로 본 UID입니다. 같은 폰/카드를 계속 대고 있을 때 로그가 너무 많이 찍히지 않게 씁니다. */
    rfid_uid_t last_uid = {0};
    /* 마지막으로 카드를 본 시각입니다. FreeRTOS tick 단위입니다. */
    TickType_t last_seen_tick = 0;

    while (true) {
        /* 이번 루프에서 읽은 카드 또는 폰의 UID를 담습니다. */
        rfid_uid_t uid = {0};
        /* RC522에게 "앞에 카드나 폰이 있니?"라고 물어봅니다. */
        esp_err_t err = rfid_rc522_poll(&uid);
        if (err == ESP_OK) {
            TickType_t now_tick = xTaskGetTickCount();

            /*
             * 같은 UID가 2초 안에 다시 읽히면 같은 카드를 계속 대고 있는 것으로 보고 중복 처리를 줄입니다.
             * 서로 다른 폰은 UID가 다를 수 있으므로 바로 새 이벤트로 처리됩니다.
             */
            bool duplicate =
                uid_is_same(&uid, &last_uid) &&
                (now_tick - last_seen_tick) < pdMS_TO_TICKS(2000);

            if (!duplicate) {
                /* UID는 동작 판단 기준이 아니라 디버그 로그용으로만 출력합니다. */
                char uid_text[RFID_UID_MAX_LEN * 3] = {0};
                rfid_uid_to_string(&uid, uid_text, sizeof(uid_text));
                ESP_LOGI(TAG, "NFC/RFID target detected, UID=%s", uid_text);

                /* 실제 동작 판단은 UID가 아니라 HCE payload를 우선합니다. */
                apply_hce_payload_or_fallback_uid(&uid, uid_text);

                /* 다음 중복 판정을 위해 마지막 UID를 갱신합니다. */
                last_uid = uid;
            }

            /* 마지막으로 카드/폰을 본 시각을 갱신합니다. */
            last_seen_tick = now_tick;
        }

        /* RFID는 설정된 주기마다 한 번씩 확인합니다. */
        vTaskDelay(pdMS_TO_TICKS(APP_RFID_POLL_MS));
    }
}

void app_main(void)
{
    /*
     * NVS는 ESP32 내부 작은 저장소입니다.
     * 지금은 복잡한 설정 저장보다는 ESP-IDF 기본 초기화 목적으로 사용합니다.
     */
    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES || nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    /* 부팅 직후 어떤 핀 구성을 쓰는지 모니터에 출력합니다. */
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

    /* 스케줄 저장/조회 기능을 먼저 초기화합니다. */
    ESP_ERROR_CHECK(schedule_init());

    /*
     * RTC 초기화입니다.
     * RTC가 정상 연결되면 시간 기반 스케줄 task를 켭니다.
     * RTC가 빠져 있어도 콘솔/RFID 테스트는 계속 할 수 있게 경고만 남깁니다.
     */
    esp_err_t rtc_result = rtc_ds3231_init();
    if (rtc_result == ESP_OK) {
        ESP_LOGI(TAG, "DS3231 RTC initialized");
        xTaskCreate(schedule_task, "schedule_task", 4096, NULL, 5, NULL);
    } else {
        ESP_LOGW(
            TAG,
            "DS3231 RTC not ready: %s. Time commands and schedules are disabled until wiring is fixed.",
            esp_err_to_name(rtc_result)
        );
    }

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
        xTaskCreate(rfid_task, "rfid_task", 4096, NULL, 5, NULL);
    } else {
        ESP_LOGW(
            TAG,
            "RFID-RC522 not ready: %s. Card detection is disabled until wiring is fixed.",
            esp_err_to_name(rfid_result)
        );
    }

    /* 마지막으로 사용자 명령을 받는 콘솔 task를 켭니다. */
    xTaskCreate(console_commands_task, "console_task", 4096, NULL, 4, NULL);
}

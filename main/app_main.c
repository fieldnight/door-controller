#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "app_config.h"
#include "battery_monitor.h"
#include "card_profiles.h"
#include "climate_stats.h"
#include "console_commands.h"
#include "device_identity.h"
#include "dht22_sensor.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "nvs_flash.h"
#include "passage_monitor.h"
#include "passage_stats.h"
#include "rfid_rc522.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"
#include "system_health.h"

/* 같은 카드/폰을 리더기에 계속 올려두었을 때 같은 동작을 너무 자주 반복하지 않기 위한 시간입니다. */
#define CARD_REPEAT_SUPPRESS_MS 2000
#define PHONE_TIME_TEXT_MAX_LEN 20
#define PHONE_TIME_MAX_OK_DRIFT_MINUTES 5
#define STATS_TEXT_MAX_LEN 96

static const char *TAG = "auto_door";

static bool datetime_to_epoch_minutes(const rtc_datetime_t *datetime, int64_t *out_minutes)
{
    if (!rtc_datetime_is_valid(datetime) || out_minutes == NULL) {
        return false;
    }

    struct tm tm_time = {
        .tm_year = datetime->year - 1900,
        .tm_mon = datetime->month - 1,
        .tm_mday = datetime->day,
        .tm_hour = datetime->hour,
        .tm_min = datetime->minute,
        .tm_sec = datetime->second,
        .tm_isdst = -1,
    };
    time_t epoch = mktime(&tm_time);
    if (epoch == (time_t)-1) {
        return false;
    }

    *out_minutes = (int64_t)(epoch / 60);
    return true;
}

static bool parse_phone_datetime(const char *text, rtc_datetime_t *out_time)
{
    if (text == NULL || out_time == NULL) {
        return false;
    }

    rtc_datetime_t parsed = {0};
    int matched = sscanf(
        text,
        "%d-%d-%d-%d:%d",
        &parsed.year,
        &parsed.month,
        &parsed.day,
        &parsed.hour,
        &parsed.minute
    );
    parsed.second = 0;
    if (matched != 5 || !rtc_datetime_is_valid(&parsed)) {
        return false;
    }

    *out_time = parsed;
    return true;
}

static void sync_rtc_from_phone_time_if_available(void)
{
    char phone_time_text[PHONE_TIME_TEXT_MAX_LEN] = {0};
    esp_err_t err = rfid_rc522_read_hce_phone_time(phone_time_text, sizeof(phone_time_text));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HCE phone time request failed: %s", esp_err_to_name(err));
        return;
    }

    rtc_datetime_t phone_time = {0};
    if (!parse_phone_datetime(phone_time_text, &phone_time)) {
        ESP_LOGW(TAG, "HCE phone time parse failed: \"%s\"", phone_time_text);
        return;
    }

    rtc_datetime_t rtc_before = {0};
    esp_err_t rtc_err = rtc_ds3231_get_time(&rtc_before);
    if (rtc_err == ESP_OK && rtc_datetime_is_valid(&rtc_before)) {
        int64_t phone_minutes = 0;
        int64_t rtc_minutes = 0;
        if (datetime_to_epoch_minutes(&phone_time, &phone_minutes) &&
            datetime_to_epoch_minutes(&rtc_before, &rtc_minutes)) {
            int64_t drift = phone_minutes - rtc_minutes;
            int64_t abs_drift = drift < 0 ? -drift : drift;
            ESP_LOGI(
                TAG,
                "phone time drift before RTC sync: %lld minutes (%s 5-minute tolerance)",
                (long long)drift,
                abs_drift <= PHONE_TIME_MAX_OK_DRIFT_MINUTES ? "within" : "outside"
            );
        }
    } else {
        ESP_LOGW(TAG, "RTC read before phone sync failed: %s", esp_err_to_name(rtc_err));
    }

    err = rtc_ds3231_set_time(&phone_time);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RTC phone sync failed: %s", esp_err_to_name(err));
        return;
    }

    passage_stats_start_hourly(&phone_time);
    climate_stats_note_time_sync(&phone_time);
    ESP_LOGI(
        TAG,
        "RTC synced from phone time: %04d-%02d-%02d %02d:%02d",
        phone_time.year,
        phone_time.month,
        phone_time.day,
        phone_time.hour,
        phone_time.minute
    );
}

static void append_device_id(char *buffer, size_t buffer_len)
{
    size_t used = strnlen(buffer, buffer_len);
    if (used >= buffer_len) {
        return;
    }

    snprintf(
        buffer + used,
        buffer_len - used,
        "|D=%s",
        device_identity_get_id()
    );
}

static void append_passage_counts(char *buffer, size_t buffer_len)
{
    passage_monitor_status_t status = {0};
    passage_monitor_get_status(&status);

    /*
     * Mobile parses this suffix as C=entrance_in,entrance_out,exit_in,exit_out.
     * Keep it compact because it is carried inside the HCE result APDU.
     */
    size_t used = strnlen(buffer, buffer_len);
    if (used >= buffer_len) {
        return;
    }

    snprintf(
        buffer + used,
        buffer_len - used,
        "|C=%u,%u,%u,%u",
        (unsigned)status.entrance_in_count,
        (unsigned)status.entrance_out_count,
        (unsigned)status.exit_in_count,
        (unsigned)status.exit_out_count
    );
}

static void format_stats_datetime(const rtc_datetime_t *datetime, char *buffer, size_t buffer_len)
{
    if (datetime == NULL || buffer == NULL || buffer_len == 0) {
        return;
    }

    snprintf(
        buffer,
        buffer_len,
        "%04d%02d%02d%02d%02d",
        datetime->year,
        datetime->month,
        datetime->day,
        datetime->hour,
        datetime->minute
    );
}

static esp_err_t send_passage_stats_apdus(void)
{
    /*
     * 24개 시간 버킷 전체를 담는 구조체라 RFID task 스택에 두지 않는다.
     * 이 함수는 NFC 처리 task 한 곳에서만 호출된다.
     */
    static passage_stats_snapshot_t snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    passage_stats_get_snapshot(&snapshot);

    char stats_text[STATS_TEXT_MAX_LEN] = {0};
    esp_err_t err = ESP_OK;
    snprintf(stats_text, sizeof(stats_text), "ST|BEGIN|D=%s", device_identity_get_id());
    err = rfid_rc522_send_hce_stats(stats_text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "stats begin APDU failed: %s", esp_err_to_name(err));
        return err;
    }

    /* BOOT은 시간 버킷이 아닌 현재 누적 요약이므로, 매 통계 탭에서 최신값을 보낸다. */
    snprintf(
        stats_text,
        sizeof(stats_text),
        "ST|BOOT|D=%s|%u,%u,%u,%u",
        device_identity_get_id(),
        (unsigned)snapshot.boot_counts.entrance_in,
        (unsigned)snapshot.boot_counts.entrance_out,
        (unsigned)snapshot.boot_counts.exit_in,
        (unsigned)snapshot.boot_counts.exit_out
    );
    err = rfid_rc522_send_hce_stats(stats_text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "boot stats APDU failed: %s", esp_err_to_name(err));
        return err;
    }
    if (!snapshot.boot_sent) {
        passage_stats_mark_boot_sent();
    }

    bool sent_closed_bucket = false;
    for (size_t i = 0; i < snapshot.bucket_count; i++) {
        const passage_stats_bucket_t *bucket = &snapshot.buckets[i];
        if (!bucket->valid) {
            continue;
        }

        if (bucket->closed && bucket->sent_complete) {
            continue;
        }

        char start_text[16] = {0};
        char end_text[16] = {0};
        format_stats_datetime(&bucket->start, start_text, sizeof(start_text));
        format_stats_datetime(&bucket->end, end_text, sizeof(end_text));

        snprintf(
            stats_text,
            sizeof(stats_text),
            "ST|B|D=%s|%s|%s|%u|%u,%u,%u,%u",
            device_identity_get_id(),
            start_text,
            end_text,
            bucket->closed ? 1U : 0U,
            (unsigned)bucket->counts.entrance_in,
            (unsigned)bucket->counts.entrance_out,
            (unsigned)bucket->counts.exit_in,
            (unsigned)bucket->counts.exit_out
        );

        err = rfid_rc522_send_hce_stats(stats_text);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "bucket stats APDU failed: %s", esp_err_to_name(err));
            return err;
        }

        if (bucket->closed) {
            sent_closed_bucket = true;
        }
    }

    snprintf(
        stats_text,
        sizeof(stats_text),
        "ST|END|D=%s|%u",
        device_identity_get_id(),
        snapshot.hourly_active ? 1U : 0U
    );
    err = rfid_rc522_send_hce_stats(stats_text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "stats end APDU failed: %s", esp_err_to_name(err));
        return err;
    }

    if (sent_closed_bucket) {
        passage_stats_mark_closed_buckets_sent();
    }

    return ESP_OK;
}

static esp_err_t send_climate_stats_apdus(void)
{
    /* 최근 24시간(최대 145개)의 온습도 샘플은 스택 대신 일반 메모리에 둔다. */
    static climate_stats_snapshot_t snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    climate_stats_get_snapshot(&snapshot);

    bool sent_sample = false;
    for (size_t i = 0; i < snapshot.sample_count; i++) {
        const climate_stats_sample_t *sample = &snapshot.samples[i];
        if (!sample->valid || sample->sent_complete) {
            continue;
        }

        char time_text[16] = {0};
        format_stats_datetime(&sample->time, time_text, sizeof(time_text));

        char stats_text[STATS_TEXT_MAX_LEN] = {0};
        snprintf(
            stats_text,
            sizeof(stats_text),
            "ST|CL|D=%s|%s|%d|%d",
            device_identity_get_id(),
            time_text,
            (int)sample->temperature_c_x10,
            (int)sample->humidity_percent_x10
        );

        esp_err_t err = rfid_rc522_send_hce_stats(stats_text);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "climate stats APDU failed: %s", esp_err_to_name(err));
            return err;
        }
        sent_sample = true;
    }

    if (sent_sample) {
        climate_stats_mark_samples_sent();
    }

    return ESP_OK;
}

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
    /* 부팅 후 현재 시각에 맞는 문 상태를 한 번 복구했는지 기억합니다. */
    bool startup_reconciled = false;

    while (true) {
        /* 이 task가 멈추지 않고 살아 있다는 신호를 watchdog에 보냅니다. */
        system_health_feed_watchdog();

        /* DS3231 RTC에서 현재 시간을 읽습니다. */
        rtc_datetime_t now;
        esp_err_t err = rtc_ds3231_get_time(&now);
        if (err == ESP_OK) {
            /*
             * 전원이 돌아온 직후에는 다음 예약 시각까지 기다리지 않습니다.
             * 저장된 스케줄과 현재 RTC 시각을 비교해 문이 지금 열려야 하는지 닫혀야 하는지 맞춥니다.
             */
            if (!startup_reconciled) {
                schedule_action_t recovery_action;
                if (schedule_get_recovery_action(&now, &recovery_action)) {
                    ESP_LOGI(TAG, "restoring door state from saved schedule: %s",
                             schedule_action_name(recovery_action));
                    run_scheduled_action(recovery_action);
                }
                startup_reconciled = true;
            }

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

static int16_t float_to_x10(float value)
{
    if (value >= 0.0f) {
        return (int16_t)(value * 10.0f + 0.5f);
    }
    return (int16_t)(value * 10.0f - 0.5f);
}

static void watchdog_friendly_delay_ms(uint32_t delay_ms)
{
    const uint32_t chunk_ms = 1000;
    uint32_t remaining_ms = delay_ms;

    while (remaining_ms > 0) {
        uint32_t wait_ms = remaining_ms > chunk_ms ? chunk_ms : remaining_ms;
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
        system_health_feed_watchdog();
        remaining_ms -= wait_ms;
    }
}

static void climate_task(void *arg)
{
    (void)arg;
    system_health_watch_current_task("climate_task");
    watchdog_friendly_delay_ms(APP_DHT22_WARMUP_MS);

    while (true) {
        system_health_feed_watchdog();

#if APP_DHT22_ENABLED
        dht22_reading_t reading = {0};
        esp_err_t read_err = dht22_sensor_read(&reading);
        if (read_err == ESP_OK) {
            rtc_datetime_t now = {0};
            esp_err_t rtc_err = rtc_ds3231_get_time(&now);
            if (rtc_err == ESP_OK && rtc_datetime_is_valid(&now)) {
                climate_stats_record_sample(
                    &now,
                    float_to_x10(reading.temperature_c),
                    float_to_x10(reading.humidity_percent)
                );
            } else {
                ESP_LOGW(TAG, "climate sample skipped: RTC read failed: %s", esp_err_to_name(rtc_err));
            }
        } else {
            ESP_LOGW(TAG, "DHT11 sample failed: %s", esp_err_to_name(read_err));
        }
#endif

        watchdog_friendly_delay_ms(APP_DHT22_SAMPLE_MS);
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
        char parse_error_text[96] = "ERR|parse";
        append_device_id(parse_error_text, sizeof(parse_error_text));
        ESP_ERROR_CHECK_WITHOUT_ABORT(rfid_rc522_send_hce_result(parse_error_text));
        return parse_result;
    }

    sync_rtc_from_phone_time_if_available();

    /* 해석된 payload를 실제 스케줄/서보 동작으로 적용합니다. */
    esp_err_t apply_result = nfc_payload_apply(&payload);
    char result_text[96] = {0};
    if (apply_result == ESP_OK) {
        snprintf(result_text, sizeof(result_text), "OK|%s|applied", nfc_payload_mode_name(payload.mode));
        append_passage_counts(result_text, sizeof(result_text));
        append_device_id(result_text, sizeof(result_text));
    } else {
        snprintf(result_text, sizeof(result_text), "ERR|%s", esp_err_to_name(apply_result));
        append_passage_counts(result_text, sizeof(result_text));
        append_device_id(result_text, sizeof(result_text));
    }
    esp_err_t result_send = rfid_rc522_send_hce_result(result_text);
    if (result_send != ESP_OK) {
        ESP_LOGW(TAG, "HCE step 4/5 result APDU failed: %s", esp_err_to_name(result_send));
    }
    if (result_send == ESP_OK) {
        /* 통계 전달 실패는 문 동작을 취소하거나 task를 재시작시키지 않는다. */
        (void)send_passage_stats_apdus();
        (void)send_climate_stats_apdus();
    }
    if (apply_result == ESP_OK) {
        esp_err_t acknowledge_result = servo_sg90_acknowledge();
        if (acknowledge_result != ESP_OK) {
            ESP_LOGW(TAG, "servo acknowledgement PWM failed: %s", esp_err_to_name(acknowledge_result));
        }
    }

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
    /* 같은 카드/폰이 리더 위에 계속 놓여 있을 때 HCE APDU를 반복하지 않는다. */
    rfid_uid_t field_uid = {0};
    bool field_transaction_completed = false;

    while (true) {
        system_health_feed_watchdog();

        /* RC522 앞에 카드/폰이 있는지 확인하고 UID를 읽습니다. */
        rfid_uid_t uid = {0};
        esp_err_t err = rfid_rc522_poll(&uid);
        if (err == ESP_OK) {
            if (field_transaction_completed && uid_is_same(&uid, &field_uid)) {
                /* 카드를 떼기 전까지는 이미 처리한 HCE payload/통계를 다시 요청하지 않는다. */
                watchdog_friendly_delay_ms(APP_RFID_POLL_MS);
                continue;
            }

            field_uid = uid;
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
                field_transaction_completed = true;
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
                    const card_profile_t *profile = card_profiles_find_by_uid(&uid);
                    if (profile != NULL) {
                        esp_err_t apply_result = card_profiles_apply(profile);
                        ESP_LOGI(
                            TAG,
                            "physical RFID card applied: UID=%s title=\"%s\" mode=%s HCE=%s result=%s",
                            uid_text,
                            profile->title,
                            card_mode_name(profile->mode),
                            esp_err_to_name(hce_result),
                            esp_err_to_name(apply_result)
                        );
                    } else {
                        ESP_LOGW(
                            TAG,
                            "no HCE payload and no fixed card profile: UID=%s HCE=%s",
                            uid_text,
                            esp_err_to_name(hce_result)
                        );
                    }
                    last_payload[0] = '\0';
                    last_uid = uid;
                    last_applied_tick = now_tick;
                }
            }
        } else {
            /* 카드가 필드에서 사라지면 다음 탭을 새 통신으로 허용한다. */
            field_uid.length = 0;
            field_transaction_completed = false;
        }

        /* 정해진 주기마다 카드/폰을 다시 확인합니다. */
        vTaskDelay(pdMS_TO_TICKS(APP_RFID_POLL_MS));
    }
}

void app_main(void)
{
    /*
     * 스케줄은 ESP32 내부 플래시의 NVS에 저장합니다.
     * 따라서 정전이나 watchdog 재부팅 뒤에도 마지막 스케줄을 복구할 수 있습니다.
     * 단, open_now/close_now로 잠깐 바꾼 물리적인 문 상태 자체는 스케줄이 아니므로 저장하지 않습니다.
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
    ESP_LOGI(
        TAG,
        "Passage sensors: entrance GPIO%d/GPIO%d, exit GPIO%d/GPIO%d",
        APP_ENTRANCE_SENSOR_1_GPIO,
        APP_ENTRANCE_SENSOR_2_GPIO,
        APP_EXIT_SENSOR_1_GPIO,
        APP_EXIT_SENSOR_2_GPIO
    );

    /*
     * NVS는 ESP32 플래시 안의 작은 설정 저장소입니다.
     * 저장소 형식이 바뀌었거나 공간이 부족한 특수 상황에서는 한 번 지우고 다시 초기화합니다.
     */
    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES || nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_result);

    /* NVS 준비 후 저장된 스케줄을 복구하고 watchdog을 초기화합니다. */
    ESP_ERROR_CHECK(device_identity_init());
    ESP_ERROR_CHECK(schedule_init());
    ESP_ERROR_CHECK(system_health_init_watchdog());
    ESP_ERROR_CHECK(passage_stats_init());
    ESP_ERROR_CHECK(climate_stats_init());

#if APP_BATTERY_MONITOR_ENABLED
    esp_err_t battery_result = battery_monitor_init();
    if (battery_result == ESP_OK) {
        ESP_LOGI(TAG, "Battery monitor initialized");
    } else {
        ESP_LOGW(TAG, "Battery monitor not ready: %s", esp_err_to_name(battery_result));
    }
#else
    ESP_LOGI(TAG, "Battery monitor disabled");
#endif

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

    /* 서보 PWM 기능을 초기화합니다. */
    esp_err_t servo_result = servo_sg90_init();
    if (servo_result == ESP_OK) {
        ESP_LOGI(TAG, "SG90 servo PWM initialized");
    } else {
        ESP_LOGE(TAG, "SG90 servo init failed: %s", esp_err_to_name(servo_result));
    }

    /*
     * 스케줄 task가 서보 초기화보다 먼저 실행되면 초기화되지 않은 PWM을 건드릴 수 있습니다.
     * 따라서 서보 준비가 끝난 다음 task를 시작합니다.
     */
    create_monitored_task(schedule_task, "schedule_task", APP_SCHEDULE_TASK_STACK, 5, SYSTEM_TASK_SCHEDULE);

    esp_err_t passage_result = passage_monitor_init();
    if (passage_result == ESP_OK) {
        ESP_LOGI(TAG, "TCRT passage monitor initialized");
        create_monitored_task(passage_monitor_task, "passage_task", APP_PASSAGE_TASK_STACK, 5, SYSTEM_TASK_PASSAGE);
    } else {
        ESP_LOGW(
            TAG,
            "TCRT passage monitor not ready: %s. Bee passage counting is disabled until wiring is fixed.",
            esp_err_to_name(passage_result)
        );
    }

#if APP_DHT22_ENABLED
    esp_err_t dht22_result = dht22_sensor_init();
    if (dht22_result == ESP_OK) {
        ESP_LOGI(TAG, "DHT22 temperature/humidity sensor initialized");
        create_monitored_task(climate_task, "climate_task", APP_CLIMATE_TASK_STACK, 4, SYSTEM_TASK_CLIMATE);
    } else {
        ESP_LOGW(
            TAG,
            "DHT22 not ready: %s. Climate sampling is disabled until wiring is fixed.",
            esp_err_to_name(dht22_result)
        );
    }
#else
    ESP_LOGI(TAG, "DHT22 climate sampling disabled");
#endif

    /*
     * RFID-RC522 리더기를 초기화합니다.
     * 정상 연결되면 별도 task에서 계속 카드/폰을 감지합니다.
     */
    if (APP_RFID_RC522_ENABLED) {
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
    } else {
        ESP_LOGW(TAG, "RFID-RC522 is disabled by APP_RFID_RC522_ENABLED");
    }

    /* 마지막으로 사용자가 직접 명령을 입력할 수 있는 콘솔 task를 켭니다. */
    create_monitored_task(console_commands_task, "console_task", APP_CONSOLE_TASK_STACK, 4, SYSTEM_TASK_CONSOLE);
}

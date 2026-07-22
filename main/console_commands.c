#include "console_commands.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "battery_monitor.h"
#include "card_profiles.h"
#include "dht22_sensor.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "passage_monitor.h"
#include "passage_stats.h"
#include "rfid_rc522.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"
#include "system_health.h"

static const char *TAG = "console";

static void handle_payload(const char *args);

static bool parse_action(const char *text, schedule_action_t *out_action)
{
    /* 사람이 입력한 open/close 글자를 코드가 쓰는 enum 값으로 바꿉니다. */
    if (strcmp(text, "open") == 0) {
        *out_action = SCHEDULE_ACTION_OPEN;
        return true;
    }
    if (strcmp(text, "close") == 0) {
        *out_action = SCHEDULE_ACTION_CLOSE;
        return true;
    }
    return false;
}

static void print_help(void)
{
    /* door>에서 help를 입력하면 보여주는 명령어 목록입니다. */
    printf("\n");
    printf("Commands:\n");
    printf("  help                         Show this help\n");
    printf("  time                         Read current time from DS3231\n");
    printf("  setrtc YYYY-MM-DD HH:MM:SS   Set DS3231 time\n");
    printf("  at HH:MM open                Run servo open every day at HH:MM\n");
    printf("  at HH:MM close               Run servo close every day at HH:MM\n");
    printf("  schedule                     Show current schedule mode\n");
    printf("  off                          Disable all schedules\n");
    printf("  open                         Move servo to open angle now\n");
    printf("  close                        Move servo to closed angle now\n");
    printf("  angle DEG                    Move servo to 0-180 degrees\n");
    printf("  rfid                         Read RC522 status and try one card/phone read\n");
    printf("  passage                      Show TCRT sensor levels and passage counts\n");
    printf("  stats                        Show boot/hourly passage stats\n");
    printf("  battery                      Read battery voltage from ADC divider\n");
    printf("  dht                          Read DHT11 temperature/humidity now\n");
    printf("  health                       Show heap and task stack margins\n");
    printf("  payload WBEE|title|mode|start|end|repeat|phone_HH:MM\n");
    printf("\n");
    printf("Payload examples for the 5 default phone cards:\n");
    printf("  payload WBEE|ON|open_now|||0|\n");
    printf("  payload WBEE|OFF|close_now|||0|\n");
    printf("  payload WBEE|OPEN|open_at|09:00||0|08:40\n");
    printf("  payload WBEE|WINDOW|window|09:00|14:00|1|08:40\n");
    printf("  payload WBEE|ALT|alternate_24h|close_first||1|\n");
    printf("  payload WBEE|LOCK|lock_days|3||0|\n");
    printf("\n");
}

static void handle_time(void)
{
    /* RTC에서 현재 시간을 읽어 화면에 보여줍니다. */
    rtc_datetime_t now;
    esp_err_t err = rtc_ds3231_get_time(&now);
    if (err != ESP_OK) {
        printf("RTC read failed: %s\n", esp_err_to_name(err));
        return;
    }

    char text[32];
    rtc_datetime_to_string(&now, text, sizeof(text));
    printf("RTC time: %s\n", text);
}

static void handle_setrtc(const char *args)
{
    /* 사용자가 입력한 YYYY-MM-DD HH:MM:SS 문자열을 숫자로 나눕니다. */
    rtc_datetime_t time;
    int parsed = sscanf(
        args,
        "%d-%d-%d %d:%d:%d",
        &time.year,
        &time.month,
        &time.day,
        &time.hour,
        &time.minute,
        &time.second
    );

    if (parsed != 6 || !rtc_datetime_is_valid(&time)) {
        printf("Invalid format. Example: setrtc 2026-06-22 18:30:00\n");
        return;
    }

    esp_err_t err = rtc_ds3231_set_time(&time);
    if (err != ESP_OK) {
        printf("RTC set failed: %s\n", esp_err_to_name(err));
        return;
    }

    printf("RTC updated.\n");
    handle_time();
}

static void handle_at(const char *args)
{
    /* 예전 테스트용 명령입니다. 예: at 07:30 open */
    int hour = 0;
    int minute = 0;
    char action_text[16] = {0};
    int parsed = sscanf(args, "%d:%d %15s", &hour, &minute, action_text);
    if (parsed != 3) {
        printf("Invalid format. Example: at 07:30 open\n");
        return;
    }

    schedule_action_t action;
    if (!parse_action(action_text, &action)) {
        printf("Action must be 'open' or 'close'.\n");
        return;
    }

    esp_err_t err = schedule_set_daily(hour, minute, action);
    if (err != ESP_OK) {
        printf("Schedule set failed: %s\n", esp_err_to_name(err));
        return;
    }

    printf("Daily schedule set: %02d:%02d %s\n", hour, minute, schedule_action_name(action));
}

static void handle_schedule(void)
{
    /* 현재 스케줄 엔진 상태를 복사해서 사람이 읽기 좋게 출력합니다. */
    schedule_status_t status = {0};
    schedule_get_status(&status);

    printf("Schedule mode: %s\n", schedule_mode_name(status.mode));

    if (status.mode == SCHEDULE_MODE_DISABLED) {
        printf("Schedule detail: disabled\n");
        return;
    }

    if (status.mode == SCHEDULE_MODE_DAILY_EVENTS) {
        bool printed = false;
        for (size_t i = 0; i < 2; i++) {
            daily_schedule_t *schedule = &status.daily[i];
            if (!schedule->enabled) {
                continue;
            }
            printf(
                "Daily event[%u]: %02d:%02d %s\n",
                (unsigned)i,
                schedule->hour,
                schedule->minute,
                schedule_action_name(schedule->action)
            );
            printed = true;
        }
        if (!printed) {
            printf("Daily event: empty\n");
        }
        return;
    }

    if (status.mode == SCHEDULE_MODE_ALTERNATE_24H) {
        char next_text[32];
        rtc_datetime_to_string(&status.alternate_next_at, next_text, sizeof(next_text));
        printf(
            "Alternate 24h: first=%s repeat=%s phase=%d next=%s\n",
            status.alternate_close_first ? "close" : "open",
            status.repeat ? "true" : "false",
            status.alternate_phase,
            next_text
        );
        return;
    }

    if (status.mode == SCHEDULE_MODE_LOCK_UNTIL) {
        char unlock_text[32];
        rtc_datetime_to_string(&status.unlock_at, unlock_text, sizeof(unlock_text));
        printf("Lock until: %s\n", unlock_text);
        return;
    }
}

static void handle_angle(const char *args)
{
    /* angle 뒤에 온 숫자만큼 서보를 움직입니다. */
    int degree = atoi(args);
    esp_err_t err = servo_sg90_set_angle(degree);
    if (err != ESP_OK) {
        printf("Servo angle failed: %s\n", esp_err_to_name(err));
        return;
    }
    printf("Servo moved to %d degrees.\n", degree);
}

static void handle_rfid(void)
{
    if (!APP_RFID_RC522_ENABLED) {
        printf("RFID-RC522 is disabled by APP_RFID_RC522_ENABLED.\n");
        printf("For battery testing this is intentional. Set it to 1 in app_config.h to test NFC again.\n");
        return;
    }

    /* RC522가 SPI로 정상 응답하는지 version register로 확인합니다. */
    uint8_t version = 0;
    esp_err_t err = rfid_rc522_get_version(&version);
    if (err != ESP_OK) {
        printf("RFID version read failed: %s\n", esp_err_to_name(err));
        return;
    }

    printf("RC522 version register=0x%02X\n", version);
    if (version == 0x00 || version == 0xFF) {
        printf("RC522 does not look healthy. Check 3V3, GND, SCK, MISO, MOSI, SDA/SS, RST wiring.\n");
    }

    /* 지금 리더기 위에 카드나 폰이 있는지 한 번 읽습니다. */
    rfid_uid_t uid = {0};
    err = rfid_rc522_poll(&uid);
    if (err != ESP_OK) {
        printf("No RFID/NFC card read now: %s\n", esp_err_to_name(err));
        printf("Put the card or phone on the reader and run 'rfid' again.\n");
        return;
    }

    char uid_text[RFID_UID_MAX_LEN * 3] = {0};
    rfid_uid_to_string(&uid, uid_text, sizeof(uid_text));
    printf("RFID/NFC UID: %s\n", uid_text);

    /* UID보다 먼저 모바일 HCE payload 읽기를 시도합니다. */
    char payload_text[NFC_PAYLOAD_MAX_LEN] = {0};
    esp_err_t hce_result = rfid_rc522_read_hce_payload(payload_text, sizeof(payload_text));
    if (hce_result == ESP_OK) {
        printf("HCE payload raw: %s\n", payload_text);
        handle_payload(payload_text);
        return;
    }
    printf("HCE payload read failed or not HCE: %s\n", esp_err_to_name(hce_result));

    const card_profile_t *profile = card_profiles_find_by_uid(&uid);
    if (profile == NULL) {
        printf("No fixed card profile for UID %s. No servo or schedule action was applied.\n", uid_text);
        return;
    }

    err = card_profiles_apply(profile);
    printf(
        "Fixed card profile applied: title=\"%s\" mode=%s result=%s\n",
        profile->title,
        card_mode_name(profile->mode),
        esp_err_to_name(err)
    );
}

static void handle_passage(void)
{
    passage_monitor_status_t status = {0};
    passage_monitor_get_status(&status);

    printf("Passage sensors:\n");
    printf(
        "  entrance sensor 1 GPIO%d: %d\n",
        APP_ENTRANCE_SENSOR_1_GPIO,
        status.entrance_sensor_1_level
    );
    printf(
        "  entrance sensor 2 GPIO%d: %d\n",
        APP_ENTRANCE_SENSOR_2_GPIO,
        status.entrance_sensor_2_level
    );
    printf(
        "  exit sensor 1 GPIO%d: %d\n",
        APP_EXIT_SENSOR_1_GPIO,
        status.exit_sensor_1_level
    );
    printf(
        "  exit sensor 2 GPIO%d: %d\n",
        APP_EXIT_SENSOR_2_GPIO,
        status.exit_sensor_2_level
    );
    printf("Last passage: %s\n", passage_event_name(status.last_event));
    printf("Counts:\n");
    printf("  entrance in : %u\n", (unsigned)status.entrance_in_count);
    printf("  entrance out: %u\n", (unsigned)status.entrance_out_count);
    printf("  exit in     : %u\n", (unsigned)status.exit_in_count);
    printf("  exit out    : %u\n", (unsigned)status.exit_out_count);
    printf("Note: passage detection only counts movement. It does not move the servo.\n");
}

static void print_stats_counts(const char *label, const passage_stats_counts_t *counts)
{
    printf(
        "%s entrance_in=%u entrance_out=%u exit_in=%u exit_out=%u\n",
        label,
        (unsigned)counts->entrance_in,
        (unsigned)counts->entrance_out,
        (unsigned)counts->exit_in,
        (unsigned)counts->exit_out
    );
}

static void handle_stats(void)
{
    passage_stats_snapshot_t snapshot = {0};
    passage_stats_get_snapshot(&snapshot);

    printf("Passage stats:\n");
    printf("  hourly active: %s\n", snapshot.hourly_active ? "true" : "false");
    print_stats_counts("  boot total:", &snapshot.boot_counts);
    printf("  buckets: %u\n", (unsigned)snapshot.bucket_count);

    for (size_t i = 0; i < snapshot.bucket_count; i++) {
        const passage_stats_bucket_t *bucket = &snapshot.buckets[i];
        if (!bucket->valid) {
            continue;
        }

        char start_text[32] = {0};
        char end_text[32] = {0};
        rtc_datetime_to_string(&bucket->start, start_text, sizeof(start_text));
        rtc_datetime_to_string(&bucket->end, end_text, sizeof(end_text));

        printf(
            "  bucket[%u] %s -> %s closed=%s sent=%s entrance_in=%u entrance_out=%u exit_in=%u exit_out=%u\n",
            (unsigned)i,
            start_text,
            end_text,
            bucket->closed ? "true" : "false",
            bucket->sent_complete ? "true" : "false",
            (unsigned)bucket->counts.entrance_in,
            (unsigned)bucket->counts.entrance_out,
            (unsigned)bucket->counts.exit_in,
            (unsigned)bucket->counts.exit_out
        );
    }

    if (!snapshot.hourly_active) {
        printf("  note: hourly buckets start after the first phone time sync.\n");
    }
}

static void handle_payload(const char *args)
{
    /* 모바일 HCE가 보낼 payload를 콘솔에서 직접 테스트하는 명령입니다. */
    nfc_payload_t payload = {0};
    esp_err_t err = nfc_payload_parse(args, &payload);
    if (err != ESP_OK) {
        printf("Payload parse failed: %s\n", esp_err_to_name(err));
        printf("Example: payload WBEE|WINDOW|window|09:00|14:00|1|08:40\n");
        return;
    }

    printf(
        "Payload parsed: title=\"%s\" mode=%s start=%02d:%02d end=%02d:%02d repeat=%s phone=%02d:%02d days=%d close_first=%s\n",
        payload.title,
        nfc_payload_mode_name(payload.mode),
        payload.start_hour,
        payload.start_minute,
        payload.end_hour,
        payload.end_minute,
        payload.repeat ? "true" : "false",
        payload.phone_hour,
        payload.phone_minute,
        payload.days,
        payload.close_first ? "true" : "false"
    );

    err = nfc_payload_apply(&payload);
    if (err != ESP_OK) {
        printf("Payload apply failed: %s\n", esp_err_to_name(err));
        return;
    }
    printf("Payload applied.\n");
}

static void handle_dht(void)
{
    dht22_reading_t reading = {0};
    esp_err_t err = dht22_sensor_read(&reading);
    if (err != ESP_OK) {
        printf("DHT11 read failed: %s\n", esp_err_to_name(err));
        return;
    }

    printf("DHT11: %.1f C, %.1f %%RH\n", reading.temperature_c, reading.humidity_percent);
}

static void dispatch_command(char *line)
{
    /* 앞쪽 공백은 무시합니다. */
    while (isspace((unsigned char)*line)) {
        line++;
    }
    if (*line == '\0') {
        return;
    }

    if (strcmp(line, "help") == 0) {
        print_help();
    } else if (strcmp(line, "time") == 0) {
        handle_time();
    } else if (strncmp(line, "setrtc ", 7) == 0) {
        handle_setrtc(line + 7);
    } else if (strncmp(line, "at ", 3) == 0) {
        handle_at(line + 3);
    } else if (strcmp(line, "schedule") == 0) {
        handle_schedule();
    } else if (strcmp(line, "off") == 0) {
        schedule_disable();
        printf("All schedules disabled.\n");
    } else if (strcmp(line, "open") == 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_open());
        printf("Servo open command sent.\n");
    } else if (strcmp(line, "close") == 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_close());
        printf("Servo close command sent.\n");
    } else if (strncmp(line, "angle ", 6) == 0) {
        handle_angle(line + 6);
    } else if (strcmp(line, "rfid") == 0) {
        handle_rfid();
    } else if (strcmp(line, "passage") == 0) {
        handle_passage();
    } else if (strcmp(line, "stats") == 0) {
        handle_stats();
    } else if (strcmp(line, "battery") == 0) {
        battery_monitor_print();
    } else if (strcmp(line, "dht") == 0) {
        handle_dht();
    } else if (strcmp(line, "health") == 0) {
        system_health_print();
    } else if (strncmp(line, "payload ", 8) == 0) {
        handle_payload(line + 8);
    } else {
        printf("Unknown command: %s\n", line);
        printf("Type 'help' to see available commands.\n");
    }
}

static esp_err_t console_uart_init(void)
{
    /*
     * ESP-IDF의 기본 stdin이 닫혀 있는 경우가 있어서 UART0을 직접 읽습니다.
     * UART0은 USB 시리얼 모니터의 door> 입력과 연결됩니다.
     */
    esp_err_t err = uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0);
    if (err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    return err;
}

static void console_write(const char *text)
{
    /* UART0으로 글자를 직접 출력합니다. */
    if (text == NULL) {
        return;
    }
    uart_write_bytes(UART_NUM_0, text, strlen(text));
}

static esp_err_t read_uart_line(char *line, size_t line_len)
{
    /* 사용자가 엔터를 칠 때까지 한 글자씩 읽습니다. */
    if (line == NULL || line_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t used = 0;
    while (true) {
        uint8_t ch = 0;
        int read_len = uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY);
        if (read_len <= 0) {
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            if (used == 0) {
                continue;
            }
            line[used] = '\0';
            console_write("\r\n");
            return ESP_OK;
        }

        if (ch == '\b' || ch == 0x7F) {
            if (used > 0) {
                used--;
                console_write("\b \b");
            }
            continue;
        }

        if (used < line_len - 1) {
            line[used++] = (char)ch;
            uart_write_bytes(UART_NUM_0, (const char *)&ch, 1);
        }
    }
}

void console_commands_task(void *arg)
{
    /* task 인자는 사용하지 않습니다. */
    (void)arg;

    /* printf가 버퍼에 갇히지 않고 바로 보이게 합니다. */
    setvbuf(stdout, NULL, _IONBF, 0);

    esp_err_t uart_result = console_uart_init();
    if (uart_result != ESP_OK) {
        ESP_LOGE(TAG, "UART console init failed: %s", esp_err_to_name(uart_result));
        vTaskDelete(NULL);
    }

    print_help();

    char line[96];
    while (true) {
        printf("door> ");
        fflush(stdout);

        esp_err_t read_result = read_uart_line(line, sizeof(line));
        if (read_result != ESP_OK) {
            ESP_LOGW(TAG, "UART read failed: %s", esp_err_to_name(read_result));
            continue;
        }

        dispatch_command(line);
    }
}

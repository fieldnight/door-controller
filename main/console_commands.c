#include "console_commands.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "card_profiles.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nfc_payload.h"
#include "rfid_rc522.h"
#include "rtc_ds3231.h"
#include "schedule.h"
#include "servo_sg90.h"

static const char *TAG = "console";

/* handle_rfid() 안에서도 payload 처리를 호출하므로 먼저 함수 원형을 알려줍니다. */
static void handle_payload(const char *args);

static bool parse_action(const char *text, schedule_action_t *out_action)
{
    /* 사용자가 open이라고 입력하면 스케줄 동작을 OPEN으로 바꿉니다. */
    if (strcmp(text, "open") == 0) {
        *out_action = SCHEDULE_ACTION_OPEN;
        return true;
    }
    /* 사용자가 close라고 입력하면 스케줄 동작을 CLOSE로 바꿉니다. */
    if (strcmp(text, "close") == 0) {
        *out_action = SCHEDULE_ACTION_CLOSE;
        return true;
    }
    /* open/close 둘 다 아니면 잘못된 입력입니다. */
    return false;
}

static void print_help(void)
{
    /* 사용자가 help를 입력했을 때 보여줄 명령어 목록입니다. */
    printf("\n");
    printf("Commands:\n");
    printf("  help                         Show this help\n");
    printf("  time                         Read current time from DS3231\n");
    printf("  setrtc YYYY-MM-DD HH:MM:SS   Set DS3231 time\n");
    printf("  at HH:MM open                Run servo open every day at HH:MM\n");
    printf("  at HH:MM close               Run servo close every day at HH:MM\n");
    printf("  schedule                     Show current daily schedule\n");
    printf("  off                          Disable daily schedule\n");
    printf("  open                         Move servo to open angle\n");
    printf("  close                        Move servo to closed angle\n");
    printf("  angle DEG                    Move servo to 0-180 degrees\n");
    printf("  rfid                         Read RC522 status and try one card read\n");
    printf("  payload WBEE|title|mode|start|end\n");
    printf("\n");
}

static void handle_time(void)
{
    /* RTC에서 읽어온 현재 시간을 담을 변수입니다. */
    rtc_datetime_t now;
    /* DS3231에서 현재 시간을 읽습니다. */
    esp_err_t err = rtc_ds3231_get_time(&now);
    /* 읽기 실패 시 에러 이름을 출력합니다. */
    if (err != ESP_OK) {
        printf("RTC read failed: %s\n", esp_err_to_name(err));
        return;
    }

    /* 읽은 시간을 문자열로 바꿔 출력합니다. */
    char text[32];
    rtc_datetime_to_string(&now, text, sizeof(text));
    printf("RTC time: %s\n", text);
}

static void handle_setrtc(const char *args)
{
    /* 사용자가 입력한 시간을 구조체에 담습니다. */
    rtc_datetime_t time;
    /* "2026-06-20 21:57:00" 형태를 년/월/일/시/분/초로 나눠 읽습니다. */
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
    /* 6개 숫자가 모두 안 읽혔거나 값 범위가 이상하면 실패 처리합니다. */
    if (parsed != 6 || !rtc_datetime_is_valid(&time)) {
        printf("Invalid format. Example: setrtc 2026-06-20 18:30:00\n");
        return;
    }

    /* 검증한 시간을 DS3231 RTC에 씁니다. */
    esp_err_t err = rtc_ds3231_set_time(&time);
    if (err != ESP_OK) {
        printf("RTC set failed: %s\n", esp_err_to_name(err));
        return;
    }

    /* 설정 성공을 알려주고, 바로 다시 읽어서 확인합니다. */
    printf("RTC updated.\n");
    handle_time();
}

static void handle_at(const char *args)
{
    /* at 명령에서 시/분과 open/close 문자열을 받을 변수입니다. */
    int hour = 0;
    int minute = 0;
    char action_text[16] = {0};
    /* "21:59 open" 형태를 시, 분, 동작 문자열로 나눠 읽습니다. */
    int parsed = sscanf(args, "%d:%d %15s", &hour, &minute, action_text);
    if (parsed != 3) {
        printf("Invalid format. Example: at 07:30 open\n");
        return;
    }

    /* open/close 문자열을 내부 enum 값으로 바꿉니다. */
    schedule_action_t action;
    if (!parse_action(action_text, &action)) {
        printf("Action must be 'open' or 'close'.\n");
        return;
    }

    /* 하루 1회 스케줄을 저장합니다. */
    esp_err_t err = schedule_set_daily(hour, minute, action);
    if (err != ESP_OK) {
        printf("Schedule set failed: %s\n", esp_err_to_name(err));
        return;
    }

    /* 저장된 스케줄을 사용자에게 다시 보여줍니다. */
    printf("Daily schedule set: %02d:%02d %s\n", hour, minute, schedule_action_name(action));
}

static void handle_schedule(void)
{
    /* 현재 스케줄 값을 최대 2개까지 가져옵니다. cycle이면 open/close 2개가 들어 있습니다. */
    daily_schedule_t schedules[2] = {0};
    size_t count = schedule_get_all(schedules, sizeof(schedules) / sizeof(schedules[0]));
    bool printed = false;

    for (size_t i = 0; i < count; i++) {
        daily_schedule_t *schedule = &schedules[i];
        if (!schedule->enabled) {
            continue;
        }
        printf(
            "Daily schedule[%u]: %02d:%02d %s\n",
            (unsigned)i,
            schedule->hour,
            schedule->minute,
            schedule_action_name(schedule->action)
        );
        printed = true;
    }

    /* 스케줄이 하나도 켜져 있지 않으면 disabled라고 출력합니다. */
    if (!printed) {
        printf("Daily schedule: disabled\n");
    }
}

static void handle_angle(const char *args)
{
    /* angle 뒤에 온 숫자 문자열을 정수로 바꿉니다. */
    int degree = atoi(args);
    /* 해당 각도로 서보를 움직입니다. */
    esp_err_t err = servo_sg90_set_angle(degree);
    if (err != ESP_OK) {
        printf("Servo angle failed: %s\n", esp_err_to_name(err));
        return;
    }
    /* 명령이 성공했음을 출력합니다. */
    printf("Servo moved to %d degrees.\n", degree);
}

static void handle_rfid(void)
{
    /* RC522 version register를 읽어서 모듈이 SPI로 응답하는지 확인합니다. */
    uint8_t version = 0;
    esp_err_t err = rfid_rc522_get_version(&version);
    if (err != ESP_OK) {
        printf("RFID version read failed: %s\n", esp_err_to_name(err));
        return;
    }

    /* 0x91 또는 0x92면 흔히 정상 RC522로 봅니다. 0x00은 배선/전원 문제일 가능성이 큽니다. */
    printf("RC522 version register=0x%02X\n", version);
    if (version == 0x00 || version == 0xFF) {
        printf("RC522 does not look healthy. Check 3V3, GND, SCK, MISO, MOSI, SDA/SS, RST wiring.\n");
    }

    /* 카드가 지금 리더기 위에 있는지 한 번 읽어봅니다. */
    rfid_uid_t uid = {0};
    err = rfid_rc522_poll(&uid);
    if (err != ESP_OK) {
        printf("No RFID/NFC card read now: %s\n", esp_err_to_name(err));
        printf("Put the card on the reader and run 'rfid' again.\n");
        return;
    }

    /* 카드 UID를 보기 좋게 문자열로 바꿔 출력합니다. */
    char uid_text[RFID_UID_MAX_LEN * 3] = {0};
    rfid_uid_to_string(&uid, uid_text, sizeof(uid_text));
    printf("RFID/NFC card UID: %s\n", uid_text);

    /* 모바일 HCE payload도 한 번 읽어봅니다. 실패해도 일반 UID 카드는 계속 처리합니다. */
    char payload_text[NFC_PAYLOAD_MAX_LEN] = {0};
    esp_err_t hce_result = rfid_rc522_read_hce_payload(payload_text, sizeof(payload_text));
    if (hce_result == ESP_OK) {
        printf("HCE payload raw: %s\n", payload_text);
        handle_payload(payload_text);
        return;
    }
    printf("HCE payload read failed or not HCE: %s\n", esp_err_to_name(hce_result));

    /* UID가 등록된 고정 카드라면 어떤 설정인지 보여주고 바로 적용합니다. */
    const card_profile_t *profile = card_profiles_find_by_uid(&uid);
    if (profile == NULL) {
        printf("Card profile: not registered yet. Add this UID to card_profiles.c\n");
        return;
    }

    printf(
        "Card profile: title=\"%s\" mode=%s start=%02d:%02d end=%02d:%02d\n",
        profile->title,
        card_mode_name(profile->mode),
        profile->start_hour,
        profile->start_minute,
        profile->end_hour,
        profile->end_minute
    );

    err = card_profiles_apply(profile);
    if (err != ESP_OK) {
        printf("Card profile apply failed: %s\n", esp_err_to_name(err));
        return;
    }
    printf("Card profile applied to schedule.\n");
}

static void handle_payload(const char *args)
{
    /* 모바일 HCE가 보내야 할 문자열 payload를 터미널에서 직접 테스트하는 명령입니다. */
    nfc_payload_t payload = {0};
    esp_err_t err = nfc_payload_parse(args, &payload);
    if (err != ESP_OK) {
        printf("Payload parse failed: %s\n", esp_err_to_name(err));
        printf("Example: payload WBEE|벌통1|cycle|07:00|18:00\n");
        return;
    }

    /* 파싱된 payload 내용을 먼저 보여줍니다. */
    printf(
        "Payload parsed: title=\"%s\" mode=%s start=%02d:%02d end=%02d:%02d\n",
        payload.title,
        nfc_payload_mode_name(payload.mode),
        payload.start_hour,
        payload.start_minute,
        payload.end_hour,
        payload.end_minute
    );

    /* payload를 실제 스케줄에 적용합니다. */
    err = nfc_payload_apply(&payload);
    if (err != ESP_OK) {
        printf("Payload apply failed: %s\n", esp_err_to_name(err));
        return;
    }
    printf("Payload applied to schedule.\n");
}

static void dispatch_command(char *line)
{
    /* 명령 앞쪽 공백은 무시합니다. */
    while (isspace((unsigned char)*line)) {
        line++;
    }
    /* 빈 줄이면 아무것도 하지 않습니다. */
    if (*line == '\0') {
        return;
    }

    /* 아래 if/else 체인은 사용자가 입력한 명령어를 실제 함수로 연결합니다. */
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
        /* off 명령은 예약 스케줄을 끕니다. */
        schedule_disable();
        printf("Daily schedule disabled.\n");
    } else if (strcmp(line, "open") == 0) {
        /* open 명령은 서보를 열림 각도로 보냅니다. */
        ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_open());
        printf("Servo open command sent.\n");
    } else if (strcmp(line, "close") == 0) {
        /* close 명령은 서보를 닫힘 각도로 보냅니다. */
        ESP_ERROR_CHECK_WITHOUT_ABORT(servo_sg90_close());
        printf("Servo close command sent.\n");
    } else if (strncmp(line, "angle ", 6) == 0) {
        handle_angle(line + 6);
    } else if (strcmp(line, "rfid") == 0) {
        /* rfid 명령은 RC522 상태와 카드 1회 읽기를 확인합니다. */
        handle_rfid();
    } else if (strncmp(line, "payload ", 8) == 0) {
        /* payload 명령은 모바일 HCE payload 파서를 터미널에서 테스트합니다. */
        handle_payload(line + 8);
    } else {
        printf("Unknown command: %s\n", line);
        printf("Type 'help' to see available commands.\n");
    }
}

static esp_err_t console_uart_init(void)
{
    /*
     * VSCode 직렬 모니터는 UART0로 글자를 보냅니다.
     * stdin/fgets 방식은 환경에 따라 닫혀 있을 수 있어서, UART 드라이버로 직접 읽습니다.
     */
    esp_err_t err = uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0);
    /* 이미 UART 드라이버가 설치되어 있으면 정상으로 처리합니다. */
    if (err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    return err;
}

static void console_write(const char *text)
{
    /* 출력할 문자열이 없으면 아무것도 하지 않습니다. */
    if (text == NULL) {
        return;
    }
    /* UART0로 문자열을 직접 보냅니다. 타이핑 에코에도 사용합니다. */
    uart_write_bytes(UART_NUM_0, text, strlen(text));
}

static esp_err_t read_uart_line(char *line, size_t line_len)
{
    /* 입력을 저장할 버퍼가 없으면 에러입니다. */
    if (line == NULL || line_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 지금까지 읽은 글자 수입니다. */
    size_t used = 0;
    /* 엔터가 들어올 때까지 한 글자씩 계속 읽습니다. */
    while (true) {
        /* UART에서 읽은 글자 1개를 저장할 변수입니다. */
        uint8_t ch = 0;
        /* UART0에서 1바이트를 기다렸다가 읽습니다. portMAX_DELAY라서 들어올 때까지 기다립니다. */
        int read_len = uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY);
        /* 읽은 글자가 없으면 다시 기다립니다. */
        if (read_len <= 0) {
            continue;
        }

        /* 엔터가 들어오면 한 줄 입력이 끝난 것입니다. */
        if (ch == '\r' || ch == '\n') {
            /* 빈 줄 엔터는 무시합니다. */
            if (used == 0) {
                continue;
            }
            /* C 문자열 끝에는 반드시 '\0'을 넣어야 합니다. */
            line[used] = '\0';
            /* 화면 줄바꿈을 위해 CRLF를 보냅니다. */
            console_write("\r\n");
            return ESP_OK;
        }

        /* 백스페이스 처리입니다. 오타를 지우면 버퍼에서도 한 글자를 줄입니다. */
        if (ch == '\b' || ch == 0x7F) {
            if (used > 0) {
                used--;
                console_write("\b \b");
            }
            continue;
        }

        /* 버퍼가 꽉 차지 않았다면 글자를 저장합니다. */
        if (used < line_len - 1) {
            line[used++] = (char)ch;
            /* 사용자가 타이핑 중인 글자가 보이도록 같은 글자를 다시 UART로 출력합니다. */
            uart_write_bytes(UART_NUM_0, (const char *)&ch, 1);
        }
    }
}

void console_commands_task(void *arg)
{
    /* FreeRTOS 태스크 인자는 여기서 사용하지 않습니다. */
    (void)arg;

    /* printf 출력이 버퍼에 쌓이지 않고 바로 보이게 합니다. */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* UART 콘솔을 초기화합니다. */
    esp_err_t uart_result = console_uart_init();
    if (uart_result != ESP_OK) {
        ESP_LOGE(TAG, "UART console init failed: %s", esp_err_to_name(uart_result));
        /* 콘솔 초기화 실패 시 이 태스크만 종료합니다. */
        vTaskDelete(NULL);
    }

    /* 부팅하자마자 사용 가능한 명령어 목록을 보여줍니다. */
    print_help();
    /* 사용자가 입력한 한 줄 명령을 저장할 버퍼입니다. */
    char line[96];

    /* 전원이 켜져 있는 동안 계속 명령을 받습니다. */
    while (true) {
        /* 입력 대기 프롬프트입니다. */
        printf("door> ");
        fflush(stdout);

        /* UART에서 한 줄을 읽습니다. */
        esp_err_t read_result = read_uart_line(line, sizeof(line));
        if (read_result != ESP_OK) {
            ESP_LOGW(TAG, "UART read failed: %s", esp_err_to_name(read_result));
            continue;
        }

        /* 읽은 명령을 실제 기능으로 실행합니다. */
        dispatch_command(line);
    }
}

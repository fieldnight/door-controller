#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* RC522에서 읽을 수 있는 UID의 최대 길이입니다. 지금 코드는 기본 4바이트 UID를 우선 지원합니다. */
#define RFID_UID_MAX_LEN 10

/* RFID/NFC 카드나 폰에서 읽은 UID를 담는 구조체입니다. */
typedef struct {
    /* UID 실제 바이트 값입니다. 예: A1:B2:C3:D4 */
    uint8_t bytes[RFID_UID_MAX_LEN];
    /* UID가 몇 바이트인지 저장합니다. */
    size_t length;
} rfid_uid_t;

/* RC522 SPI/GPIO를 초기화하고 리더기를 켭니다. */
esp_err_t rfid_rc522_init(void);

/* RC522 version register를 읽습니다. 정상 모듈은 보통 0x91 또는 0x92가 나옵니다. */
esp_err_t rfid_rc522_get_version(uint8_t *out_version);

/* 카드/폰이 리더기 앞에 있는지 한 번 확인하고, 있으면 UID를 읽습니다. */
esp_err_t rfid_rc522_poll(rfid_uid_t *out_uid);

/* Android HCE 폰에 SELECT AID APDU를 보내고, 폰이 응답한 payload 문자열을 읽습니다. */
esp_err_t rfid_rc522_read_hce_payload(char *buffer, size_t buffer_len);
esp_err_t rfid_rc522_read_hce_phone_time(char *buffer, size_t buffer_len);

/*
 * Android HCE 폰에 ESP32 처리 결과를 다시 보냅니다.
 * 예: OK|window|scheduled 또는 ERR|rtc_missing
 */
esp_err_t rfid_rc522_send_hce_result(const char *result_text);
esp_err_t rfid_rc522_send_hce_stats(const char *stats_text);

/* UID 바이트 배열을 "AA:BB:CC:DD" 같은 사람이 읽기 쉬운 문자열로 바꿉니다. */
void rfid_uid_to_string(const rfid_uid_t *uid, char *buffer, size_t buffer_len);

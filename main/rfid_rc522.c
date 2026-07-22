#include "rfid_rc522.h"

#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 아래 RC522_REG_* 값들은 RC522 칩 내부 레지스터 주소입니다. */
/* 레지스터는 RC522 내부의 작은 설정/상태 저장칸이라고 생각하면 됩니다. */
#define RC522_REG_COMMAND       0x01
#define RC522_REG_COM_IRQ       0x04
#define RC522_REG_DIV_IRQ       0x05
#define RC522_REG_ERROR         0x06
#define RC522_REG_STATUS2       0x08
#define RC522_REG_FIFO_DATA     0x09
#define RC522_REG_FIFO_LEVEL    0x0A
#define RC522_REG_CONTROL       0x0C
#define RC522_REG_BIT_FRAMING   0x0D
#define RC522_REG_MODE          0x11
#define RC522_REG_TX_MODE       0x12
#define RC522_REG_RX_MODE       0x13
#define RC522_REG_TX_CONTROL    0x14
#define RC522_REG_TX_ASK        0x15
#define RC522_REG_CRC_RESULT_H  0x21
#define RC522_REG_CRC_RESULT_L  0x22
#define RC522_REG_T_MODE        0x2A
#define RC522_REG_T_PRESCALER   0x2B
#define RC522_REG_T_RELOAD_H    0x2C
#define RC522_REG_T_RELOAD_L    0x2D
#define RC522_REG_VERSION       0x37

/* 아래 RC522_CMD_* 값들은 RC522에 내리는 명령 코드입니다. */
#define RC522_CMD_IDLE          0x00
#define RC522_CMD_CALC_CRC      0x03
#define RC522_CMD_TRANSCEIVE    0x0C
#define RC522_CMD_SOFT_RESET    0x0F

/* PICC는 카드 쪽을 뜻합니다. REQA는 "근처에 카드 있니?"라고 묻는 명령입니다. */
#define PICC_CMD_REQA           0x26
/* ANTICOLL은 카드 UID를 읽기 위한 충돌 방지 명령입니다. */
#define PICC_CMD_ANTICOLL_CL1   0x93
/* RATS는 ISO14443-4 통신을 시작하기 위한 명령입니다. Android HCE/APDU로 가려면 이 단계가 필요합니다. */
#define PICC_CMD_RATS           0xE0

/* Android HCE 서비스가 등록해야 하는 AID입니다. mobile 문서와 반드시 같아야 합니다. */
static const uint8_t WBEE_HCE_AID[] = {0xF0, 0x57, 0x42, 0x45, 0x45};

/* ESP32가 폰으로 처리 결과를 되돌려줄 때 쓰는 임시 전용 APDU INS 값입니다. */
#define WBEE_APDU_CLA           0x80
#define WBEE_APDU_INS_RESULT    0x52
#define WBEE_APDU_INS_STATS     0x53
#define WBEE_APDU_INS_TIME      0x54
#define WBEE_RESULT_MAX_LEN     96
#define WBEE_STATS_MAX_LEN      96
#define WBEE_TIME_MAX_LEN       16
#define WBEE_STATS_FRAGMENT_TEXT_MAX 56
#define WBEE_STATS_FRAGMENT_DATA_MAX 45
#define WBEE_STATS_FRAGMENT_RETRY_COUNT 2

/*
 * REQA 폴링은 카드가 없을 때도 계속 반복되므로 짧게 끝낸다. 반면 Android
 * HCE는 앱 프로세스가 APDU를 처리할 시간이 필요하므로 ISO-DEP 교환에만
 * 약 55 ms를 허용한다. (현재 prescaler 설정 기준)
 */
#define RC522_TIMER_RELOAD_POLL 30
#define RC522_TIMER_RELOAD_HCE  240
#define RC522_POLL_WAIT_US      20000
#define RC522_HCE_WAIT_US       150000

static const char *TAG = "rfid_rc522";
/* SPI 장치 핸들입니다. RC522와 통신할 때 이 핸들을 계속 사용합니다. */
static spi_device_handle_t s_spi = NULL;
static uint8_t s_next_hce_i_block_pcb = 0x02;
static bool s_hce_exchange_active = false;

static esp_err_t rc522_write_reg(uint8_t reg, uint8_t value);

static esp_err_t rc522_set_response_timeout(uint16_t reload)
{
    ESP_RETURN_ON_ERROR(
        rc522_write_reg(RC522_REG_T_RELOAD_L, (uint8_t)(reload & 0xFF)),
        TAG,
        "timer reload low failed"
    );
    return rc522_write_reg(RC522_REG_T_RELOAD_H, (uint8_t)(reload >> 8));
}

static void rc522_reset_hce_block_sequence(void)
{
    s_next_hce_i_block_pcb = 0x02;
}

static uint8_t rc522_take_next_hce_i_block_pcb(void)
{
    uint8_t pcb = s_next_hce_i_block_pcb;
    s_next_hce_i_block_pcb = (s_next_hce_i_block_pcb == 0x02) ? 0x03 : 0x02;
    return pcb;
}

static esp_err_t rc522_write_reg(uint8_t reg, uint8_t value)
{
    /* RC522 SPI 쓰기 형식: 첫 바이트는 레지스터 주소, 두 번째 바이트는 쓸 값입니다. */
    uint8_t tx[2] = {
        /* RC522는 레지스터 주소를 왼쪽으로 1비트 밀어서 보냅니다. 쓰기라서 최상위 비트는 0입니다. */
        (uint8_t)((reg << 1) & 0x7E),
        value,
    };
    /* SPI 전송 하나를 표현하는 구조체입니다. */
    spi_transaction_t transaction = {
        /* 2바이트 = 16비트 전송입니다. */
        .length = 16,
        .tx_buffer = tx,
    };
    /* 실제 SPI 전송을 수행합니다. */
    return spi_device_transmit(s_spi, &transaction);
}

static esp_err_t rc522_read_reg(uint8_t reg, uint8_t *out_value)
{
    /* RC522 SPI 읽기 형식: 주소 바이트를 보내고 두 번째 바이트에서 값을 받습니다. */
    uint8_t tx[2] = {
        /* 읽기라서 최상위 비트 0x80을 켭니다. */
        (uint8_t)(((reg << 1) & 0x7E) | 0x80),
        /* 두 번째 바이트는 값을 받기 위한 더미 바이트입니다. */
        0x00,
    };
    /* 수신 데이터가 들어올 버퍼입니다. */
    uint8_t rx[2] = {0};
    spi_transaction_t transaction = {
        .length = 16,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    /* SPI로 레지스터 값을 읽습니다. */
    esp_err_t err = spi_device_transmit(s_spi, &transaction);
    /* 성공했고 결과 포인터가 있으면 두 번째 수신 바이트를 저장합니다. */
    if (err == ESP_OK && out_value != NULL) {
        *out_value = rx[1];
    }
    return err;
}

static esp_err_t rc522_set_bits(uint8_t reg, uint8_t mask)
{
    /* 레지스터 값을 읽고, 원하는 비트만 1로 켠 뒤 다시 씁니다. */
    uint8_t value = 0;
    ESP_RETURN_ON_ERROR(rc522_read_reg(reg, &value), TAG, "read reg failed");
    return rc522_write_reg(reg, value | mask);
}

static esp_err_t rc522_clear_bits(uint8_t reg, uint8_t mask)
{
    /* 레지스터 값을 읽고, 원하는 비트만 0으로 끈 뒤 다시 씁니다. */
    uint8_t value = 0;
    ESP_RETURN_ON_ERROR(rc522_read_reg(reg, &value), TAG, "read reg failed");
    return rc522_write_reg(reg, value & (uint8_t)(~mask));
}

static esp_err_t rc522_antenna_on(void)
{
    /* RC522 안테나 출력 상태를 읽습니다. */
    uint8_t value = 0;
    ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_TX_CONTROL, &value), TAG, "read antenna reg failed");
    /* 하위 2비트가 켜져 있어야 안테나가 켜진 상태입니다. */
    if ((value & 0x03) != 0x03) {
        ESP_RETURN_ON_ERROR(rc522_set_bits(RC522_REG_TX_CONTROL, 0x03), TAG, "antenna on failed");
    }
    return ESP_OK;
}

static esp_err_t rc522_reset(void)
{
    /* RC522 칩에 소프트웨어 리셋 명령을 보냅니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_SOFT_RESET), TAG, "soft reset failed");
    /* 리셋 후 칩이 안정될 시간을 잠깐 줍니다. */
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

static esp_err_t rc522_calculate_crc(const uint8_t *data, size_t data_len, uint8_t result[2])
{
    /* RC522를 idle 상태로 둡니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_IDLE), TAG, "idle failed");
    /* CRC 완료 인터럽트 플래그를 지웁니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_DIV_IRQ, 0x04), TAG, "clear crc irq failed");
    /* FIFO 버퍼를 비웁니다. */
    ESP_RETURN_ON_ERROR(rc522_set_bits(RC522_REG_FIFO_LEVEL, 0x80), TAG, "flush fifo failed");

    /* CRC를 계산할 데이터를 RC522 FIFO에 넣습니다. */
    for (size_t i = 0; i < data_len; i++) {
        ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_FIFO_DATA, data[i]), TAG, "write fifo failed");
    }

    /* RC522에게 FIFO 데이터의 CRC를 계산하라고 명령합니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_CALC_CRC), TAG, "calc crc failed");

    /* CRC 계산 완료를 최대 약 100ms 동안 기다립니다. */
    for (int i = 0; i < 100; i++) {
        uint8_t irq = 0;
        ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_DIV_IRQ, &irq), TAG, "read crc irq failed");
        if (irq & 0x04) {
            /* 계산이 끝났으면 결과 레지스터에서 CRC 2바이트를 읽습니다. */
            ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_IDLE), TAG, "idle failed");
            ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_CRC_RESULT_L, &result[0]), TAG, "read crc l failed");
            ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_CRC_RESULT_H, &result[1]), TAG, "read crc h failed");
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    /* 시간이 지나도 CRC가 안 나오면 타임아웃입니다. */
    return ESP_ERR_TIMEOUT;
}

static esp_err_t rc522_transceive(
    const uint8_t *send_data,
    size_t send_len,
    uint8_t valid_bits,
    uint8_t *back_data,
    size_t *back_len,
    uint8_t *back_valid_bits
)
{
    /* 카드와 데이터를 주고받기 전에 RC522를 idle 상태로 둡니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_IDLE), TAG, "idle failed");
    /* 이전 통신 인터럽트 플래그를 모두 지웁니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COM_IRQ, 0x7F), TAG, "clear irq failed");
    /* FIFO 버퍼를 비웁니다. */
    ESP_RETURN_ON_ERROR(rc522_set_bits(RC522_REG_FIFO_LEVEL, 0x80), TAG, "flush fifo failed");
    /* REQA처럼 7비트만 보내야 하는 명령을 위해 valid_bits를 설정합니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_BIT_FRAMING, valid_bits & 0x07), TAG, "set framing failed");

    /* 보낼 데이터를 FIFO에 넣습니다. */
    for (size_t i = 0; i < send_len; i++) {
        ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_FIFO_DATA, send_data[i]), TAG, "write fifo failed");
    }

    /* RC522에게 카드와 송수신을 시작하라고 명령합니다. */
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_COMMAND, RC522_CMD_TRANSCEIVE), TAG, "transceive failed");
    /* StartSend 비트를 켜서 실제 전송을 시작합니다. */
    ESP_RETURN_ON_ERROR(rc522_set_bits(RC522_REG_BIT_FRAMING, 0x80), TAG, "start send failed");

    /* 카드 응답이 올 때까지 잠깐 기다립니다. */
    const int64_t wait_us = s_hce_exchange_active ? RC522_HCE_WAIT_US : RC522_POLL_WAIT_US;
    const int64_t deadline_us = esp_timer_get_time() + wait_us;
    uint8_t irq = 0;
    bool received_response = false;
    while (esp_timer_get_time() < deadline_us) {
        ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_COM_IRQ, &irq), TAG, "read irq failed");
        /* RxIRq 또는 IdleIRq가 켜지면 응답이 왔다고 봅니다. */
        if (irq & 0x20) { /* RxIRq: actual received bytes */
            received_response = true;
            break;
        }
        /* TimerIRq가 켜지면 응답이 없어서 타임아웃입니다. */
        if (irq & 0x01) {
            if (s_hce_exchange_active) {
                ESP_LOGW(
                    TAG,
                    "HCE APDU response timeout after about 120 ms; no RxIRq/FIFO response arrived from phone"
                );
            }
            return ESP_ERR_TIMEOUT;
        }
        /* IDF 기본 tick이 10 ms인 보드에서도 실제로 양보하도록 1 tick을 기다린다. */
        vTaskDelay(1);
    }

    /* 전송 시작 비트를 끕니다. */
    ESP_RETURN_ON_ERROR(rc522_clear_bits(RC522_REG_BIT_FRAMING, 0x80), TAG, "stop send failed");

    if (!received_response) {
        if (s_hce_exchange_active) {
            uint8_t error = 0;
            uint8_t fifo_level = 0;
            (void)rc522_read_reg(RC522_REG_ERROR, &error);
            (void)rc522_read_reg(RC522_REG_FIFO_LEVEL, &fifo_level);
            ESP_LOGW(
                TAG,
                "HCE APDU ended without RxIRq: ComIrq=0x%02X ErrorReg=0x%02X FIFO=%u",
                irq,
                error,
                (unsigned)fifo_level
            );
        }
        return ESP_ERR_TIMEOUT;
    }

    /* 통신 에러 상태를 확인합니다. */
    uint8_t error = 0;
    ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_ERROR, &error), TAG, "read error failed");
    /* BufferOvfl, ParityErr, ProtocolErr 중 하나라도 있으면 응답 이상입니다. */
    if (error & 0x13) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* FIFO에 응답 바이트가 몇 개 쌓였는지 확인합니다. */
    uint8_t fifo_level = 0;
    uint8_t control = 0;
    ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_FIFO_LEVEL, &fifo_level), TAG, "read fifo level failed");
    ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_CONTROL, &control), TAG, "read control failed");

    /* 호출자가 준 버퍼 크기만큼만 읽습니다. */
    size_t bytes_to_read = fifo_level;
    if (back_data != NULL && back_len != NULL) {
        if (bytes_to_read > *back_len) {
            bytes_to_read = *back_len;
        }
        /* FIFO에서 응답 바이트를 하나씩 읽습니다. */
        for (size_t i = 0; i < bytes_to_read; i++) {
            ESP_RETURN_ON_ERROR(rc522_read_reg(RC522_REG_FIFO_DATA, &back_data[i]), TAG, "read fifo failed");
        }
        *back_len = bytes_to_read;
    }
    /* 마지막 바이트의 유효 비트 수를 알려줍니다. */
    if (back_valid_bits != NULL) {
        *back_valid_bits = control & 0x07;
    }

    return ESP_OK;
}

static esp_err_t rc522_transceive_with_crc(
    const uint8_t *send_data,
    size_t send_len,
    uint8_t *back_data,
    size_t *back_len
)
{
    /* ISO14443-A의 많은 프레임은 마지막에 CRC_A 2바이트가 필요합니다. */
    if (send_data == NULL || send_len + 2 > 64) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 원본 데이터 뒤에 CRC 2바이트를 붙여 보낼 버퍼입니다. */
    uint8_t frame[64] = {0};
    memcpy(frame, send_data, send_len);

    /* RC522의 CRC 계산기를 이용해서 CRC_A를 만듭니다. */
    uint8_t crc[2] = {0};
    ESP_RETURN_ON_ERROR(rc522_calculate_crc(send_data, send_len, crc), TAG, "crc failed");
    frame[send_len] = crc[0];
    frame[send_len + 1] = crc[1];

    /* CRC까지 포함한 프레임을 카드/폰에 전송합니다. */
    ESP_RETURN_ON_ERROR(
        rc522_set_response_timeout(RC522_TIMER_RELOAD_HCE),
        TAG,
        "set HCE response timeout failed"
    );
    s_hce_exchange_active = true;
    uint8_t valid_bits = 0;
    esp_err_t err = rc522_transceive(frame, send_len + 2, 0, back_data, back_len, &valid_bits);
    s_hce_exchange_active = false;

    esp_err_t restore_err = rc522_set_response_timeout(RC522_TIMER_RELOAD_POLL);
    if (err != ESP_OK) {
        return err;
    }
    return restore_err;
}

static esp_err_t rc522_rats(uint8_t *ats, size_t *ats_len)
{
    /*
     * RATS = Request for Answer To Select.
     * 0xE0은 RATS 명령, 0x80은 FSDI=8 / CID=0 설정입니다.
     */
    uint8_t rats[] = {PICC_CMD_RATS, 0x80};
    return rc522_transceive_with_crc(rats, sizeof(rats), ats, ats_len);
}

static void rc522_strip_crc_if_present(uint8_t *data, size_t *data_len)
{
    /*
     * RC522는 응답 끝에 CRC_A 2바이트를 같이 넣어서 돌려주는 경우가 있습니다.
     * APDU 응답의 진짜 끝은 보통 90 00인데, CRC가 붙어 있으면 마지막 2바이트가 CRC가 되어 버립니다.
     * 그래서 마지막 2바이트가 실제 CRC인지 계산해 보고, 맞으면 payload 해석 전에 조용히 제거합니다.
     */
    if (data == NULL || data_len == NULL || *data_len < 3) {
        return;
    }

    uint8_t expected_crc[2] = {0};
    esp_err_t err = rc522_calculate_crc(data, *data_len - 2, expected_crc);
    if (err != ESP_OK) {
        return;
    }

    if (data[*data_len - 2] == expected_crc[0] && data[*data_len - 1] == expected_crc[1]) {
        *data_len -= 2;
    }
}

static esp_err_t rc522_select_wbee_aid(uint8_t *response, size_t *response_len)
{
    /*
     * Android HCE 앱을 선택하는 ISO7816 SELECT AID APDU입니다.
     *
     * APDU:
     *   00 A4 04 00 Lc AID Le
     *
     * ISO14443-4에서는 APDU를 I-Block 안에 넣어서 보냅니다.
     * 여기서는 가장 단순한 I-Block PCB 0x02를 사용합니다.
     */
    uint8_t frame[32] = {
        rc522_take_next_hce_i_block_pcb(), /* I-Block PCB */
        0x00, /* CLA */
        0xA4, /* INS = SELECT */
        0x04, /* P1 = select by name */
        0x00, /* P2 */
        sizeof(WBEE_HCE_AID),
        WBEE_HCE_AID[0],
        WBEE_HCE_AID[1],
        WBEE_HCE_AID[2],
        WBEE_HCE_AID[3],
        WBEE_HCE_AID[4],
        0x00, /* Le */
    };

    return rc522_transceive_with_crc(frame, 7 + sizeof(WBEE_HCE_AID), response, response_len);
}

static esp_err_t parse_hce_text_response(
    uint8_t *response,
    size_t response_len,
    char *buffer,
    size_t buffer_len,
    const char *label
)
{
    if (response == NULL || buffer == NULL || buffer_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    buffer[0] = '\0';

    rc522_strip_crc_if_present(response, &response_len);
    ESP_LOG_BUFFER_HEXDUMP(TAG, response, response_len, ESP_LOG_DEBUG);

    if (response_len < 3) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t pcb = response[0];
    bool chaining = (pcb & 0x10) != 0;
    if (chaining) {
        ESP_LOGW(TAG, "%s response uses chaining; this experimental reader supports one block only", label);
        return ESP_ERR_NOT_SUPPORTED;
    }

    size_t inf_offset = 1;
    if ((pcb & 0x08) != 0) {
        inf_offset++;
    }
    if ((pcb & 0x04) != 0) {
        inf_offset++;
    }
    if (response_len <= inf_offset) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    size_t inf_len = response_len - inf_offset;
    if (inf_len < 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t sw1 = response[inf_offset + inf_len - 2];
    uint8_t sw2 = response[inf_offset + inf_len - 1];
    if (sw1 != 0x90 || sw2 != 0x00) {
        ESP_LOGW(TAG, "%s returned SW=%02X%02X", label, sw1, sw2);
        return ESP_ERR_INVALID_RESPONSE;
    }

    size_t payload_len = inf_len - 2;
    if (payload_len >= buffer_len) {
        payload_len = buffer_len - 1;
    }
    memcpy(buffer, &response[inf_offset], payload_len);
    buffer[payload_len] = '\0';

    return payload_len > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t rc522_send_wbee_result_apdu(const char *result_text, uint8_t *response, size_t *response_len)
{
    /*
     * ESP32 -> Android HCE 결과 보고 APDU입니다.
     *
     * APDU:
     *   80 52 00 00 Lc result_text
     *
     * 의미:
     *   CLA 0x80: 우리 프로젝트 전용 명령
     *   INS 0x52: result의 R을 떠올리면 됩니다.
     *   Data: OK|... 또는 ERR|... 문자열
     *
     * SELECT AID 다음에 보내는 두 번째 I-Block이라서 PCB는 0x03을 사용합니다.
     * RC522/ISO-DEP 구현은 아직 실험 단계라 폰 기종에 따라 이 블록 번호 처리가 민감할 수 있습니다.
     */
    if (result_text == NULL || response == NULL || response_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t result_len = strnlen(result_text, WBEE_RESULT_MAX_LEN + 1);
    if (result_len == 0 || result_len > WBEE_RESULT_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t frame[128] = {
        rc522_take_next_hce_i_block_pcb(), /* I-Block PCB */
        WBEE_APDU_CLA,
        WBEE_APDU_INS_RESULT,
        0x00, /* P1 */
        0x00, /* P2 */
        (uint8_t)result_len,
    };
    memcpy(&frame[6], result_text, result_len);

    return rc522_transceive_with_crc(frame, 6 + result_len, response, response_len);
}

static esp_err_t rc522_send_wbee_stats_apdu(const char *stats_text, uint8_t *response, size_t *response_len)
{
    /*
     * ESP32 -> Android HCE passage stats APDU.
     *
     * APDU:
     *   80 53 00 00 Lc stats_text
     *
     * stats_text examples:
     *   ST|BOOT|D=ESP32AABBCCDDEE|1,2,3,4
     *   ST|B|D=ESP32AABBCCDDEE|202607191539|202607191600|0|1,2,3,4
     */
    if (stats_text == NULL || response == NULL || response_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t stats_len = strnlen(stats_text, WBEE_STATS_MAX_LEN + 1);
    if (stats_len == 0 || stats_len > WBEE_STATS_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t frame[128] = {
        rc522_take_next_hce_i_block_pcb(), /* I-Block PCB */
        WBEE_APDU_CLA,
        WBEE_APDU_INS_STATS,
        0x00, /* P1 */
        0x00, /* P2 */
        (uint8_t)stats_len,
    };
    memcpy(&frame[6], stats_text, stats_len);

    return rc522_transceive_with_crc(frame, 6 + stats_len, response, response_len);
}

static esp_err_t rc522_send_wbee_time_request_apdu(uint8_t *response, size_t *response_len)
{
    /*
     * ESP32 -> Android HCE phone time request APDU.
     *
     * APDU:
     *   80 54 00 00 00
     *
     * The Android HCE service responds with:
     *   YYYY-MM-DD-HH:MM 90 00
     */
    if (response == NULL || response_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t frame[] = {
        rc522_take_next_hce_i_block_pcb(), /* I-Block PCB */
        WBEE_APDU_CLA,
        WBEE_APDU_INS_TIME,
        0x00, /* P1 */
        0x00, /* P2 */
        0x00, /* Le */
    };

    return rc522_transceive_with_crc(frame, sizeof(frame), response, response_len);
}

esp_err_t rfid_rc522_init(void)
{
    /* RC522 RST 핀을 출력으로 설정합니다. */
    gpio_config_t rst_config = {
        .pin_bit_mask = 1ULL << APP_RFID_RST_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_config), TAG, "rst gpio config failed");
    /* RST를 낮췄다가 올려서 하드웨어 리셋을 줍니다. */
    gpio_set_level(APP_RFID_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(APP_RFID_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    /* SPI 버스 핀 설정입니다. MISO/MOSI/SCK 핀을 app_config.h 값으로 씁니다. */
    spi_bus_config_t bus_config = {
        .miso_io_num = APP_RFID_MISO_GPIO,
        .mosi_io_num = APP_RFID_MOSI_GPIO,
        .sclk_io_num = APP_RFID_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 32,
    };
    /* SPI 버스를 초기화합니다. 이미 초기화되어 있으면 정상으로 봅니다. */
    esp_err_t bus_result = spi_bus_initialize(APP_RFID_SPI_HOST, &bus_config, SPI_DMA_DISABLED);
    if (bus_result != ESP_OK && bus_result != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(bus_result));
        return bus_result;
    }

    /* SPI 장치 설정입니다. CS 핀과 SPI 속도/모드를 지정합니다. */
    spi_device_interface_config_t device_config = {
        .clock_speed_hz = 1 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = APP_RFID_CS_GPIO,
        .queue_size = 1,
    };
    /* SPI 버스에 RC522 장치를 추가합니다. */
    ESP_RETURN_ON_ERROR(spi_bus_add_device(APP_RFID_SPI_HOST, &device_config, &s_spi), TAG, "spi_bus_add_device failed");

    /* RC522 내부 상태를 리셋하고 기본 동작 레지스터를 설정합니다. */
    ESP_RETURN_ON_ERROR(rc522_reset(), TAG, "reset failed");
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_T_MODE, 0x8D), TAG, "timer mode failed");
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_T_PRESCALER, 0x3E), TAG, "timer prescaler failed");
    ESP_RETURN_ON_ERROR(
        rc522_set_response_timeout(RC522_TIMER_RELOAD_POLL),
        TAG,
        "set poll response timeout failed"
    );
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_TX_ASK, 0x40), TAG, "tx ask failed");
    ESP_RETURN_ON_ERROR(rc522_write_reg(RC522_REG_MODE, 0x3D), TAG, "mode failed");
    ESP_RETURN_ON_ERROR(rc522_antenna_on(), TAG, "antenna on failed");

    /* RC522 버전 레지스터를 읽어서 SPI 통신이 살아있는지 확인합니다. */
    uint8_t version = 0;
    ESP_RETURN_ON_ERROR(rfid_rc522_get_version(&version), TAG, "version read failed");
    ESP_LOGI(TAG, "RC522 version register=0x%02X", version);

    return ESP_OK;
}

esp_err_t rfid_rc522_get_version(uint8_t *out_version)
{
    /* 결과를 저장할 포인터가 없으면 잘못된 호출입니다. */
    if (out_version == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* RC522 VERSION 레지스터를 읽습니다. 0x00이면 배선/전원 문제가 있을 가능성이 큽니다. */
    return rc522_read_reg(RC522_REG_VERSION, out_version);
}

esp_err_t rfid_rc522_poll(rfid_uid_t *out_uid)
{
    /* UID를 저장할 공간이 없으면 에러입니다. */
    if (out_uid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* REQA 응답 ATQA를 받을 버퍼입니다. */
    uint8_t atqa[2] = {0};
    size_t atqa_len = sizeof(atqa);
    uint8_t valid_bits = 0;
    /* 카드에게 "근처에 있니?"라고 묻는 REQA 명령입니다. */
    uint8_t reqa = PICC_CMD_REQA;

    /* 카드가 없으면 보통 타임아웃이 납니다. 이건 정상 상황입니다. */
    esp_err_t err = rc522_transceive(&reqa, 1, 7, atqa, &atqa_len, &valid_bits);
    if (err != ESP_OK) {
        return err;
    }

    /* 카드 UID를 읽기 위한 anticollision 명령입니다. */
    uint8_t anticoll[] = { PICC_CMD_ANTICOLL_CL1, 0x20 };
    /* 4바이트 UID + 1바이트 BCC를 받습니다. */
    uint8_t serial[5] = {0};
    size_t serial_len = sizeof(serial);
    err = rc522_transceive(anticoll, sizeof(anticoll), 0, serial, &serial_len, &valid_bits);
    /* 응답이 짧으면 UID를 제대로 못 읽은 것입니다. */
    if (err != ESP_OK || serial_len < sizeof(serial)) {
        return err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : err;
    }

    /* BCC는 UID 4바이트 XOR 값입니다. 카드 응답이 맞는지 간단히 검사합니다. */
    uint8_t bcc = serial[0] ^ serial[1] ^ serial[2] ^ serial[3];
    if (bcc != serial[4]) {
        return ESP_ERR_INVALID_CRC;
    }

    /* 카드를 선택하기 위한 SELECT 명령입니다. */
    uint8_t select_cmd[9] = {
        PICC_CMD_ANTICOLL_CL1,
        0x70,
        serial[0],
        serial[1],
        serial[2],
        serial[3],
        serial[4],
        0x00,
        0x00,
    };
    /* SELECT 명령 마지막에는 CRC 2바이트가 필요합니다. */
    uint8_t crc[2] = {0};
    ESP_RETURN_ON_ERROR(rc522_calculate_crc(select_cmd, 7, crc), TAG, "select crc failed");
    select_cmd[7] = crc[0];
    select_cmd[8] = crc[1];

    /* SELECT 응답 SAK를 읽습니다. 여기서는 UID 확인용이라 결과를 깊게 쓰지는 않습니다. */
    uint8_t sak[3] = {0};
    size_t sak_len = sizeof(sak);
    (void)rc522_transceive(select_cmd, sizeof(select_cmd), 0, sak, &sak_len, &valid_bits);

    /* 현재 구현은 4바이트 UID를 out_uid에 복사합니다. */
    memcpy(out_uid->bytes, serial, 4);
    out_uid->length = 4;

    return ESP_OK;
}

esp_err_t rfid_rc522_read_hce_payload(char *buffer, size_t buffer_len)
{
    /* payload 문자열을 담을 버퍼가 필요합니다. */
    if (buffer == NULL || buffer_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    buffer[0] = '\0';

    /*
     * 이 함수는 rfid_rc522_poll() 직후 호출되는 것을 가정합니다.
     * poll() 안에서 카드/폰을 SELECT 상태로 만든 뒤, 여기서 RATS로 ISO-DEP 단계에 들어갑니다.
     */
    uint8_t ats[32] = {0};
    size_t ats_len = sizeof(ats);
    ESP_LOGI(TAG, "HCE step 1/5: requesting ISO-DEP ATS");
    esp_err_t rats_err = rc522_rats(ats, &ats_len);
    if (rats_err != ESP_OK) {
        ESP_LOGW(TAG, "HCE step 1/5 failed (RATS/ATS): %s", esp_err_to_name(rats_err));
        return rats_err;
    }
    rc522_strip_crc_if_present(ats, &ats_len);
    ESP_LOGI(TAG, "HCE ATS received, len=%u", (unsigned)ats_len);

    /* Android HCE 앱 AID를 SELECT하고 응답을 받습니다. */
    rc522_reset_hce_block_sequence();
    uint8_t response[128] = {0};
    size_t response_len = sizeof(response);
    ESP_LOGI(TAG, "HCE step 2/5: selecting OurBee AID and requesting card payload");
    esp_err_t select_err = rc522_select_wbee_aid(response, &response_len);
    if (select_err != ESP_OK) {
        ESP_LOGW(
            TAG,
            "HCE SELECT AID transport failed: %s (response_len=%u)",
            esp_err_to_name(select_err),
            (unsigned)response_len
        );
        if (response_len > 0 && response_len <= sizeof(response)) {
            ESP_LOG_BUFFER_HEXDUMP(TAG, response, response_len, ESP_LOG_WARN);
        }
        return select_err;
    }
    rc522_strip_crc_if_present(response, &response_len);
    ESP_LOGI(TAG, "HCE SELECT response received, len=%u", (unsigned)response_len);
    ESP_LOG_BUFFER_HEXDUMP(TAG, response, response_len, ESP_LOG_INFO);

    if (response_len < 3) {
        ESP_LOGW(TAG, "HCE SELECT response is too short for an ISO-DEP payload");
        return ESP_ERR_INVALID_RESPONSE;
    }

    /*
     * 응답도 I-Block 형태로 오므로 첫 바이트는 PCB입니다.
     * 그 뒤 INF 영역에 mobile payload + 90 00 이 들어온다고 약속합니다.
     */
    uint8_t pcb = response[0];
    bool chaining = (pcb & 0x10) != 0;
    if (chaining) {
        ESP_LOGW(TAG, "HCE response uses chaining; this experimental reader supports one block only");
        return ESP_ERR_NOT_SUPPORTED;
    }

    size_t inf_offset = 1;
    if ((pcb & 0x08) != 0) {
        inf_offset++;
    }
    if ((pcb & 0x04) != 0) {
        inf_offset++;
    }
    if (response_len <= inf_offset) {
        ESP_LOGW(TAG, "HCE SELECT response has no INF bytes (pcb=%02X)", pcb);
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t inf_len = response_len - inf_offset;
    if (inf_len < 2) {
        ESP_LOGW(TAG, "HCE SELECT INF is too short for status words (pcb=%02X inf_len=%u)", pcb, (unsigned)inf_len);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* 마지막 90 00은 APDU 성공 상태입니다. */
    uint8_t sw1 = response[inf_offset + inf_len - 2];
    uint8_t sw2 = response[inf_offset + inf_len - 1];
    if (sw1 != 0x90 || sw2 != 0x00) {
        ESP_LOGW(TAG, "HCE SELECT returned SW=%02X%02X", sw1, sw2);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* 90 00 앞까지가 실제 UTF-8 payload입니다. */
    size_t payload_len = inf_len - 2;
    if (payload_len >= buffer_len) {
        payload_len = buffer_len - 1;
    }
    memcpy(buffer, &response[inf_offset], payload_len);
    buffer[payload_len] = '\0';

    return payload_len > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t rfid_rc522_read_hce_phone_time(char *buffer, size_t buffer_len)
{
    if (buffer == NULL || buffer_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    buffer[0] = '\0';

    uint8_t response[64] = {0};
    size_t response_len = sizeof(response);
    ESP_LOGI(TAG, "HCE step 3/5: requesting phone time APDU");
    ESP_RETURN_ON_ERROR(
        rc522_send_wbee_time_request_apdu(response, &response_len),
        TAG,
        "phone time APDU failed"
    );

    esp_err_t err = parse_hce_text_response(response, response_len, buffer, buffer_len, "HCE phone time");
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "HCE phone time received: %s", buffer);
    }
    return err;
}

esp_err_t rfid_rc522_send_hce_result(const char *result_text)
{
    /*
     * 폰이 payload를 보낸 뒤 ESP32가 실제 적용 결과를 다시 알려주는 함수입니다.
     * 성공 예: OK|window|scheduled
     * 실패 예: ERR|rtc_missing
     *
     * 폰 쪽 HCE 서비스는 INS=0x52 명령을 받으면 data 영역의 문자열을 앱 UI/로그로 넘기면 됩니다.
     */
    if (result_text == NULL || result_text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t response[32] = {0};
    size_t response_len = sizeof(response);
    ESP_RETURN_ON_ERROR(rc522_send_wbee_result_apdu(result_text, response, &response_len), TAG, "send result APDU failed");
    rc522_strip_crc_if_present(response, &response_len);

    if (response_len < 3) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    /*
     * 결과 보고 APDU에 대한 폰의 응답도 I-Block 안에 들어옵니다.
     * INF 영역 마지막 2바이트가 90 00이면 폰이 결과를 정상 수신했다고 봅니다.
     */
    uint8_t pcb = response[0];
    size_t inf_offset = 1;
    if ((pcb & 0x08) != 0) {
        inf_offset++;
    }
    if ((pcb & 0x04) != 0) {
        inf_offset++;
    }
    if (response_len < inf_offset + 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t sw1 = response[response_len - 2];
    uint8_t sw2 = response[response_len - 1];
    if (sw1 != 0x90 || sw2 != 0x00) {
        ESP_LOGW(TAG, "HCE result report returned SW=%02X%02X", sw1, sw2);
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(TAG, "HCE result reported to phone: %s", result_text);
    return ESP_OK;
}

esp_err_t rfid_rc522_send_hce_stats(const char *stats_text)
{
    if (stats_text == NULL || stats_text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    size_t stats_len = strnlen(stats_text, WBEE_STATS_MAX_LEN + 1);
    if (stats_len > WBEE_STATS_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }

    static uint8_t message_id = 0;
    message_id++;
    size_t part_count = (stats_len + WBEE_STATS_FRAGMENT_DATA_MAX - 1) / WBEE_STATS_FRAGMENT_DATA_MAX;

    for (size_t part = 0; part < part_count; part++) {
        size_t offset = part * WBEE_STATS_FRAGMENT_DATA_MAX;
        size_t chunk_len = stats_len - offset;
        if (chunk_len > WBEE_STATS_FRAGMENT_DATA_MAX) {
            chunk_len = WBEE_STATS_FRAGMENT_DATA_MAX;
        }

        char fragment[WBEE_STATS_FRAGMENT_TEXT_MAX + 1] = {0};
        int prefix_len = snprintf(
            fragment,
            sizeof(fragment),
            "SF|%02X|%02u|%u|",
            message_id,
            (unsigned)part,
            part + 1 == part_count ? 1U : 0U
        );
        if (prefix_len < 0 || (size_t)prefix_len + chunk_len > WBEE_STATS_FRAGMENT_TEXT_MAX) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(fragment + prefix_len, stats_text + offset, chunk_len);

        esp_err_t fragment_err = ESP_ERR_INVALID_RESPONSE;
        bool acknowledged = false;
        for (int attempt = 0; attempt < WBEE_STATS_FRAGMENT_RETRY_COUNT; attempt++) {
            uint8_t response[32] = {0};
            size_t response_len = sizeof(response);
            fragment_err = rc522_send_wbee_stats_apdu(fragment, response, &response_len);
            if (fragment_err == ESP_OK) {
                rc522_strip_crc_if_present(response, &response_len);
                size_t inf_offset = 1;
                if (response_len >= 1) {
                    uint8_t pcb = response[0];
                    if ((pcb & 0x08) != 0) inf_offset++;
                    if ((pcb & 0x04) != 0) inf_offset++;
                }
                acknowledged = response_len >= inf_offset + 2 &&
                    response[inf_offset] == 0x90 && response[inf_offset + 1] == 0x00;
                if (!acknowledged) {
                    fragment_err = ESP_ERR_INVALID_RESPONSE;
                }
            }
            if (acknowledged) {
                break;
            }
            ESP_LOGW(
                TAG,
                "HCE stats fragment retry: id=%02X part=%u attempt=%d result=%s",
                message_id,
                (unsigned)part,
                attempt + 1,
                esp_err_to_name(fragment_err)
            );
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!acknowledged) {
            return fragment_err;
        }
        /* Android HCE가 다음 APDU를 처리할 시간을 주어 프레임을 과하게 밀어 넣지 않는다. */
        if (part + 1 < part_count) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }

    ESP_LOGI(TAG, "HCE stats delivered: id=%02X parts=%u text=%s", message_id, (unsigned)part_count, stats_text);
    return ESP_OK;
}

void rfid_uid_to_string(const rfid_uid_t *uid, char *buffer, size_t buffer_len)
{
    /* 출력 버퍼가 없으면 아무것도 하지 않습니다. */
    if (buffer == NULL || buffer_len == 0) {
        return;
    }
    /* UID가 없으면 빈 값이라고 표시합니다. */
    if (uid == NULL || uid->length == 0) {
        snprintf(buffer, buffer_len, "(empty)");
        return;
    }

    /* UID 바이트를 AA:BB:CC:DD 형식으로 이어 붙입니다. */
    size_t used = 0;
    for (size_t i = 0; i < uid->length && used < buffer_len; i++) {
        int written = snprintf(buffer + used, buffer_len - used, "%s%02X", i == 0 ? "" : ":", uid->bytes[i]);
        if (written < 0) {
            break;
        }
        used += (size_t)written;
    }
}

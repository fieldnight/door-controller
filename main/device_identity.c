#include "device_identity.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"

static const char *TAG = "device_identity";
static char s_device_id[DEVICE_ID_TEXT_MAX_LEN] = "ESP32UNKNOWN";

esp_err_t device_identity_init(void)
{
    uint8_t mac[6] = {0};
    esp_err_t err = esp_efuse_mac_get_default(mac);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "default MAC read failed: %s", esp_err_to_name(err));
        return err;
    }

    snprintf(
        s_device_id,
        sizeof(s_device_id),
        "ESP32%02X%02X%02X%02X%02X%02X",
        mac[0],
        mac[1],
        mac[2],
        mac[3],
        mac[4],
        mac[5]
    );

    ESP_LOGI(TAG, "device id=%s", s_device_id);
    return ESP_OK;
}

const char *device_identity_get_id(void)
{
    return s_device_id;
}

void device_identity_copy_id(char *buffer, size_t buffer_len)
{
    if (buffer == NULL || buffer_len == 0) {
        return;
    }

    snprintf(buffer, buffer_len, "%s", s_device_id);
}

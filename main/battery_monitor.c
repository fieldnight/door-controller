#include "battery_monitor.h"

#include <stdio.h>
#include "app_config.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

#if APP_BATTERY_MONITOR_ENABLED
static const char *TAG = "battery";

static adc_oneshot_unit_handle_t s_adc_handle;
static adc_cali_handle_t s_cali_handle;
static bool s_initialized;
static bool s_calibrated;

static bool battery_calibration_init(void)
{
    /*
     * ESP32 칩마다 ADC 오차가 조금씩 있습니다.
     * eFuse에 저장된 보정 정보를 쓸 수 있으면 raw 값을 mV로 더 정확하게 바꿀 수 있습니다.
     */
    esp_err_t err = ESP_FAIL;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (!s_calibrated) {
        adc_cali_curve_fitting_config_t config = {
            .unit_id = APP_BATTERY_ADC_UNIT,
            .chan = APP_BATTERY_ADC_CHANNEL,
            .atten = APP_BATTERY_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        err = adc_cali_create_scheme_curve_fitting(&config, &s_cali_handle);
        if (err == ESP_OK) {
            s_calibrated = true;
        }
    }
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!s_calibrated) {
        adc_cali_line_fitting_config_t config = {
            .unit_id = APP_BATTERY_ADC_UNIT,
            .atten = APP_BATTERY_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        err = adc_cali_create_scheme_line_fitting(&config, &s_cali_handle);
        if (err == ESP_OK) {
            s_calibrated = true;
        }
    }
#endif

    if (s_calibrated) {
        ESP_LOGI(TAG, "ADC calibration enabled");
    } else {
        ESP_LOGW(TAG, "ADC calibration unavailable; battery voltage is approximate");
    }

    return s_calibrated;
}

static int raw_to_approx_mv(int raw)
{
    /*
     * 보정값을 못 쓰는 ESP32도 있으므로 아주 단순한 근사 변환을 준비해 둡니다.
     * 12dB attenuation에서 대략 0~3300mV 범위를 0~4095 raw로 본 값입니다.
     * 정확한 제품 전압 판단은 보정 사용 또는 멀티미터 보정 계수를 권장합니다.
     */
    return (raw * 3300) / 4095;
}

static int adc_mv_to_battery_mv(int adc_mv)
{
    /*
     * 저항 분배:
     *   배터리 + -- Rtop -- ADC -- Rbottom -- GND
     *
     * ADC 전압 = 배터리 전압 * Rbottom / (Rtop + Rbottom)
     * 따라서 배터리 전압 = ADC 전압 * (Rtop + Rbottom) / Rbottom
     */
    const int top = APP_BATTERY_DIVIDER_TOP_OHM;
    const int bottom = APP_BATTERY_DIVIDER_BOTTOM_OHM;

    return (adc_mv * (top + bottom)) / bottom;
}
#endif

esp_err_t battery_monitor_init(void)
{
#if APP_BATTERY_MONITOR_ENABLED
    if (s_initialized) {
        return ESP_OK;
    }

    adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = APP_BATTERY_ADC_UNIT,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_config, &s_adc_handle);
    if (err != ESP_OK) {
        return err;
    }

    adc_oneshot_chan_cfg_t channel_config = {
        .atten = APP_BATTERY_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_oneshot_config_channel(s_adc_handle, APP_BATTERY_ADC_CHANNEL, &channel_config);
    if (err != ESP_OK) {
        return err;
    }

    battery_calibration_init();
    s_initialized = true;

    ESP_LOGI(TAG, "battery ADC initialized");
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t battery_monitor_read(battery_reading_t *out_reading)
{
#if APP_BATTERY_MONITOR_ENABLED
    if (out_reading == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    int raw_sum = 0;
    int mv_sum = 0;

    for (int i = 0; i < APP_BATTERY_SAMPLE_COUNT; i++) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc_handle, APP_BATTERY_ADC_CHANNEL, &raw);
        if (err != ESP_OK) {
            return err;
        }

        int adc_mv = 0;
        if (s_calibrated) {
            err = adc_cali_raw_to_voltage(s_cali_handle, raw, &adc_mv);
            if (err != ESP_OK) {
                return err;
            }
        } else {
            adc_mv = raw_to_approx_mv(raw);
        }

        raw_sum += raw;
        mv_sum += adc_mv;
    }

    out_reading->raw = raw_sum / APP_BATTERY_SAMPLE_COUNT;
    out_reading->adc_mv = mv_sum / APP_BATTERY_SAMPLE_COUNT;
    out_reading->battery_mv = adc_mv_to_battery_mv(out_reading->adc_mv);
    out_reading->calibrated = s_calibrated;
    return ESP_OK;
#else
    (void)out_reading;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

void battery_monitor_print(void)
{
    battery_reading_t reading = {0};
    esp_err_t err = battery_monitor_read(&reading);
    if (err != ESP_OK) {
        printf("Battery read failed: %s\n", esp_err_to_name(err));
        return;
    }

    printf(
        "Battery: %d.%03d V  ADC: %d mV  raw: %d  calibration: %s\n",
        reading.battery_mv / 1000,
        reading.battery_mv % 1000,
        reading.adc_mv,
        reading.raw,
        reading.calibrated ? "yes" : "no"
    );
}

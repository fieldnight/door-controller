#pragma once

#include "esp_err.h"

typedef struct {
    float temperature_c;
    float humidity_percent;
} dht22_reading_t;

esp_err_t dht22_sensor_init(void);
esp_err_t dht22_sensor_read(dht22_reading_t *out_reading);

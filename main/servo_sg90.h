#pragma once

#include "esp_err.h"

esp_err_t servo_sg90_init(void);
esp_err_t servo_sg90_set_angle(int degree);
esp_err_t servo_sg90_open(void);
esp_err_t servo_sg90_close(void);

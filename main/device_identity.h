#pragma once

#include <stddef.h>
#include "esp_err.h"

#define DEVICE_ID_TEXT_MAX_LEN 24

esp_err_t device_identity_init(void);
const char *device_identity_get_id(void);
void device_identity_copy_id(char *buffer, size_t buffer_len);

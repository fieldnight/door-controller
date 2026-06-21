#pragma once

#include <stdbool.h>
#include <time.h>
#include "esp_err.h"

typedef struct {
    int year;   /* full year, e.g. 2026 */
    int month;  /* 1-12 */
    int day;    /* 1-31 */
    int hour;   /* 0-23 */
    int minute; /* 0-59 */
    int second; /* 0-59 */
} rtc_datetime_t;

esp_err_t rtc_ds3231_init(void);
esp_err_t rtc_ds3231_get_time(rtc_datetime_t *out_time);
esp_err_t rtc_ds3231_set_time(const rtc_datetime_t *time);
bool rtc_datetime_is_valid(const rtc_datetime_t *time);
void rtc_datetime_to_string(const rtc_datetime_t *time, char *buffer, size_t buffer_len);

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "rtc_ds3231.h"

#define CLIMATE_STATS_MAX_BUCKETS 145

typedef struct {
    bool valid;
    bool sent_complete;
    rtc_datetime_t time;
    int16_t temperature_c_x10;
    int16_t humidity_percent_x10;
} climate_stats_sample_t;

typedef struct {
    bool active;
    size_t sample_count;
    climate_stats_sample_t samples[CLIMATE_STATS_MAX_BUCKETS];
} climate_stats_snapshot_t;

esp_err_t climate_stats_init(void);
void climate_stats_note_time_sync(const rtc_datetime_t *sync_time);
void climate_stats_record_sample(const rtc_datetime_t *time, int16_t temperature_c_x10, int16_t humidity_percent_x10);
void climate_stats_get_snapshot(climate_stats_snapshot_t *out_snapshot);
void climate_stats_mark_samples_sent(void);

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "passage_monitor.h"
#include "rtc_ds3231.h"

#define PASSAGE_STATS_MAX_BUCKETS 25

typedef struct {
    uint32_t entrance_in;
    uint32_t entrance_out;
    uint32_t exit_in;
    uint32_t exit_out;
} passage_stats_counts_t;

typedef struct {
    bool valid;
    bool closed;
    bool sent_complete;
    rtc_datetime_t start;
    rtc_datetime_t end;
    passage_stats_counts_t counts;
} passage_stats_bucket_t;

typedef struct {
    bool hourly_active;
    bool boot_sent;
    passage_stats_counts_t boot_counts;
    size_t bucket_count;
    passage_stats_bucket_t buckets[PASSAGE_STATS_MAX_BUCKETS];
} passage_stats_snapshot_t;

esp_err_t passage_stats_init(void);
void passage_stats_record_event(passage_event_t event);
void passage_stats_start_hourly(const rtc_datetime_t *first_sync_time);
void passage_stats_get_snapshot(passage_stats_snapshot_t *out_snapshot);
void passage_stats_mark_closed_buckets_sent(void);
void passage_stats_mark_boot_sent(void);

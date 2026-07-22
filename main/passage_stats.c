#include "passage_stats.h"

#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "passage_stats";
static passage_stats_snapshot_t s_stats;
static SemaphoreHandle_t s_stats_mutex;

static bool lock_stats(void)
{
    return s_stats_mutex != NULL &&
           xSemaphoreTake(s_stats_mutex, pdMS_TO_TICKS(100)) == pdTRUE;
}

static void unlock_stats(void)
{
    if (s_stats_mutex != NULL) {
        xSemaphoreGive(s_stats_mutex);
    }
}

static void increment_counts(passage_stats_counts_t *counts, passage_event_t event)
{
    if (counts == NULL) {
        return;
    }

    switch (event) {
    case PASSAGE_EVENT_ENTRANCE_IN:
        counts->entrance_in++;
        break;
    case PASSAGE_EVENT_ENTRANCE_OUT:
        counts->entrance_out++;
        break;
    case PASSAGE_EVENT_EXIT_IN:
        counts->exit_in++;
        break;
    case PASSAGE_EVENT_EXIT_OUT:
        counts->exit_out++;
        break;
    case PASSAGE_EVENT_NONE:
    default:
        break;
    }
}

static bool datetime_to_epoch(const rtc_datetime_t *datetime, time_t *out_epoch)
{
    if (!rtc_datetime_is_valid(datetime) || out_epoch == NULL) {
        return false;
    }

    struct tm tm_time = {
        .tm_year = datetime->year - 1900,
        .tm_mon = datetime->month - 1,
        .tm_mday = datetime->day,
        .tm_hour = datetime->hour,
        .tm_min = datetime->minute,
        .tm_sec = datetime->second,
        .tm_isdst = -1,
    };

    time_t epoch = mktime(&tm_time);
    if (epoch == (time_t)-1) {
        return false;
    }

    *out_epoch = epoch;
    return true;
}

static rtc_datetime_t epoch_to_datetime(time_t epoch)
{
    struct tm time_info = {0};
    localtime_r(&epoch, &time_info);

    return (rtc_datetime_t) {
        .year = time_info.tm_year + 1900,
        .month = time_info.tm_mon + 1,
        .day = time_info.tm_mday,
        .hour = time_info.tm_hour,
        .minute = time_info.tm_min,
        .second = time_info.tm_sec,
    };
}

static time_t next_hour_boundary(time_t epoch)
{
    struct tm time_info = {0};
    localtime_r(&epoch, &time_info);
    time_info.tm_min = 0;
    time_info.tm_sec = 0;
    time_info.tm_isdst = -1;

    time_t boundary = mktime(&time_info);
    if (boundary <= epoch) {
        boundary += 60 * 60;
    }
    return boundary;
}

static int compare_bucket_start(const passage_stats_bucket_t *a, const passage_stats_bucket_t *b)
{
    time_t a_epoch = 0;
    time_t b_epoch = 0;
    if (!datetime_to_epoch(&a->start, &a_epoch) || !datetime_to_epoch(&b->start, &b_epoch)) {
        return 0;
    }
    if (a_epoch < b_epoch) {
        return -1;
    }
    if (a_epoch > b_epoch) {
        return 1;
    }
    return 0;
}

static void sort_buckets_by_start(void)
{
    for (size_t i = 0; i < s_stats.bucket_count; i++) {
        for (size_t j = i + 1; j < s_stats.bucket_count; j++) {
            if (compare_bucket_start(&s_stats.buckets[j], &s_stats.buckets[i]) < 0) {
                passage_stats_bucket_t tmp = s_stats.buckets[i];
                s_stats.buckets[i] = s_stats.buckets[j];
                s_stats.buckets[j] = tmp;
            }
        }
    }
}

static void remove_bucket_at(size_t index)
{
    if (index >= s_stats.bucket_count) {
        return;
    }

    for (size_t i = index; i + 1 < s_stats.bucket_count; i++) {
        s_stats.buckets[i] = s_stats.buckets[i + 1];
    }
    memset(&s_stats.buckets[s_stats.bucket_count - 1], 0, sizeof(s_stats.buckets[0]));
    s_stats.bucket_count--;
}

static void drop_old_buckets(time_t now_epoch)
{
    const time_t keep_after = now_epoch - (24 * 60 * 60);

    for (size_t i = 0; i < s_stats.bucket_count;) {
        time_t end_epoch = 0;
        if (!datetime_to_epoch(&s_stats.buckets[i].end, &end_epoch) ||
            end_epoch <= keep_after) {
            remove_bucket_at(i);
            continue;
        }
        i++;
    }
}

static passage_stats_bucket_t *append_bucket(time_t start_epoch, time_t end_epoch)
{
    if (s_stats.bucket_count >= PASSAGE_STATS_MAX_BUCKETS) {
        remove_bucket_at(0);
    }

    passage_stats_bucket_t *bucket = &s_stats.buckets[s_stats.bucket_count++];
    memset(bucket, 0, sizeof(*bucket));
    bucket->valid = true;
    bucket->start = epoch_to_datetime(start_epoch);
    bucket->end = epoch_to_datetime(end_epoch);
    sort_buckets_by_start();

    return bucket;
}

static passage_stats_bucket_t *latest_bucket(void)
{
    if (s_stats.bucket_count == 0) {
        return NULL;
    }
    sort_buckets_by_start();
    return &s_stats.buckets[s_stats.bucket_count - 1];
}

static passage_stats_bucket_t *find_current_bucket(time_t now_epoch)
{
    for (size_t i = 0; i < s_stats.bucket_count; i++) {
        time_t start_epoch = 0;
        time_t end_epoch = 0;
        if (!datetime_to_epoch(&s_stats.buckets[i].start, &start_epoch) ||
            !datetime_to_epoch(&s_stats.buckets[i].end, &end_epoch)) {
            continue;
        }

        if (now_epoch >= start_epoch && now_epoch < end_epoch) {
            return &s_stats.buckets[i];
        }
    }

    return NULL;
}

static void advance_buckets_locked(time_t now_epoch)
{
    if (!s_stats.hourly_active) {
        return;
    }

    drop_old_buckets(now_epoch);

    passage_stats_bucket_t *bucket = latest_bucket();
    if (bucket == NULL) {
        time_t end_epoch = next_hour_boundary(now_epoch);
        append_bucket(now_epoch, end_epoch);
        return;
    }

    time_t end_epoch = 0;
    if (!datetime_to_epoch(&bucket->end, &end_epoch)) {
        s_stats.bucket_count = 0;
        append_bucket(now_epoch, next_hour_boundary(now_epoch));
        return;
    }

    while (now_epoch >= end_epoch) {
        bucket->closed = true;
        time_t next_end_epoch = end_epoch + 60 * 60;
        bucket = append_bucket(end_epoch, next_end_epoch);
        end_epoch = next_end_epoch;
    }
}

esp_err_t passage_stats_init(void)
{
    if (s_stats_mutex == NULL) {
        s_stats_mutex = xSemaphoreCreateMutex();
        if (s_stats_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (!lock_stats()) {
        return ESP_ERR_TIMEOUT;
    }
    memset(&s_stats, 0, sizeof(s_stats));
    unlock_stats();

    ESP_LOGI(TAG, "passage hourly stats ready, max_buckets=%d", PASSAGE_STATS_MAX_BUCKETS);
    return ESP_OK;
}

void passage_stats_start_hourly(const rtc_datetime_t *first_sync_time)
{
    time_t now_epoch = 0;
    if (!datetime_to_epoch(first_sync_time, &now_epoch)) {
        ESP_LOGW(TAG, "hourly stats not started: invalid sync time");
        return;
    }

    if (!lock_stats()) {
        ESP_LOGW(TAG, "hourly stats not started: lock timeout");
        return;
    }

    if (!s_stats.hourly_active) {
        s_stats.hourly_active = true;
        s_stats.bucket_count = 0;
        memset(s_stats.buckets, 0, sizeof(s_stats.buckets));
        append_bucket(now_epoch, next_hour_boundary(now_epoch));
        ESP_LOGI(
            TAG,
            "hourly stats started at %04d-%02d-%02d %02d:%02d",
            first_sync_time->year,
            first_sync_time->month,
            first_sync_time->day,
            first_sync_time->hour,
            first_sync_time->minute
        );
    } else {
        advance_buckets_locked(now_epoch);
    }

    unlock_stats();
}

void passage_stats_record_event(passage_event_t event)
{
    if (event == PASSAGE_EVENT_NONE) {
        return;
    }

    rtc_datetime_t now = {0};
    bool now_valid = rtc_ds3231_get_time(&now) == ESP_OK && rtc_datetime_is_valid(&now);
    time_t now_epoch = 0;
    if (now_valid) {
        now_valid = datetime_to_epoch(&now, &now_epoch);
    }

    if (!lock_stats()) {
        ESP_LOGW(TAG, "passage stats skipped: lock timeout");
        return;
    }

    increment_counts(&s_stats.boot_counts, event);

    if (s_stats.hourly_active && now_valid) {
        advance_buckets_locked(now_epoch);
        passage_stats_bucket_t *bucket = find_current_bucket(now_epoch);
        if (bucket != NULL) {
            increment_counts(&bucket->counts, event);
        }
        drop_old_buckets(now_epoch);
    }

    unlock_stats();
}

void passage_stats_get_snapshot(passage_stats_snapshot_t *out_snapshot)
{
    if (out_snapshot == NULL) {
        return;
    }

    if (!lock_stats()) {
        memset(out_snapshot, 0, sizeof(*out_snapshot));
        return;
    }
    *out_snapshot = s_stats;
    unlock_stats();
}

void passage_stats_mark_closed_buckets_sent(void)
{
    if (!lock_stats()) {
        ESP_LOGW(TAG, "closed bucket sent mark skipped: lock timeout");
        return;
    }

    for (size_t i = 0; i < s_stats.bucket_count; i++) {
        if (s_stats.buckets[i].valid && s_stats.buckets[i].closed) {
            s_stats.buckets[i].sent_complete = true;
        }
    }

    unlock_stats();
}

void passage_stats_mark_boot_sent(void)
{
    if (!lock_stats()) {
        ESP_LOGW(TAG, "boot stats sent mark skipped: lock timeout");
        return;
    }
    s_stats.boot_sent = true;
    unlock_stats();
}

#include "climate_stats.h"

#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "climate_stats";
static climate_stats_snapshot_t s_stats;
static SemaphoreHandle_t s_mutex;

static bool lock_stats(void)
{
    return s_mutex != NULL && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE;
}

static void unlock_stats(void)
{
    if (s_mutex != NULL) {
        xSemaphoreGive(s_mutex);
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

static void remove_sample_at(size_t index)
{
    if (index >= s_stats.sample_count) {
        return;
    }

    for (size_t i = index; i + 1 < s_stats.sample_count; i++) {
        s_stats.samples[i] = s_stats.samples[i + 1];
    }
    memset(&s_stats.samples[s_stats.sample_count - 1], 0, sizeof(s_stats.samples[0]));
    s_stats.sample_count--;
}

static void drop_old_samples(time_t now_epoch)
{
    const time_t keep_after = now_epoch - (24 * 60 * 60);

    for (size_t i = 0; i < s_stats.sample_count;) {
        time_t sample_epoch = 0;
        if (!datetime_to_epoch(&s_stats.samples[i].time, &sample_epoch) ||
            sample_epoch <= keep_after) {
            remove_sample_at(i);
            continue;
        }
        i++;
    }
}

static bool same_10_minute_slot(const rtc_datetime_t *a, const rtc_datetime_t *b)
{
    return a->year == b->year &&
           a->month == b->month &&
           a->day == b->day &&
           a->hour == b->hour &&
           (a->minute / 10) == (b->minute / 10);
}

esp_err_t climate_stats_init(void)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (!lock_stats()) {
        return ESP_ERR_TIMEOUT;
    }
    memset(&s_stats, 0, sizeof(s_stats));
    unlock_stats();

    ESP_LOGI(TAG, "climate stats ready, max_samples=%d", CLIMATE_STATS_MAX_BUCKETS);
    return ESP_OK;
}

void climate_stats_note_time_sync(const rtc_datetime_t *sync_time)
{
    if (!rtc_datetime_is_valid(sync_time)) {
        return;
    }

    if (!lock_stats()) {
        ESP_LOGW(TAG, "climate time sync skipped: lock timeout");
        return;
    }

    s_stats.active = true;
    time_t now_epoch = 0;
    if (datetime_to_epoch(sync_time, &now_epoch)) {
        drop_old_samples(now_epoch);
    }
    unlock_stats();
}

void climate_stats_record_sample(const rtc_datetime_t *time, int16_t temperature_c_x10, int16_t humidity_percent_x10)
{
    if (!rtc_datetime_is_valid(time)) {
        return;
    }

    time_t now_epoch = 0;
    if (!datetime_to_epoch(time, &now_epoch)) {
        return;
    }

    if (!lock_stats()) {
        ESP_LOGW(TAG, "climate sample skipped: lock timeout");
        return;
    }

    if (!s_stats.active) {
        unlock_stats();
        return;
    }

    drop_old_samples(now_epoch);

    for (size_t i = 0; i < s_stats.sample_count; i++) {
        if (same_10_minute_slot(&s_stats.samples[i].time, time)) {
            s_stats.samples[i].time = *time;
            s_stats.samples[i].temperature_c_x10 = temperature_c_x10;
            s_stats.samples[i].humidity_percent_x10 = humidity_percent_x10;
            s_stats.samples[i].sent_complete = false;
            unlock_stats();
            return;
        }
    }

    if (s_stats.sample_count >= CLIMATE_STATS_MAX_BUCKETS) {
        remove_sample_at(0);
    }

    climate_stats_sample_t *sample = &s_stats.samples[s_stats.sample_count++];
    memset(sample, 0, sizeof(*sample));
    sample->valid = true;
    sample->time = *time;
    sample->temperature_c_x10 = temperature_c_x10;
    sample->humidity_percent_x10 = humidity_percent_x10;

    unlock_stats();
}

void climate_stats_get_snapshot(climate_stats_snapshot_t *out_snapshot)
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

void climate_stats_mark_samples_sent(void)
{
    if (!lock_stats()) {
        ESP_LOGW(TAG, "climate sent mark skipped: lock timeout");
        return;
    }

    for (size_t i = 0; i < s_stats.sample_count; i++) {
        if (s_stats.samples[i].valid) {
            s_stats.samples[i].sent_complete = true;
        }
    }

    unlock_stats();
}

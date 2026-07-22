#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PASSAGE_EVENT_NONE = 0,
    PASSAGE_EVENT_ENTRANCE_IN,
    PASSAGE_EVENT_ENTRANCE_OUT,
    PASSAGE_EVENT_EXIT_IN,
    PASSAGE_EVENT_EXIT_OUT,
} passage_event_t;

typedef struct {
    int entrance_sensor_1_level;
    int entrance_sensor_2_level;
    int exit_sensor_1_level;
    int exit_sensor_2_level;
    passage_event_t last_event;
    uint32_t entrance_in_count;
    uint32_t entrance_out_count;
    uint32_t exit_in_count;
    uint32_t exit_out_count;
} passage_monitor_status_t;

esp_err_t passage_monitor_init(void);
void passage_monitor_task(void *arg);
void passage_monitor_get_status(passage_monitor_status_t *out_status);
const char *passage_event_name(passage_event_t event);

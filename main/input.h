#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#pragma once

typedef enum {
    KEY_UP = 0,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_CENTER,
    KEY_BACK,
    KEY_PREV,
    KEY_PLAY,
    KEY_NEXT,
    KEY_FAV,
    KEY_COUNT,
} input_key_t;

typedef enum {
    INPUT_PRESS = 0,   /* initial debounced press */
    INPUT_REPEAT,      /* auto-repeat for navigation keys */
    INPUT_RELEASE,     /* released */
} input_action_t;

typedef struct {
    input_key_t key;
    input_action_t action;
    int64_t time_ms;
} input_event_t;

esp_err_t input_init(void);
QueueHandle_t input_get_queue(void);

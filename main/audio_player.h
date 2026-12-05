#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#pragma once

typedef enum {
    PLAYER_IDLE = 0,
    PLAYER_LOADING,
    PLAYER_BUFFERING,
    PLAYER_PLAYING,
    PLAYER_PAUSED,
    PLAYER_ERROR,
} player_state_t;

typedef enum {
    PLAYER_EVT_FINISHED = 0,
    PLAYER_EVT_ERROR,
    PLAYER_EVT_STOPPED,
} player_event_t;

void player_init(QueueHandle_t event_queue);
void player_play(int64_t song_id, uint32_t duration_ms, int quality);
void player_play_file(const char *path, uint32_t duration_ms,
                      uint32_t sample_rate, int bits, int channels);
void player_stop(void);
void player_toggle_pause(void);
void player_set_volume(int volume);
int player_get_volume(void);
player_state_t player_get_state(void);
uint32_t player_get_position_ms(void);
uint32_t player_get_duration_ms(void);
uint32_t player_get_sample_rate(void);
int player_get_bits_per_sample(void);
int64_t player_get_song_id(void);
const char *player_get_error(void);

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
} player_event_type_t;

typedef struct {
    player_event_type_t type;
    uint32_t request;
} player_event_t;

void player_init(QueueHandle_t event_queue);
uint32_t player_play(int64_t song_id, uint32_t duration_ms, int quality);
uint32_t player_play_file(const char *path, uint32_t duration_ms,
                          uint32_t sample_rate, int bits, int channels);
void player_stop(void);
bool player_abort_blocked(void);
uint32_t player_toggle_pause(void);
bool player_can_preload_next(uint32_t request);
bool player_has_preload_headroom(uint32_t request);
void player_preload_song(int64_t song_id, int quality, uint32_t request, uint32_t cookie_generation);
void player_preload_file(const char *path, uint32_t request);
void player_set_volume(int volume);
int player_get_volume(void);
player_state_t player_get_state(void);
uint32_t player_get_request_id(void);
uint32_t player_get_position_ms(void);
uint32_t player_get_audible_position_ms(void);
uint32_t player_get_duration_ms(void);
uint32_t player_get_sample_rate(void);
int player_get_bits_per_sample(void);
int64_t player_get_song_id(void);
const char *player_get_error(void);

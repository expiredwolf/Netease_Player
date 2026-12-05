#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

typedef struct {
    char path[640];
    char name[128];
    char artist[64];
    char album[64];
    uint32_t duration_ms;
    uint32_t sample_rate;
    uint16_t bits;
    uint8_t channels;
} local_file_t;

int local_media_scan(local_file_t **out);
void local_media_free(local_file_t *list);
void local_media_make_lrc_path(const char *audio_path, char *out, size_t out_len);

/* Embedded metadata helpers.  The cover is written to /sdcard/cache and the
 * returned path can be handed to cover_cache_set_file().  Lyrics are returned
 * as a heap-allocated UTF-8 string owned by the caller. */
bool local_media_extract_cover(const char *audio_path, char *out_path, size_t out_cap);
bool local_media_load_lyrics(const char *audio_path, char **out, size_t *out_len);

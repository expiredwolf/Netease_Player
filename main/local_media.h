#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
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

typedef struct {
    char *lyrics;
    uint8_t *cover;
    size_t cover_len;
} local_metadata_t;

/* Call with the SD volume acquired. The caller owns the returned lyrics
 * and artwork buffers. */
void local_media_load_metadata(const char *path, local_metadata_t *out,
                               bool (*cancel)(void *), void *cancel_user);

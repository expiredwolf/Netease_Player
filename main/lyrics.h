#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

#define LYRIC_LINE_MAX 512

typedef struct {
    uint16_t offset;  /* UTF-8 byte offset in the returned lyric. */
    uint16_t length;
    bool timed;
} lyric_highlight_t;

typedef struct lyric_sheet lyric_sheet_t;

lyric_sheet_t *lyrics_prepare_remote(const char *lrc, const char *yrc);
lyric_sheet_t *lyrics_prepare_text(const char *text, uint32_t duration_ms);
void lyrics_sheet_free(lyric_sheet_t *sheet);
void lyrics_take(lyric_sheet_t **sheet);
void lyrics_clear(void);
esp_err_t lyrics_load_remote(const char *lrc, const char *yrc);
esp_err_t lyrics_load_file(const char *path);
esp_err_t lyrics_load_text(const char *text, uint32_t duration_ms);
int lyrics_count(void);
const char *lyrics_line(int index);
int lyrics_current(uint32_t pos_ms, char *now, size_t now_len, lyric_highlight_t *highlight);

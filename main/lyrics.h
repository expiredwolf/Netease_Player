#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#pragma once

#define LYRIC_LINE_MAX 512

void lyrics_clear(void);
esp_err_t lyrics_load_remote(const char *lrc, const char *yrc);
esp_err_t lyrics_load_file(const char *path);
esp_err_t lyrics_load_text(const char *text, uint32_t duration_ms);
int lyrics_count(void);
const char *lyrics_line(int index);
int lyrics_current(uint32_t pos_ms, char *now, size_t now_len, char *next, size_t next_len);
int lyrics_word_at(uint32_t pos_ms, int *offset, int *length);

#pragma once

#include <stdbool.h>

typedef enum {
    IME_MODE_PINYIN = 0,
    IME_MODE_SHUANGPIN,
    IME_MODE_K9,
} ime_mode_t;

typedef struct {
    char text[64];
} ime_candidate_t;

void ime_init(void);
int ime_lookup(const char *composition, ime_mode_t mode, bool english,
               ime_candidate_t *out, int max);

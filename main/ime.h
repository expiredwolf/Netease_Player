#pragma once

#include <stdbool.h>

typedef enum {
    IME_MODE_PINYIN = 0,
    IME_MODE_SHUANGPIN,
    IME_MODE_K9,
} ime_mode_t;

typedef struct {
    char text[64];
    char pinyin[64];
} ime_candidate_t;

bool ime_init(void);
bool ime_ready(void);
int ime_lookup(const char *composition, int mode, ime_candidate_t *out, int max);
int ime_assoc(const char *word, ime_candidate_t *out, int max);

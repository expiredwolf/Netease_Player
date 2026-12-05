#include <stdint.h>
#include "esp_err.h"

#pragma once

typedef enum {
    FONT_12 = 0,
    FONT_16 = 1,
} font_size_t;

/* UTF-8 aware text rendering on the SSD1306 framebuffer. */
int  font_text_width(const char *utf8, font_size_t size);
void font_draw_text(int x, int y, const char *utf8, font_size_t size,
                    uint8_t color, int max_width, int scroll_px);
void font_draw_char(int x, int y, uint32_t codepoint, font_size_t size, uint8_t color);
uint32_t font_utf8_next(const char **str);

extern const uint16_t font_cjk_16_count;
extern const uint16_t font_cjk_16_cp[];
extern const uint8_t  font_cjk_16_data[];
extern const uint16_t font_cjk_12_count;
extern const uint16_t font_cjk_12_cp[];
extern const uint8_t  font_cjk_12_data[];
extern const uint8_t  font_ascii_8x16[95][16];
extern const uint8_t  font_ascii_6x12[95][12];

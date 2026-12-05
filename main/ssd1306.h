#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

#define SSD1306_WIDTH   128
#define SSD1306_HEIGHT  64

esp_err_t ssd1306_init(void);
void ssd1306_clear(void);
void ssd1306_fill(uint8_t color);
void ssd1306_draw_pixel(int x, int y, uint8_t color);
void ssd1306_draw_hline(int x, int y, int w, uint8_t color);
void ssd1306_draw_vline(int x, int y, int h, uint8_t color);
void ssd1306_draw_rect(int x, int y, int w, int h, uint8_t color);
void ssd1306_fill_rect(int x, int y, int w, int h, uint8_t color);
void ssd1306_invert_rect(int x, int y, int w, int h);
esp_err_t ssd1306_flush(void);
void ssd1306_set_contrast(uint8_t contrast);
void ssd1306_display_on(bool on);
void ssd1306_debug_dump(void);

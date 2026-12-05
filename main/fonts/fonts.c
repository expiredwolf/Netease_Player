#include "fonts.h"
#include "ssd1306.h"
#include <string.h>

/* ------------------------------------------------------------------ */
/* UTF-8                                                              */
/* ------------------------------------------------------------------ */
uint32_t font_utf8_next(const char **str)
{
    const uint8_t *s = (const uint8_t *)*str;
    uint32_t cp;
    if (s[0] == 0) {
        return 0;
    } else if (s[0] < 0x80) {
        cp = s[0];
        *str += 1;
    } else if ((s[0] & 0xE0) == 0xC0 && s[1]) {
        cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        *str += 2;
    } else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) {
        cp = ((uint32_t)(s[0] & 0x0F) << 12) |
             ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *str += 3;
    } else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((uint32_t)(s[0] & 0x07) << 18) |
             ((uint32_t)(s[1] & 0x3F) << 12) |
             ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *str += 4;
    } else {
        cp = '?';
        *str += 1;
    }
    return cp;
}

static int cjk_index(uint32_t cp, font_size_t size)
{
    const uint16_t *tab = (size == FONT_16) ? font_cjk_16_cp : font_cjk_12_cp;
    int n = (size == FONT_16) ? font_cjk_16_count : font_cjk_12_count;
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (tab[mid] == cp) return mid;
        if (tab[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

int font_text_width(const char *utf8, font_size_t size)
{
    int w = 0;
    while (utf8 && *utf8) {
        const char *before = utf8;
        uint32_t cp = font_utf8_next(&utf8);
        if (cp == 0) break;
        if (cp == '\n') break;
        if (cp < 0x80) {
            w += (size == FONT_16) ? 8 : 6;
        } else if (cp == 0x3000) {
            w += (size == FONT_16) ? 16 : 12;
        } else {
            w += (size == FONT_16) ? 16 : 12;
        }
        if (utf8 == before) break;
    }
    return w;
}

static void draw_cjk_glyph(int x, int y, int idx, font_size_t size, uint8_t color)
{
    int cell = (size == FONT_16) ? 16 : 12;
    int stride = cell * 2;
    const uint8_t *data = (size == FONT_16)
        ? &font_cjk_16_data[idx * stride]
        : &font_cjk_12_data[idx * stride];
    for (int row = 0; row < cell; row++) {
        uint16_t bits = ((uint16_t)data[row * 2] << 8) | data[row * 2 + 1];
        for (int col = 0; col < cell; col++) {
            if (bits & (0x8000u >> col)) {
                ssd1306_draw_pixel(x + col, y + row, color);
            }
        }
    }
}

static void draw_box(int x, int y, int cell, uint8_t color)
{
    for (int i = 2; i < cell - 2; i++) {
        ssd1306_draw_pixel(x + i, y + 3, color);
        ssd1306_draw_pixel(x + i, y + cell - 4, color);
        ssd1306_draw_pixel(x + 3, y + i, color);
        ssd1306_draw_pixel(x + cell - 4, y + i, color);
    }
}

void font_draw_char(int x, int y, uint32_t cp, font_size_t size, uint8_t color)
{
    int cell = (size == FONT_16) ? 16 : 12;
    if (cp == ' ' || cp == 0x3000 || cp == '\t') return;
    if (cp < 0x20) return;

    if (cp >= 0x20 && cp <= 0x7E) {
        int idx = (int)cp - 0x20;
        if (size == FONT_16) {
            const uint8_t *g = font_ascii_8x16[idx];
            for (int row = 0; row < 16; row++) {
                for (int col = 0; col < 8; col++) {
                    if (g[row] & (0x80 >> col)) ssd1306_draw_pixel(x + col, y + row, color);
                }
            }
        } else {
            const uint8_t *g = font_ascii_6x12[idx];
            for (int row = 0; row < 12; row++) {
                for (int col = 0; col < 6; col++) {
                    if (g[row] & (0x20 >> col)) ssd1306_draw_pixel(x + col, y + row, color);
                }
            }
        }
        return;
    }

    int idx = cjk_index(cp, size);
    if (idx >= 0) {
        draw_cjk_glyph(x, y, idx, size, color);
    } else {
        draw_box(x, y, cell, color);
    }
}

/* Draw text at x,y.  scroll_px shifts the string left; max_width clips at
 * x+max_width (pass 0 for no clipping). */
void font_draw_text(int x, int y, const char *utf8, font_size_t size,
                    uint8_t color, int max_width, int scroll_px)
{
    if (!utf8) return;
    int cell = (size == FONT_16) ? 16 : 12;
    int pen = -scroll_px;
    while (*utf8) {
        uint32_t cp = font_utf8_next(&utf8);
        if (cp == 0 || cp == '\n') break;
        int w = (cp < 0x80) ? ((size == FONT_16) ? 8 : 6) : cell;
        if (cp == 0x3000) w = cell;

        if (max_width > 0 && pen + w > max_width) break;
        if (pen + w > 0) {
            font_draw_char(x + pen, y, cp, size, color);
        }
        pen += w;
    }
}

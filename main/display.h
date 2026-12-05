#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#pragma once

esp_err_t display_init(void);
bool display_is_ready(void);
bool display_lvgl_lock(uint32_t timeout_ms);
void display_lvgl_unlock(void);
void display_set_backlight(int percent);
struct _lv_display_t;
struct _lv_display_t *display_get_lvgl(void);

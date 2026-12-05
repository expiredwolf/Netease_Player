#include "app.h"
#include "input.h"
#include "cover_cache.h"

#pragma once

void ui_lvgl_init(void);
void ui_boot_status(const char *text);
void ui_boot_done(void);
void ui_draw(const app_state_t *app);
void ui_keyboard_handle_key(input_key_t key, bool repeat);
bool ui_prepare_cover(cover_image_t *cover, http_cancel_cb_t cancel, void *cancel_user);

#pragma once

#include "http_util.h"

typedef struct {
    uint8_t *data;
    size_t len;
    int width, height;   /* 0 for encoded PNG, otherwise packed RGB888 */
    uint32_t accent;
    bool prepared;       /* data contains the RGB565 backdrop and thumbnail */
} cover_image_t;

esp_err_t cover_cache_fetch(const char *url, http_response_t *image,
                            http_cancel_cb_t cancel, void *cancel_user);
void cover_prepare(cover_image_t *image, http_cancel_cb_t cancel, void *cancel_user);
/* On success the cache moves the image, clearing the caller's descriptor. */
bool cover_cache_take_image(cover_image_t *image);
const cover_image_t *cover_cache_image(void);
unsigned cover_cache_generation(void);
void cover_cache_clear(void);

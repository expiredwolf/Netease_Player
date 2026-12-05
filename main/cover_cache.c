#include "cover_cache.h"
#include "board.h"
#include "http_util.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "libs/tjpgd/tjpgd.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "cover";
static cover_image_t s_image;
static unsigned s_generation;

esp_err_t cover_cache_fetch(const char *url, http_response_t *image,
                            http_cancel_cb_t cancel, void *cancel_user)
{
    if (!url || !url[0]) return ESP_ERR_INVALID_ARG;
    char full[TRACK_COVER_LEN + 24];
    int n = snprintf(full, sizeof(full), "%s%cparam=120y120", url, strchr(url, '?') ? '&' : '?');
    if (n < 0 || n >= sizeof(full)) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = http_request_cancelable(full, NULL, NULL, NULL, image, 512 * 1024, cancel, cancel_user);
    return err == ESP_OK && image->status != 200 ? ESP_ERR_INVALID_RESPONSE : err;
}

typedef struct {
    const uint8_t *data;
    size_t len, read;
    uint8_t *rgb;
    int w, h, src_w, src_h;
    int64_t yield_at;
    http_cancel_cb_t cancel;
    void *cancel_user;
} jpeg_decode_t;

static size_t read_jpeg(JDEC *jd, uint8_t *buf, size_t n)
{
    jpeg_decode_t *ctx = jd->device;
    size_t avail = ctx->len - ctx->read;
    if (n > avail) n = avail;
    if (buf) memcpy(buf, ctx->data + ctx->read, n);
    ctx->read += n;
    return n;
}

static int copy_jpeg_block(JDEC *jd, void *bitmap, JRECT *rect)
{
    jpeg_decode_t *ctx = jd->device;
    int64_t now = esp_timer_get_time();
    if (now >= ctx->yield_at) {
        if (ctx->cancel && ctx->cancel(ctx->cancel_user)) return 0;
        vTaskDelay(1);
        ctx->yield_at = now + 10000;
    }
    /* Sample only the output pixels that land in this JPEG block. */
    int stride = (rect->right - rect->left + 1) * 3;
    int x0 = (rect->left * ctx->w + ctx->src_w - 1) / ctx->src_w;
    int x1 = ((rect->right + 1) * ctx->w + ctx->src_w - 1) / ctx->src_w;
    int y0 = (rect->top * ctx->h + ctx->src_h - 1) / ctx->src_h;
    int y1 = ((rect->bottom + 1) * ctx->h + ctx->src_h - 1) / ctx->src_h;
    const uint8_t *src = bitmap;
    for (int y = y0; y < y1; y++) {
        int sy = y * ctx->src_h / ctx->h - rect->top;
        for (int x = x0; x < x1; x++) {
            int sx = x * ctx->src_w / ctx->w - rect->left;
            const uint8_t *s = src + (size_t)sy * stride + sx * 3;
            uint8_t *d = ctx->rgb + ((size_t)y * ctx->w + x) * 3;
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
        }
    }
    return 1;
}

void cover_prepare(cover_image_t *image, http_cancel_cb_t cancel, void *cancel_user)
{
    if (!image->data) return;
    if (image->len >= 24 && memcmp(image->data, "\x89PNG\r\n\x1a\n", 8) == 0) return;
    bool jpeg = image->len >= 3 && memcmp(image->data, "\xff\xd8\xff", 3) == 0;
    uint8_t *work = jpeg ? heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    if (jpeg && !work) work = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    jpeg_decode_t ctx = {
        .data = image->data, .len = image->len, .cancel = cancel, .cancel_user = cancel_user,
    };
    JDEC jd;
    JRESULT result = work ? jd_prepare(&jd, read_jpeg, work, 4096, &ctx) : JDR_MEM1;
    size_t bytes = 0;
    if (result == JDR_OK && jd.width && jd.height && (uint32_t)jd.width * jd.height <= 32u * 1024 * 1024) {
        ctx.src_w = jd.width;
        ctx.src_h = jd.height;
        ctx.w = jd.width > 512 ? 512 : jd.width;
        ctx.h = jd.height > 512 ? 512 : jd.height;
        bytes = (size_t)ctx.w * ctx.h * 3;
        ctx.rgb = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        result = ctx.rgb ? jd_decomp(&jd, copy_jpeg_block, 0) : JDR_MEM1;
    } else {
        result = JDR_FMT1;
    }
    heap_caps_free(work);
    heap_caps_free(image->data);
    *image = (cover_image_t){0};
    if (result == JDR_OK) {
        *image = (cover_image_t){.data = ctx.rgb, .len = bytes, .width = ctx.w, .height = ctx.h};
        ESP_LOGI(TAG, "JPEG %ux%u -> %dx%d", (unsigned)jd.width, (unsigned)jd.height, ctx.w, ctx.h);
    } else {
        heap_caps_free(ctx.rgb);
    }
}

bool cover_cache_take_image(cover_image_t *image)
{
    if (!image->data || !image->prepared) return false;
    cover_cache_clear();
    s_image = *image;
    *image = (cover_image_t){0};
    return true;
}

const cover_image_t *cover_cache_image(void)
{
    return s_image.data ? &s_image : NULL;
}

unsigned cover_cache_generation(void)
{
    return s_generation;
}

void cover_cache_clear(void)
{
    heap_caps_free(s_image.data);
    s_image = (cover_image_t){0};
    s_generation++;
}

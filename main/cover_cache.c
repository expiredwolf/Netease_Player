#include "cover_cache.h"
#include "board.h"
#include "http_util.h"
#include "sd_card.h"
#include "esp_log.h"
#include "sys/stat.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "cover";
static char s_path[640];
static uint32_t s_seq;

static void drop_old_cache(void)
{
    if (s_path[0] && strstr(s_path, "/cache/cover_") != NULL) remove(s_path);
    s_path[0] = 0;
}

static void make_cache_dir(void)
{
    mkdir(SD_MOUNT_POINT "/cache", 0775);
}

const char *cover_cache_fetch(const char *url)
{
    drop_old_cache();
    if (!url || !url[0] || !sd_card_is_mounted()) return NULL;
    make_cache_dir();

    char candidates[2][896];
    int n = 0;
    if (strncmp(url, "https://", 8) == 0 && strstr(url, "music.126.net")) {
        snprintf(candidates[n++], sizeof(candidates[0]), "http://%s", url + 8);
        snprintf(candidates[n++], sizeof(candidates[0]), "%s", url);
    } else {
        snprintf(candidates[n++], sizeof(candidates[0]), "%s", url);
    }

    http_response_t r;
    bool got = false;
    for (int i = 0; i < n && !got; i++) {
        const char *base = candidates[i];
        char full[1024];
        if (strchr(base, '?')) {
            snprintf(full, sizeof(full), "%.760s&param=120y120", base);
        } else {
            snprintf(full, sizeof(full), "%.760s?param=120y120", base);
        }
        memset(&r, 0, sizeof(r));
        esp_err_t err = http_request(full, NULL, NULL, NULL, &r, 512 * 1024);
        if (err == ESP_OK && r.status == 200 && r.data && r.len > 0) {
            got = true;
        } else {
            ESP_LOGW(TAG, "cover fetch try %d failed: %s status=%d len=%u",
                     i + 1, esp_err_to_name(err), r.status, (unsigned)r.len);
            http_response_free(&r);
        }
    }
    if (!got) return NULL;

    const char *ext = "jpg";
    if (r.len >= 8 && (uint8_t)r.data[0] == 0x89 && (uint8_t)r.data[1] == 'P' &&
        (uint8_t)r.data[2] == 'N' && (uint8_t)r.data[3] == 'G') {
        ext = "png";   /* NetEase's "jpg" URLs actually return PNG */
    }
    snprintf(s_path, sizeof(s_path), "%s/cache/cover_%lu.%s",
             SD_MOUNT_POINT, (unsigned long)++s_seq, ext);
    FILE *f = fopen(s_path, "wb");
    if (!f) {
        http_response_free(&r);
        s_path[0] = 0;
        return NULL;
    }
    size_t expect = r.len;
    size_t written = fwrite(r.data, 1, r.len, f);
    fclose(f);
    ESP_LOGI(TAG, "cover cached (%u bytes) -> %s", (unsigned)written, s_path);
    http_response_free(&r);
    if (written != expect) {
        remove(s_path);
        s_path[0] = 0;
        return NULL;
    }
    return s_path;
}

void cover_cache_set_file(const char *path)
{
    drop_old_cache();
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        snprintf(s_path, sizeof(s_path), "%s", path);
        ESP_LOGI(TAG, "local cover: %s", s_path);
    } else {
        ESP_LOGW(TAG, "local cover missing: %s", path);
    }
}

const char *cover_cache_path(void)
{
    return s_path[0] ? s_path : NULL;
}

void cover_cache_clear(void)
{
    drop_old_cache();
}

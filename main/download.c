#include "download.h"
#include "board.h"
#include "netease.h"
#include "http_util.h"
#include "sd_card.h"
#include "config_store.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <inttypes.h>

static const char *TAG = "download";

typedef enum { DL_IDLE = 0, DL_RUNNING, DL_DONE, DL_ERROR } dl_state_t;

static volatile dl_state_t s_state = DL_IDLE;
static volatile int s_progress;
static char s_status[128];
static SemaphoreHandle_t s_lock;
static ne_track_t s_track;
static int s_quality;

static void set_status(const char *text, int progress)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_status, sizeof(s_status), "%s", text ? text : "");
    s_progress = progress;
    if (s_lock) xSemaphoreGive(s_lock);
}

static void sanitize(char *s)
{
    for (; *s; s++) {
        if (*s == '/' || *s == '\\' || *s == ':' || *s == '*' ||
            *s == '?' || *s == '"' || *s == '<' || *s == '>' || *s == '|')
            *s = '_';
    }
}

static esp_err_t http_to_file(const char *url, const char *path, int *percent, int base)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 15000,
        .buffer_size = 8192,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = false,
        .max_redirection_count = 6,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_FAIL;
    esp_http_client_set_header(c, "User-Agent",
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36");
    esp_http_client_set_header(c, "Referer", "https://music.163.com/");

    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(c);
        return err;
    }
    int64_t total = esp_http_client_fetch_headers(c);
    int status = esp_http_client_get_status_code(c);
    if (status != 200) {
        ESP_LOGE(TAG, "HTTP %d for %s", status, url);
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return ESP_FAIL;
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return ESP_FAIL;
    }
    uint8_t *buf = heap_caps_malloc(16 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        fclose(f);
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return ESP_ERR_NO_MEM;
    }
    int64_t got = 0;
    int zero = 0;
    for (;;) {
        int n = esp_http_client_read(c, (char *)buf, 16 * 1024);
        if (n > 0) {
            if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
                err = ESP_FAIL;
                break;
            }
            got += n;
            zero = 0;
            if (total > 0 && percent) {
                *percent = base + (int)((got * 100) / total) * (100 - base) / 100;
            }
        } else if (n == 0) {
            if (esp_http_client_is_complete_data_received(c)) break;
            if (++zero > 100) { err = ESP_ERR_TIMEOUT; break; }
            vTaskDelay(pdMS_TO_TICKS(20));
        } else {
            err = ESP_FAIL;
            break;
        }
    }
    heap_caps_free(buf);
    fclose(f);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return err;
}

static size_t syncsafe(uint8_t out[4], uint32_t v)
{
    out[0] = (uint8_t)((v >> 21) & 0x7F);
    out[1] = (uint8_t)((v >> 14) & 0x7F);
    out[2] = (uint8_t)((v >> 7) & 0x7F);
    out[3] = (uint8_t)(v & 0x7F);
    return 4;
}

static uint8_t *id3_frame(uint8_t *p, const char *id, const uint8_t *body, size_t len)
{
    memcpy(p, id, 4);
    syncsafe(p + 4, (uint32_t)len);
    p[8] = 0;
    p[9] = 0;
    memcpy(p + 10, body, len);
    return p + 10 + len;
}

static esp_err_t write_mp3_tagged(const char *part, const char *final,
                                  const ne_track_t *t, const char *lyrics,
                                  const uint8_t *cover, size_t cover_len)
{
    FILE *in = fopen(part, "rb");
    if (!in) return ESP_FAIL;
    uint8_t head[10];
    long audio_off = 0;
    if (fread(head, 1, 10, in) == 10 && memcmp(head, "ID3", 3) == 0) {
        audio_off = 10 + ((head[6] & 0x7F) << 21) + ((head[7] & 0x7F) << 14) +
                    ((head[8] & 0x7F) << 7) + (head[9] & 0x7F);
    }
    fseek(in, audio_off, SEEK_SET);

    size_t cap = 1024 + (lyrics ? strlen(lyrics) : 0) + cover_len;
    uint8_t *frames = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frames) { fclose(in); return ESP_ERR_NO_MEM; }
    uint8_t *p = frames;

    char body[512];
    body[0] = 3;
    snprintf((char *)body + 1, sizeof(body) - 1, "%s", t->name);
    p = id3_frame(p, "TIT2", (const uint8_t *)body, strlen((char *)body + 1) + 2);
    body[0] = 3;
    snprintf((char *)body + 1, sizeof(body) - 1, "%s", t->artist);
    p = id3_frame(p, "TPE1", (const uint8_t *)body, strlen((char *)body + 1) + 2);
    body[0] = 3;
    snprintf((char *)body + 1, sizeof(body) - 1, "%s", t->album);
    p = id3_frame(p, "TALB", (const uint8_t *)body, strlen((char *)body + 1) + 2);

    if (lyrics && lyrics[0]) {
        size_t n = strlen(lyrics);
        uint8_t *b = heap_caps_malloc(n + 8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (b) {
            b[0] = 3;
            memcpy(b + 1, "chi", 3);
            b[4] = 0;
            memcpy(b + 5, lyrics, n);
            p = id3_frame(p, "USLT", b, n + 5);
            heap_caps_free(b);
        }
    }
    if (cover && cover_len) {
        size_t n = cover_len + 32;
        uint8_t *b = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (b) {
            size_t o = 0;
            b[o++] = 3;
            memcpy(b + o, "image/jpeg", 11); o += 11;
            b[o++] = 0;
            b[o++] = 3;
            b[o++] = 0;
            memcpy(b + o, cover, cover_len); o += cover_len;
            p = id3_frame(p, "APIC", b, o);
            heap_caps_free(b);
        }
    }

    size_t flen = (size_t)(p - frames);
    FILE *out = fopen(final, "wb");
    if (!out) { heap_caps_free(frames); fclose(in); return ESP_FAIL; }
    uint8_t hdr[10] = {'I', 'D', '3', 4, 0, 0};
    syncsafe(hdr + 6, (uint32_t)flen);
    fwrite(hdr, 1, 10, out);
    fwrite(frames, 1, flen, out);
    heap_caps_free(frames);

    uint8_t *buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { fclose(in); fclose(out); return ESP_ERR_NO_MEM; }
    size_t n;
    while ((n = fread(buf, 1, 16384, in)) > 0) fwrite(buf, 1, n, out);
    heap_caps_free(buf);
    fclose(in);
    fclose(out);
    return ESP_OK;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (v >> 24) & 0xFF; p[1] = (v >> 16) & 0xFF; p[2] = (v >> 8) & 0xFF; p[3] = v & 0xFF;
}

static bool jpeg_dimensions(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h)
{
    if (!d || n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    size_t i = 2;
    while (i + 9 < n) {
        if (d[i] != 0xFF) { i++; continue; }
        uint8_t m = d[i + 1];
        i += 2;
        if (m == 0xD8 || m == 0xD9 || (m >= 0xD0 && m <= 0xD7)) continue;
        if (i + 2 > n) break;
        size_t len = ((size_t)d[i] << 8) | d[i + 1];
        if (len < 2 || i + len > n) break;
        if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) ||
            (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
            if (len >= 7) {
                *h = ((uint32_t)d[i + 3] << 8) | d[i + 4];
                *w = ((uint32_t)d[i + 5] << 8) | d[i + 6];
                return *w && *h;
            }
        }
        i += len;
    }
    return false;
}

static esp_err_t write_flac_tagged(const char *part, const char *final,
                                   const ne_track_t *t, const char *lyrics,
                                   const uint8_t *cover, size_t cover_len)
{
    FILE *in = fopen(part, "rb");
    if (!in) return ESP_FAIL;
    uint8_t magic[4];
    if (fread(magic, 1, 4, in) != 4 || memcmp(magic, "fLaC", 4) != 0) {
        fclose(in);
        return ESP_FAIL;
    }
    uint8_t streaminfo[34];
    bool have_info = false;
    long audio_off = 4;
    for (;;) {
        uint8_t h[4];
        if (fread(h, 1, 4, in) != 4) break;
        uint32_t len = ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        long next = ftell(in) + len;
        if ((h[0] & 0x7F) == 0 && len == 34) {
            fread(streaminfo, 1, 34, in);
            have_info = true;
        } else {
            fseek(in, len, SEEK_CUR);
        }
        audio_off = next;
        if (h[0] & 0x80) break;
    }
    if (!have_info) { fclose(in); return ESP_FAIL; }
    fseek(in, audio_off, SEEK_SET);

    /* Vorbis comment */
    char comments[5][512];
    int nc = 0;
    snprintf(comments[nc++], 512, "TITLE=%s", t->name);
    snprintf(comments[nc++], 512, "ARTIST=%s", t->artist);
    snprintf(comments[nc++], 512, "ALBUM=%s", t->album);
    snprintf(comments[nc++], 512, "ENCODER=Netease_Player");
    char *lrc_comment = NULL;
    if (lyrics && lyrics[0]) {
        size_t ln = strlen(lyrics) + 8;
        lrc_comment = heap_caps_malloc(ln, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (lrc_comment) snprintf(lrc_comment, ln, "LYRICS=%s", lyrics);
    }
    const char *vendor = "Netease_Player";
    size_t vn = strlen(vendor);
    size_t vlen = 4 + vn + 4;
    for (int i = 0; i < nc; i++) vlen += 4 + strlen(comments[i]);
    if (lrc_comment) vlen += 4 + strlen(lrc_comment);
    uint8_t *vc = heap_caps_malloc(vlen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!vc) { if (lrc_comment) heap_caps_free(lrc_comment); fclose(in); return ESP_ERR_NO_MEM; }
    uint8_t *q = vc;
    put_le32(q, (uint32_t)vn); q += 4;
    memcpy(q, vendor, vn); q += vn;
    put_le32(q, (uint32_t)(nc + (lrc_comment ? 1 : 0))); q += 4;
    for (int i = 0; i < nc; i++) {
        uint32_t l = strlen(comments[i]);
        put_le32(q, l); q += 4;
        memcpy(q, comments[i], l); q += l;
    }
    if (lrc_comment) {
        uint32_t l = strlen(lrc_comment);
        put_le32(q, l); q += 4;
        memcpy(q, lrc_comment, l); q += l;
    }

    size_t plen = 0;
    if (cover && cover_len) plen = 4 + 4 + 10 + 4 + 4 + 4 + 4 + 4 + 4 + cover_len;
    FILE *out = fopen(final, "wb");
    if (!out) { heap_caps_free(vc); fclose(in); return ESP_FAIL; }
    fwrite("fLaC", 1, 4, out);
    uint8_t bh[4] = {0, 0, 0, 34};
    fwrite(bh, 1, 4, out);
    fwrite(streaminfo, 1, 34, out);

    uint8_t h4[4];
    h4[0] = (uint8_t)(cover && cover_len ? 0x04 : 0x84);
    h4[1] = (uint8_t)((vlen >> 16) & 0xFF);
    h4[2] = (uint8_t)((vlen >> 8) & 0xFF);
    h4[3] = (uint8_t)(vlen & 0xFF);
    fwrite(h4, 1, 4, out);
    fwrite(vc, 1, vlen, out);
    heap_caps_free(vc);
    if (lrc_comment) heap_caps_free(lrc_comment);

    if (cover && cover_len) {
        uint8_t ph[4] = {0x86, (uint8_t)((plen >> 16) & 0xFF),
                        (uint8_t)((plen >> 8) & 0xFF), (uint8_t)(plen & 0xFF)};
        fwrite(ph, 1, 4, out);
        uint8_t b4[4];
        put_be32(b4, 3); fwrite(b4, 1, 4, out);
        put_be32(b4, 10); fwrite(b4, 1, 4, out);
        fwrite("image/jpeg", 1, 10, out);
        put_be32(b4, 0); fwrite(b4, 1, 4, out);
        uint32_t iw = 0, ih = 0;
        jpeg_dimensions(cover, cover_len, &iw, &ih);
        put_be32(b4, iw); fwrite(b4, 1, 4, out);
        put_be32(b4, ih); fwrite(b4, 1, 4, out);
        put_be32(b4, 24); fwrite(b4, 1, 4, out);
        put_be32(b4, 0); fwrite(b4, 1, 4, out);
        put_be32(b4, (uint32_t)cover_len); fwrite(b4, 1, 4, out);
        fwrite(cover, 1, cover_len, out);
    }

    uint8_t *buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { fclose(in); fclose(out); return ESP_ERR_NO_MEM; }
    size_t n;
    while ((n = fread(buf, 1, 16384, in)) > 0) fwrite(buf, 1, n, out);
    heap_caps_free(buf);
    fclose(in);
    fclose(out);
    return ESP_OK;
}

static void download_task(void *arg)
{
    ne_track_t *t = (ne_track_t *)arg;
    char base[256];
    snprintf(base, sizeof(base), "%s - %s", t->artist, t->name);
    sanitize(base);
    if (!base[0]) snprintf(base, sizeof(base), "%lld", (long long)t->id);

    ne_song_url_t su;
    const char *level = config_quality_level(s_quality);
    set_status("获取播放地址…", 5);
    if (ne_get_song_url(t->id, level, &su) != ESP_OK) {
        set_status(ne_last_error(), 0);
        s_state = DL_ERROR;
        vTaskDelete(NULL);
        return;
    }
    const char *ext = strcasecmp(su.type, "flac") == 0 ? "flac" : "mp3";
    char part[640], final[640], lrc_path[640], cover_path[640];
    snprintf(part, sizeof(part), "%s/%s.part", SD_MUSIC_DIR, base);
    snprintf(final, sizeof(final), "%s/%s.%s", SD_MUSIC_DIR, base, ext);
    snprintf(lrc_path, sizeof(lrc_path), "%s/%s.lrc", SD_MUSIC_DIR, base);
    snprintf(cover_path, sizeof(cover_path), "%s/%s.jpg", SD_MUSIC_DIR, base);

    set_status("下载音频…", 10);
    int pct = 10;
    if (http_to_file(su.url, part, &pct, 10) != ESP_OK) {
        remove(part);
        set_status("音频下载失败", 0);
        s_state = DL_ERROR;
        vTaskDelete(NULL);
        return;
    }

    set_status("获取歌词…", 84);
    ne_lyric_t lyr;
    memset(&lyr, 0, sizeof(lyr));
    ne_fetch_lyric(t->id, &lyr);
    if (lyr.lrc && lyr.lrc[0]) {
        FILE *f = fopen(lrc_path, "wb");
        if (f) {
            fwrite(lyr.lrc, 1, strlen(lyr.lrc), f);
            fclose(f);
        }
    }

    uint8_t *cover = NULL;
    size_t cover_len = 0;
    if (t->cover_url[0]) {
        set_status("获取封面…", 88);
        http_response_t r;
        if (http_request(t->cover_url, NULL, NULL, NULL, &r, 1024 * 1024) == ESP_OK &&
            r.status == 200 && r.data && r.len > 0) {
            cover = (uint8_t *)r.data;
            cover_len = r.len;
            r.data = NULL; /* transfer ownership */
            FILE *f = fopen(cover_path, "wb");
            if (f) { fwrite(cover, 1, cover_len, f); fclose(f); }
        }
        http_response_free(&r);
    }

    set_status("写入标签…", 92);
    esp_err_t werr = (ext[0] == 'f')
        ? write_flac_tagged(part, final, t, lyr.lrc, cover, cover_len)
        : write_mp3_tagged(part, final, t, lyr.lrc, cover, cover_len);
    remove(part);
    if (cover) heap_caps_free(cover);
    ne_lyric_free(&lyr);

    if (werr == ESP_OK) {
        set_status("下载完成", 100);
        s_state = DL_DONE;
        ESP_LOGI(TAG, "saved %s", final);
    } else {
        set_status("写入标签失败", 0);
        s_state = DL_ERROR;
    }
    vTaskDelete(NULL);
}

bool download_start(const ne_track_t *track, int quality)
{
    if (!track || !sd_card_is_mounted()) return false;
    if (s_state == DL_RUNNING) return false;
    s_track = *track;
    s_quality = quality;
    s_state = DL_RUNNING;
    s_progress = 0;
    set_status("准备下载…", 0);
    BaseType_t ok = xTaskCreatePinnedToCore(download_task, "download", 14336,
                                            &s_track, 4, NULL, 0);
    if (ok != pdPASS) {
        s_state = DL_ERROR;
        set_status("下载任务创建失败", 0);
        return false;
    }
    return true;
}

bool download_busy(void) { return s_state == DL_RUNNING; }
int download_progress(void) { return s_progress; }
const char *download_status(void) { return s_status; }

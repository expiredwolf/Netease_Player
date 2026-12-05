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
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

static const char *TAG = "download";

typedef enum { DL_IDLE = 0, DL_RUNNING, DL_DONE, DL_ERROR } dl_state_t;

static atomic_int s_state = DL_IDLE;
static atomic_int s_progress;
static char s_status[128];
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static ne_track_t s_track;
static int s_quality;

static void set_status(const char *text, int progress)
{
    size_t len = strnlen(text, sizeof(s_status) - 1);
    portENTER_CRITICAL(&s_status_lock);
    memcpy(s_status, text, len);
    s_status[len] = '\0';
    portEXIT_CRITICAL(&s_status_lock);
    atomic_store(&s_progress, progress);
}

static void sanitize(char *s)
{
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || *s == '/' || *s == '\\' || *s == ':' || *s == '*' ||
            *s == '?' || *s == '"' || *s == '<' || *s == '>' || *s == '|')
            *s = '_';
    }
}

static esp_err_t http_to_file(const char *url, const char *path)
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
        ESP_LOGE(TAG, "audio download: HTTP %d", status);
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
            if (total > 0) {
                int progress = 10 + (int)((got * 72) / total);
                atomic_store(&s_progress, progress > 82 ? 82 : progress);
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
    if (fclose(f) != 0 || got == 0 || (total > 0 && total != got)) err = ESP_FAIL;
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return err;
}

/* Flush and publish only complete files. All callers use a sibling temp file. */
static bool publish_file(FILE *out, const char *temp, const char *final, bool complete)
{
    if (fclose(out) != 0) complete = false;
    if (complete && rename(temp, final) == 0) return true;
    remove(temp);
    return false;
}

static bool copy_audio(FILE *in, FILE *out)
{
    uint8_t *buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    bool copied = false;
    size_t n;
    while ((n = fread(buf, 1, 16384, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) break;
        copied = true;
    }
    bool complete = copied && feof(in) && !ferror(in) && !ferror(out);
    heap_caps_free(buf);
    return complete;
}

static bool write_sidecar(const char *path, const void *data, size_t len)
{
    char temp[640];
    int n = snprintf(temp, sizeof(temp), "%s.part", path);
    if (n < 0 || n >= sizeof(temp)) return false;
    FILE *f = fopen(temp, "wb");
    if (!f) return false;
    bool complete = fwrite(data, 1, len, f) == len;
    return publish_file(f, temp, path, complete);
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

static esp_err_t write_mp3_tagged(const char *part, const char *temp, const char *final,
                                   const ne_track_t *t, const char *lyrics,
                                   const uint8_t *cover, size_t cover_len, const char *mime)
{
    FILE *in = fopen(part, "rb");
    if (!in) return ESP_FAIL;
    uint8_t head[10];
    long audio_off = 0;
    if (fread(head, 1, 10, in) == 10 && memcmp(head, "ID3", 3) == 0) {
        audio_off = 10 + ((head[6] & 0x7F) << 21) + ((head[7] & 0x7F) << 14) +
                    ((head[8] & 0x7F) << 7) + (head[9] & 0x7F);
    }
    if (fseek(in, audio_off, SEEK_SET) != 0) { fclose(in); return ESP_FAIL; }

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
            size_t mime_len = strlen(mime) + 1;
            memcpy(b + o, mime, mime_len); o += mime_len;
            b[o++] = 3;
            b[o++] = 0;
            memcpy(b + o, cover, cover_len); o += cover_len;
            p = id3_frame(p, "APIC", b, o);
            heap_caps_free(b);
        }
    }

    size_t flen = (size_t)(p - frames);
    FILE *out = fopen(temp, "wb");
    if (!out) { heap_caps_free(frames); fclose(in); return ESP_FAIL; }
    uint8_t hdr[10] = {'I', 'D', '3', 4, 0, 0};
    syncsafe(hdr + 6, (uint32_t)flen);
    bool tags_ok = fwrite(hdr, 1, sizeof(hdr), out) == sizeof(hdr) &&
                   fwrite(frames, 1, flen, out) == flen;
    heap_caps_free(frames);

    bool complete = tags_ok && copy_audio(in, out);
    fclose(in);
    return publish_file(out, temp, final, complete) ? ESP_OK : ESP_FAIL;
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

static esp_err_t write_flac_tagged(const char *part, const char *temp, const char *final,
                                    const ne_track_t *t, const char *lyrics,
                                    const uint8_t *cover, size_t cover_len, const char *mime,
                                    uint32_t iw, uint32_t ih)
{
    FILE *in = fopen(part, "rb");
    if (!in) return ESP_FAIL;
    uint8_t magic[4];
    if (fread(magic, 1, 4, in) != 4 || memcmp(magic, "fLaC", 4) != 0) {
        fclose(in);
        return ESP_FAIL;
    }
    uint8_t streaminfo[34];
    uint8_t first[4];
    if (fread(first, 1, sizeof(first), in) != sizeof(first) ||
        (first[0] & 0x7f) != 0 || first[1] != 0 || first[2] != 0 || first[3] != 34 ||
        fread(streaminfo, 1, sizeof(streaminfo), in) != sizeof(streaminfo)) {
        fclose(in);
        return ESP_FAIL;
    }
    uint8_t flags = first[0];
    while (!(flags & 0x80)) {
        uint8_t h[4];
        if (fread(h, 1, sizeof(h), in) != sizeof(h) ||
            fseek(in, ((long)h[1] << 16) | ((long)h[2] << 8) | h[3], SEEK_CUR) != 0) {
            fclose(in);
            return ESP_FAIL;
        }
        flags = h[0];
    }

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

    size_t mime_len = cover ? strlen(mime) : 0;
    size_t plen = 32 + mime_len + cover_len;
    FILE *out = fopen(temp, "wb");
    if (!out) {
        heap_caps_free(lrc_comment);
        heap_caps_free(vc);
        fclose(in);
        return ESP_FAIL;
    }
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
        put_be32(b4, mime_len); fwrite(b4, 1, 4, out);
        fwrite(mime, 1, mime_len, out);
        put_be32(b4, 0); fwrite(b4, 1, 4, out);
        put_be32(b4, iw); fwrite(b4, 1, 4, out);
        put_be32(b4, ih); fwrite(b4, 1, 4, out);
        put_be32(b4, 24); fwrite(b4, 1, 4, out);
        put_be32(b4, 0); fwrite(b4, 1, 4, out);
        put_be32(b4, (uint32_t)cover_len); fwrite(b4, 1, 4, out);
        fwrite(cover, 1, cover_len, out);
    }

    bool complete = !ferror(out) && copy_audio(in, out);
    fclose(in);
    return publish_file(out, temp, final, complete) ? ESP_OK : ESP_FAIL;
}

static void download_task(void *arg)
{
    ne_track_t *t = (ne_track_t *)arg;
    char base[256];
    const char *level = config_quality_level(s_quality);
    snprintf(base, sizeof(base), "%s - %s [%lld-%s]", t->artist, t->name, (long long)t->id, level);
    sanitize(base);
    if (!base[0]) snprintf(base, sizeof(base), "%lld", (long long)t->id);

    ne_song_url_t su;
    set_status("获取播放地址…", 5);
    if (ne_get_song_url(t->id, level, &su) != ESP_OK) {
        set_status(ne_last_error(), 0);
        s_state = DL_ERROR;
        vTaskDelete(NULL);
        return;
    }
    const char *ext = strcasecmp(su.type, "flac") == 0 ? "flac" : "mp3";
    char part[640], tagged[640], final[640];
    snprintf(part, sizeof(part), "%s/%s.audio.part", SD_MUSIC_DIR, base);
    snprintf(tagged, sizeof(tagged), "%s/%s.tags.part", SD_MUSIC_DIR, base);
    snprintf(final, sizeof(final), "%s/%s.%s", SD_MUSIC_DIR, base, ext);
    FILE *existing = fopen(final, "rb");
    if (existing) {
        fclose(existing);
        set_status("歌曲已下载", 100);
        s_state = DL_DONE;
        vTaskDelete(NULL);
        return;
    }

    set_status("下载音频…", 10);
    if (http_to_file(su.url, part) != ESP_OK) {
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
    uint8_t *cover = NULL;
    size_t cover_len = 0;
    const char *mime = NULL;
    uint32_t iw = 0, ih = 0;
    if (t->cover_url[0]) {
        set_status("获取封面…", 88);
        http_response_t r;
        if (http_request(t->cover_url, NULL, NULL, NULL, &r, 1024 * 1024) == ESP_OK &&
            r.status == 200 && r.data && r.len > 0) {
            const uint8_t *image = (const uint8_t *)r.data;
            if (jpeg_dimensions(image, r.len, &iw, &ih)) {
                mime = "image/jpeg";
            } else if (r.len >= 24 && memcmp(image, "\x89PNG\r\n\x1a\n", 8) == 0 &&
                       memcmp(image + 12, "IHDR", 4) == 0) {
                iw = ((uint32_t)image[16] << 24) | ((uint32_t)image[17] << 16) |
                     ((uint32_t)image[18] << 8) | image[19];
                ih = ((uint32_t)image[20] << 24) | ((uint32_t)image[21] << 16) |
                     ((uint32_t)image[22] << 8) | image[23];
                if (iw > 0 && ih > 0 && iw <= 8192 && ih <= 8192) mime = "image/png";
            }
            if (mime) {
                cover = (uint8_t *)r.data;
                cover_len = r.len;
                r.data = NULL;
            }
        }
        http_response_free(&r);
    }

    set_status("写入标签…", 92);
    esp_err_t werr = (ext[0] == 'f')
        ? write_flac_tagged(part, tagged, final, t, lyr.lrc, cover, cover_len, mime, iw, ih)
        : write_mp3_tagged(part, tagged, final, t, lyr.lrc, cover, cover_len, mime);
    remove(part);

    if (werr == ESP_OK) {
        bool extras_ok = true;
        char sidecar[640];
        if (lyr.lrc && lyr.lrc[0]) {
            snprintf(sidecar, sizeof(sidecar), "%s/%s.lrc", SD_MUSIC_DIR, base);
            extras_ok = write_sidecar(sidecar, lyr.lrc, strlen(lyr.lrc));
        }
        if (cover) {
            snprintf(sidecar, sizeof(sidecar), "%s/%s.%s", SD_MUSIC_DIR, base,
                     strcmp(mime, "image/png") == 0 ? "png" : "jpg");
            if (!write_sidecar(sidecar, cover, cover_len)) extras_ok = false;
        }
        set_status(extras_ok ? "下载完成" : "音频已保存，附加文件写入失败", 100);
        ESP_LOGI(TAG, "saved %s", final);
    } else {
        set_status("写入标签失败", 0);
    }
    heap_caps_free(cover);
    ne_lyric_free(&lyr);
    atomic_store(&s_state, werr == ESP_OK ? DL_DONE : DL_ERROR);
    vTaskDelete(NULL);
}

bool download_start(const ne_track_t *track, int quality)
{
    if (!track || track->id <= 0 || !sd_card_is_mounted()) return false;
    int state = atomic_load(&s_state);
    if (state == DL_RUNNING || !atomic_compare_exchange_strong(&s_state, &state, DL_RUNNING)) {
        return false;
    }
    s_track = *track;
    s_quality = quality;
    set_status("准备下载…", 0);
    BaseType_t ok = xTaskCreatePinnedToCore(download_task, "download", 14336,
                                            &s_track, 4, NULL, 0);
    if (ok != pdPASS) {
        set_status("下载任务创建失败", 0);
        s_state = DL_ERROR;
        return false;
    }
    return true;
}

bool download_busy(void) { return s_state == DL_RUNNING; }
int download_progress(void) { return s_progress; }
void download_status(char *out, size_t out_len)
{
    if (!out || !out_len) return;
    size_t len = out_len - 1;
    if (len >= sizeof(s_status)) len = sizeof(s_status) - 1;
    portENTER_CRITICAL(&s_status_lock);
    memcpy(out, s_status, len);
    out[len] = '\0';
    portEXIT_CRITICAL(&s_status_lock);
}

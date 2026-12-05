#include "audio_player.h"
#include "board.h"
#include "config_store.h"
#include "netease.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>

static const char *TAG = "player";

/* ------------------------------------------------------------------ */
/* byte ring                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t head;
    size_t tail;
    size_t used;
} byte_ring_t;

static portMUX_TYPE s_ring_lock = portMUX_INITIALIZER_UNLOCKED;

static bool ring_init(byte_ring_t *r, size_t cap)
{
    memset(r, 0, sizeof(*r));
    r->buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->buf) r->buf = malloc(cap);
    if (!r->buf) return false;
    r->cap = cap;
    return true;
}

static void ring_destroy(byte_ring_t *r)
{
    if (r->buf) heap_caps_free(r->buf);
    r->buf = NULL;
    r->used = 0;
}

static size_t ring_space(byte_ring_t *r)
{
    portENTER_CRITICAL(&s_ring_lock);
    size_t n = r->cap - r->used;
    portEXIT_CRITICAL(&s_ring_lock);
    return n;
}

static size_t ring_write(byte_ring_t *r, const uint8_t *src, size_t len)
{
    portENTER_CRITICAL(&s_ring_lock);
    size_t n = r->cap - r->used;
    if (n > len) n = len;
    size_t first = r->cap - r->head;
    if (first > n) first = n;
    memcpy(r->buf + r->head, src, first);
    if (n > first) memcpy(r->buf, src + first, n - first);
    r->head = (r->head + n) % r->cap;
    r->used += n;
    portEXIT_CRITICAL(&s_ring_lock);
    return n;
}

static size_t ring_read(byte_ring_t *r, uint8_t *dst, size_t len)
{
    portENTER_CRITICAL(&s_ring_lock);
    size_t n = r->used;
    if (n > len) n = len;
    size_t first = r->cap - r->tail;
    if (first > n) first = n;
    memcpy(dst, r->buf + r->tail, first);
    if (n > first) memcpy(dst + first, r->buf, n - first);
    r->tail = (r->tail + n) % r->cap;
    r->used -= n;
    portEXIT_CRITICAL(&s_ring_lock);
    return n;
}

static size_t ring_used(byte_ring_t *r)
{
    portENTER_CRITICAL(&s_ring_lock);
    size_t n = r->used;
    portEXIT_CRITICAL(&s_ring_lock);
    return n;
}

static size_t ring_peek(byte_ring_t *r, uint8_t *dst, size_t len)
{
    portENTER_CRITICAL(&s_ring_lock);
    size_t n = r->used;
    if (n > len) n = len;
    size_t first = r->cap - r->tail;
    if (first > n) first = n;
    memcpy(dst, r->buf + r->tail, first);
    if (n > first) memcpy(dst + first, r->buf, n - first);
    portEXIT_CRITICAL(&s_ring_lock);
    return n;
}

/* ------------------------------------------------------------------ */
/* stream session                                                     */
/* ------------------------------------------------------------------ */
typedef struct {
    volatile bool abort;
    volatile bool done;
    volatile bool eof;
    int http_status;
    int64_t content_length;
    char error[96];
    char url[800];
    bool local;
    char path[640];
    byte_ring_t ring;
} stream_session_t;

/* The FLAC parser inside esp_audio_simple_dec has a 512 KB sync-search
 * limit.  Local FLACs with large embedded artwork otherwise fail with
 * "Search overlimited 512000" before the first audio frame.  Feed the
 * decoder a minimal fLaC + STREAMINFO header (last-metadata flag set) and
 * start reading at the first audio frame; the UI still reads the original
 * file separately for cover/lyrics. */
static bool flac_decoder_header(FILE *fp, uint8_t *out, size_t *out_len,
                                long *audio_off)
{
    uint8_t magic[4], bh[4], si[34];
    bool have_si = false;
    if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "fLaC", 4) != 0)
        return false;
    for (;;) {
        if (fread(bh, 1, 4, fp) != 4) return false;
        bool last = (bh[0] & 0x80) != 0;
        int type = bh[0] & 0x7F;
        uint32_t len = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | bh[3];
        if (type == 0 && len >= 34) {
            if (fread(si, 1, 34, fp) != 34) return false;
            have_si = true;
            if (len > 34 && fseek(fp, (long)(len - 34), SEEK_CUR) != 0) return false;
        } else {
            if (fseek(fp, (long)len, SEEK_CUR) != 0) return false;
        }
        if (last) break;
    }
    if (!have_si) return false;
    memcpy(out, "fLaC", 4);
    out[4] = 0x80;              /* last metadata block, type STREAMINFO */
    out[5] = 0;
    out[6] = 0;
    out[7] = 34;
    memcpy(out + 8, si, 34);
    *out_len = 42;
    *audio_off = ftell(fp);
    return *audio_off > 0;
}

static void stream_task(void *arg)
{
    stream_session_t *s = (stream_session_t *)arg;
    uint8_t *tmp = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) tmp = malloc(8192);
    if (!tmp) {
        snprintf(s->error, sizeof(s->error), "内存不足");
        s->eof = s->done = true;
        vTaskDelete(NULL);
        return;
    }

    if (s->local) {
        FILE *fp = fopen(s->path, "rb");
        if (!fp) {
            snprintf(s->error, sizeof(s->error), "无法打开本地文件");
            heap_caps_free(tmp);
            s->eof = s->done = true;
            vTaskDelete(NULL);
            return;
        }
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        s->content_length = sz > 0 ? sz : 0;
        s->http_status = 200;
        ESP_LOGI(TAG, "local stream: %s (%ld bytes)", s->path, sz);
        const char *dot = strrchr(s->path, '.');
        if (dot && strcasecmp(dot, ".flac") == 0) {
            uint8_t fh[42];
            size_t fhlen = 0;
            long audio_off = 0;
            if (flac_decoder_header(fp, fh, &fhlen, &audio_off)) {
                fseek(fp, audio_off, SEEK_SET);
                size_t off = 0;
                while (off < fhlen && !s->abort) {
                    size_t w = ring_write(&s->ring, fh + off, fhlen - off);
                    if (!w) vTaskDelay(pdMS_TO_TICKS(10));
                    else off += w;
                }
                ESP_LOGI(TAG, "FLAC metadata stripped, audio starts at %ld",
                         audio_off);
            } else {
                fseek(fp, 0, SEEK_SET);
            }
        }
        while (!s->abort) {
            size_t space = ring_space(&s->ring);
            if (space < 2048) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            size_t want = space > 8192 ? 8192 : space;
            size_t n = fread(tmp, 1, want, fp);
            if (n > 0) {
                size_t off = 0;
                while (off < n && !s->abort) {
                    size_t w = ring_write(&s->ring, tmp + off, n - off);
                    if (!w) vTaskDelay(pdMS_TO_TICKS(10));
                    else off += w;
                }
                continue;
            }
            if (feof(fp)) break;
            snprintf(s->error, sizeof(s->error), "本地文件读取失败");
            break;
        }
        fclose(fp);
    } else {
        esp_http_client_config_t cfg = {
            .url = s->url,
            .timeout_ms = 6000,
            .buffer_size = 8192,
            .buffer_size_tx = 1024,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_redirect = true,
            .max_redirection_count = 5,
            .keep_alive_enable = false,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (!client) {
            snprintf(s->error, sizeof(s->error), "HTTP 初始化失败");
            heap_caps_free(tmp);
            s->eof = s->done = true;
            vTaskDelete(NULL);
            return;
        }
        esp_http_client_set_header(client, "User-Agent",
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36");
        esp_http_client_set_header(client, "Referer", "https://music.163.com/");

        bool opened = false;
        for (int redirects = 0; redirects < 5 && !s->abort; redirects++) {
            esp_err_t err = esp_http_client_open(client, 0);
            if (err != ESP_OK) {
                snprintf(s->error, sizeof(s->error), "连接失败: %s", esp_err_to_name(err));
                break;
            }
            s->content_length = esp_http_client_fetch_headers(client);
            s->http_status = esp_http_client_get_status_code(client);
            if (s->http_status >= 300 && s->http_status < 400) {
                esp_err_t rerr = esp_http_client_set_redirection(client);
                esp_http_client_close(client);
                if (rerr != ESP_OK) {
                    snprintf(s->error, sizeof(s->error), "跳转失败: %s", esp_err_to_name(rerr));
                    break;
                }
                continue;
            }
            if (s->http_status != 200) {
                snprintf(s->error, sizeof(s->error), "HTTP %d", s->http_status);
                esp_http_client_close(client);
                break;
            }
            opened = true;
            break;
        }

        if (opened) {
            ESP_LOGI(TAG, "stream HTTP %d, length %lld", s->http_status,
                     (long long)s->content_length);
            int zero_reads = 0;
            while (!s->abort) {
                size_t space = ring_space(&s->ring);
                if (space < 2048) {
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
                size_t want = space > 8192 ? 8192 : space;
                int n = esp_http_client_read(client, (char *)tmp, (int)want);
                if (n > 0) {
                    zero_reads = 0;
                    size_t off = 0;
                    while (off < (size_t)n && !s->abort) {
                        size_t w = ring_write(&s->ring, tmp + off, (size_t)n - off);
                        if (!w) {
                            vTaskDelay(pdMS_TO_TICKS(10));
                            continue;
                        }
                        off += w;
                    }
                    continue;
                }
                if (n == 0) {
                    if (esp_http_client_is_complete_data_received(client)) break;
                    if (++zero_reads > 100) {
                        snprintf(s->error, sizeof(s->error), "网络接收超时");
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
                snprintf(s->error, sizeof(s->error), "读取失败 (%d)", n);
                break;
            }
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }

    heap_caps_free(tmp);
    s->eof = true;
    s->done = true;
    ESP_LOGI(TAG, "stream task finished%s%s", s->error[0] ? ": " : "", s->error);
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/* player state                                                       */
/* ------------------------------------------------------------------ */
typedef enum {
    CMD_PLAY = 1,
    CMD_PLAY_FILE,
    CMD_STOP,
    CMD_PAUSE,
    CMD_VOLUME,
} cmd_type_t;

typedef struct {
    cmd_type_t type;
    int64_t song_id;
    uint32_t duration_ms;
    int quality;
    int volume;
    bool local;
    uint32_t sample_rate;
    uint16_t bits;
    uint8_t channels;
    char path[640];
} player_cmd_t;

static QueueHandle_t s_cmdq;
static QueueHandle_t s_events;
static i2s_chan_handle_t s_tx;
static volatile player_state_t s_state = PLAYER_IDLE;
static volatile uint32_t s_position_ms;
static volatile uint32_t s_duration_ms;
static volatile uint32_t s_sample_rate;
static volatile uint32_t s_i2s_rate;
static volatile int s_bits_per_sample;
static volatile int s_volume = AUDIO_DEFAULT_VOLUME;
static volatile int s_volume_target = AUDIO_DEFAULT_VOLUME;
static volatile int s_gain = AUDIO_DEFAULT_VOLUME * 1024 / 100;
static volatile bool s_paused;
static char s_error[96];
static portMUX_TYPE s_id_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_song_id;

static void post_event(player_event_t ev)
{
    if (s_events) xQueueSend(s_events, &ev, 0);
}

static void set_error_state(const char *msg)
{
    snprintf(s_error, sizeof(s_error), "%s", msg ? msg : "播放失败");
    s_state = PLAYER_ERROR;
    gpio_set_level(PIN_DAC_XSMT, 0);
    post_event(PLAYER_EVT_ERROR);
}

static void set_current_id(int64_t id)
{
    portENTER_CRITICAL(&s_id_lock);
    s_song_id = id;
    portEXIT_CRITICAL(&s_id_lock);
}

int64_t player_get_song_id(void)
{
    portENTER_CRITICAL(&s_id_lock);
    int64_t id = s_song_id;
    portEXIT_CRITICAL(&s_id_lock);
    return id;
}

static bool i2s_set_rate(uint32_t rate)
{
    if (rate < 8000) rate = 44100;
    if (rate > 192000) {
        ESP_LOGW(TAG, "unsupported sample rate %" PRIu32 " Hz", rate);
        return false;
    }
    /* The I2S peripheral keeps its clock between tracks.  Always compare
     * with the rate actually programmed, not a local 44.1k default. */
    if (s_i2s_rate == rate) {
        return true;
    }

    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    /* 32-bit I2S slots: MCLK 128fs at 192 kHz keeps SCK <= 50 MHz. */
    clk.mclk_multiple = (rate > 96000) ? I2S_MCLK_MULTIPLE_128 : I2S_MCLK_MULTIPLE_256;

    esp_err_t err = i2s_channel_disable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S disable failed: %s", esp_err_to_name(err));
        return false;
    }
    err = i2s_channel_reconfig_std_clock(s_tx, &clk);
    if (err == ESP_OK) err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S reconfig %" PRIu32 " Hz failed: %s",
                 rate, esp_err_to_name(err));
        return false;
    }
    s_i2s_rate = rate;

    i2s_chan_info_t info;
    if (i2s_channel_get_info(s_tx, &info) == ESP_OK) {
        uint32_t actual = info.bclk_hz / 64;  /* 2 slots x 32 bit */
        ESP_LOGI(TAG, "I2S clock: target=%" PRIu32 " Hz bclk=%" PRIu32
                 " mclk=%" PRIu32 " (derived fs=%" PRIu32 ")",
                 rate, info.bclk_hz, info.mclk_hz, actual);
        if (actual && (actual > rate + rate / 100 || actual + rate / 100 < rate)) {
            ESP_LOGW(TAG, "I2S clock mismatch: target %" PRIu32 " Hz, actual %" PRIu32 " Hz",
                     rate, actual);
        }
    }
    return true;
}

/* Convert decoded PCM (16/24/32-bit, 1/2 ch) to 32-bit stereo with volume.
 * Gain is Q10 (100% == 1024); using a multiply/shift avoids a 64-bit divide
 * on every sample, which was eating a measurable chunk of the CPU at 96/192
 * kHz. */
static inline int32_t pcm_sample(const uint8_t *q, int bps)
{
    if (bps == 2) {
        return (int32_t)((int16_t)((uint16_t)q[0] | ((uint16_t)q[1] << 8))) << 16;
    }
    if (bps == 3) {
        int32_t t = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                              ((uint32_t)q[2] << 16));
        if (t & 0x800000) t |= (int32_t)0xFF000000;
        return t << 8;
    }
    return (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                     ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24));
}

static size_t convert_pcm(const uint8_t *src, size_t bytes, int channels, int bits,
                          int32_t *dst, size_t dst_samples, int gain_start, int gain_end)
{
    int bps = bits / 8;
    if (bps != 2 && bps != 3 && bps != 4) bps = 2;
    if (channels < 1) channels = 1;
    size_t frames = bytes / ((size_t)bps * (size_t)channels);
    if (frames > dst_samples / 2) frames = dst_samples / 2;
    int32_t g0 = gain_start, g1 = gain_end;
    bool constant_gain = (g0 == g1);
    for (size_t i = 0; i < frames; i++) {
        const uint8_t *p = src + i * (size_t)bps * (size_t)channels;
        int32_t l = pcm_sample(p, bps);
        int32_t r = (channels >= 2) ? pcm_sample(p + bps, bps) : l;
        int32_t g = constant_gain ? g0
            : (frames > 1 ? g0 + (int32_t)((int64_t)(g1 - g0) * (int64_t)i /
                                           (int64_t)(frames - 1)) : g1);
        l = (int32_t)(((int64_t)l * g) >> 10);
        r = (int32_t)(((int64_t)r * g) >> 10);
        dst[i * 2] = l;
        dst[i * 2 + 1] = r;
    }
    return frames;
}

/* Give hi-res streams a deeper decode buffer so a slow SD read or Wi-Fi
 * retry cannot starve the I2S writer.  Normal 44.1/48 kHz keeps the small
 * buffers to leave PSRAM for TLS/UI. */
static size_t pcm_target_for_rate(uint32_t rate)
{
    if (rate >= 176400) return 512 * 1024;
    if (rate >= 96000) return 256 * 1024;
    return 128 * 1024;
}

/* Decode and I2S output run in separate tasks.  Decoding a 192 kHz/24-bit
 * FLAC frame takes tens of milliseconds; if it shares a task with the
 * blocking I2S write, the two times add up and playback slows down.  The
 * PCM ring lets the decoder produce the next buffer while the writer drains
 * the previous one, so decode and playback overlap. */
/* Single-producer/single-consumer PCM ring.  The normal byte ring copies
 * under a portMUX critical section, which is fine for 8 KB network chunks
 * but would disable interrupts for milliseconds with 256-512 KB PCM
 * buffers.  Free-running head/tail counters avoid locking entirely. */
typedef struct {
    uint8_t *buf;
    size_t cap;
    volatile size_t head;
    volatile size_t tail;
} pcm_ring_t;

typedef struct {
    pcm_ring_t ring;
    volatile bool stop;
    volatile bool done;
    uint64_t played_frames;
    int64_t speed_t0_us;
    uint64_t speed_frames0;
} pcm_writer_t;

static bool pcm_ring_init(pcm_ring_t *r, size_t cap)
{
    memset(r, 0, sizeof(*r));
    r->buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->buf) return false;
    r->cap = cap;
    return true;
}

static size_t pcm_ring_write(pcm_ring_t *r, const uint8_t *src, size_t len)
{
    size_t head = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    size_t space = r->cap - (head - tail);
    size_t n = len < space ? len : space;
    if (!n) return 0;
    size_t pos = head % r->cap;
    size_t first = r->cap - pos;
    if (first > n) first = n;
    memcpy(r->buf + pos, src, first);
    if (n > first) memcpy(r->buf, src + first, n - first);
    __atomic_store_n(&r->head, head + n, __ATOMIC_RELEASE);
    return n;
}

static size_t pcm_ring_read(pcm_ring_t *r, uint8_t *dst, size_t len)
{
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    size_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    size_t used = head - tail;
    size_t n = len < used ? len : used;
    if (!n) return 0;
    size_t pos = tail % r->cap;
    size_t first = r->cap - pos;
    if (first > n) first = n;
    memcpy(dst, r->buf + pos, first);
    if (n > first) memcpy(dst + first, r->buf, n - first);
    __atomic_store_n(&r->tail, tail + n, __ATOMIC_RELEASE);
    return n;
}

static size_t pcm_ring_used(pcm_ring_t *r)
{
    size_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    return head - tail;
}

static void pcm_ring_destroy(pcm_ring_t *r)
{
    if (r->buf) heap_caps_free(r->buf);
    r->buf = NULL;
    r->cap = 0;
}

static void pcm_writer_task(void *arg)
{
    pcm_writer_t *w = (pcm_writer_t *)arg;
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(4096);
    if (!buf) {
        w->done = true;
        vTaskDelete(NULL);
        return;
    }
    bool first = false;
    while (!w->stop) {
        if (s_paused) {
            w->speed_t0_us = esp_timer_get_time();
            w->speed_frames0 = w->played_frames;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        size_t n = pcm_ring_read(&w->ring, buf, 4096);
        if (n == 0) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        size_t off = 0;
        while (off < n && !w->stop) {
            size_t written = 0;
            esp_err_t err = i2s_channel_write(s_tx, buf + off, n - off,
                                              &written, 2000);
            if (err != ESP_OK && written == 0) {
                ESP_LOGW(TAG, "i2s write: %s", esp_err_to_name(err));
                break;
            }
            off += written;
        }
        if (off > 0) {
            uint32_t frames = (uint32_t)(off / (2 * sizeof(int32_t)));
            w->played_frames += frames;
            uint32_t sr = s_sample_rate ? s_sample_rate : 44100;
            s_position_ms = (uint32_t)(w->played_frames * 1000 / sr);
            if (!first) {
                first = true;
                w->speed_t0_us = esp_timer_get_time();
                w->speed_frames0 = w->played_frames;
                s_state = s_paused ? PLAYER_PAUSED : PLAYER_PLAYING;
            }
            int64_t now_us = esp_timer_get_time();
            if (now_us - w->speed_t0_us >= 5000000) {
                uint64_t df = w->played_frames - w->speed_frames0;
                int64_t dw = now_us - w->speed_t0_us;
                if (dw > 0 && sr) {
                    double ratio = ((double)df * 1000.0 / sr) /
                                   ((double)dw / 1000.0);
                    if (ratio < 0.97 || ratio > 1.03)
                        ESP_LOGW(TAG, "audio clock drift: %.3fx (rate=%" PRIu32 ")",
                                 ratio, sr);
                    else
                        ESP_LOGI(TAG, "audio clock aligned: %.3fx", ratio);
                }
                w->speed_t0_us = now_us;
                w->speed_frames0 = w->played_frames;
            }
        }
    }
    heap_caps_free(buf);
    w->done = true;
    vTaskDelete(NULL);
}

static int poll_commands(bool *stop)
{
    player_cmd_t cmd;
    while (xQueueReceive(s_cmdq, &cmd, 0) == pdPASS) {
        switch (cmd.type) {
            case CMD_VOLUME:
                s_volume = cmd.volume;
                s_volume_target = cmd.volume;
                break;
            case CMD_PAUSE:
                s_paused = !s_paused;
                if (s_state == PLAYER_PLAYING || s_state == PLAYER_BUFFERING ||
                    s_state == PLAYER_PAUSED)
                    s_state = s_paused ? PLAYER_PAUSED : PLAYER_PLAYING;
                break;
            case CMD_STOP:
                *stop = true;
                return -1;
            case CMD_PLAY:
            case CMD_PLAY_FILE:
                /* Caller should abort the current stream; the outer loop
                 * receives the play command again via this queue. */
                xQueueSend(s_cmdq, &cmd, 0);
                *stop = true;
                return -1;
        }
    }
    return 0;
}

static void free_session(stream_session_t *s, bool wait)
{
    if (!s) return;
    s->abort = true;
    if (wait) {
        for (int i = 0; i < 800 && !s->done; i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!s->done) {
            ESP_LOGE(TAG, "stream task did not stop; leaking session");
            return;
        }
    }
    ring_destroy(&s->ring);
    heap_caps_free(s);
}

static void handle_play(const player_cmd_t *cmd)
{
    s_state = PLAYER_LOADING;
    s_error[0] = 0;
    s_paused = false;
    s_position_ms = 0;
    s_duration_ms = cmd->duration_ms;
    s_sample_rate = 0;
    s_bits_per_sample = 0;
    if (cmd->local && cmd->sample_rate) {
        s_sample_rate = cmd->sample_rate;
        s_bits_per_sample = cmd->bits ? cmd->bits : 16;
    }
    set_current_id(cmd->song_id);

    stream_session_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) {
        set_error_state("内存不足");
        return;
    }

    char src_type[8] = "";
    size_t prebuffer = AUDIO_PREBUFFER_BYTES;
    if (cmd->local) {
        snprintf(s->path, sizeof(s->path), "%s", cmd->path);
        s->local = true;
        if (cmd->sample_rate && cmd->bits && cmd->channels) {
            uint64_t bytes_per_sec = (uint64_t)cmd->sample_rate * cmd->channels *
                                     ((cmd->bits + 7) / 8);
            uint64_t pb = bytes_per_sec / 2;   /* half a second of PCM */
            if (pb < 256 * 1024) pb = 256 * 1024;
            if (pb > 768 * 1024) pb = 768 * 1024;
            prebuffer = (size_t)pb;
        }
        const char *dot = strrchr(cmd->path, '.');
        if (dot) {
            snprintf(src_type, sizeof(src_type), "%s", dot + 1);
            for (char *q = src_type; *q; q++) {
                if (*q >= 'A' && *q <= 'Z') *q = (char)(*q - 'A' + 'a');
            }
        }
        ESP_LOGI(TAG, "playing local %s (%s)", s->path, src_type);
    } else {
        /* Real-time decoding of 192 kHz FLAC is too heavy for the UI/audio
         * task mix.  Keep jymaster as the stored preference, but cap online
         * streaming at Hi-Res; local 192 kHz playback is still supported. */
        const char *level = config_quality_level(cmd->quality > 3 ? 3 : cmd->quality);
        ne_song_url_t su;
        esp_err_t uerr = ESP_FAIL;
        for (int attempt = 0; attempt < 2; attempt++) {
            uerr = ne_get_song_url(cmd->song_id, level, &su);
            if (uerr == ESP_OK) break;
            vTaskDelay(pdMS_TO_TICKS(700));
        }
        if (uerr != ESP_OK) {
            heap_caps_free(s);
            set_error_state(ne_last_error());
            return;
        }
        snprintf(s->url, sizeof(s->url), "%s", su.url);
        snprintf(src_type, sizeof(src_type), "%s", su.type);
        if (su.bitrate > 0) {
            uint64_t pb = (uint64_t)su.bitrate / 8 / 2;
            if (pb < 256 * 1024) pb = 256 * 1024;
            if (pb > 768 * 1024) pb = 768 * 1024;
            prebuffer = (size_t)pb;
        }
        ESP_LOGI(TAG, "playing %lld (%s, %s, %d kbps, prebuffer=%u)",
                 (long long)cmd->song_id, su.level, su.type, su.bitrate / 1000,
                 (unsigned)prebuffer);
    }

    if (!ring_init(&s->ring, AUDIO_RING_SIZE)) {
        heap_caps_free(s);
        set_error_state("缓冲内存不足");
        return;
    }

    if (xTaskCreatePinnedToCore(stream_task, "http_stream", 6144, s, 6, NULL, 0) != pdPASS) {
        free_session(s, false);
        set_error_state("网络任务创建失败");
        return;
    }

    /* pre-buffer */
    int64_t waited = 0;
    bool stop = false;
    while (!s->eof && ring_used(&s->ring) < prebuffer && !stop) {
        if (poll_commands(&stop) < 0) break;
        vTaskDelay(pdMS_TO_TICKS(20));
        waited += 20;
        if (waited > 20000) {
            snprintf(s->error, sizeof(s->error), "缓冲超时");
            break;
        }
        if (s->error[0]) break;
    }
    if (stop) {
        free_session(s, true);
        s_state = PLAYER_IDLE;
        return;
    }
    if (s->error[0] || ring_used(&s->ring) == 0) {
        free_session(s, true);
        set_error_state(s->error[0] ? s->error : "无音频数据");
        return;
    }

    uint8_t hdr[4] = {0};
    size_t hn = ring_peek(&s->ring, hdr, sizeof(hdr));
    esp_audio_simple_dec_type_t dtype = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    if (hn >= 4 && memcmp(hdr, "fLaC", 4) == 0) {
        dtype = ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    } else if (strcasecmp(src_type, "flac") == 0) {
        dtype = ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    }
    ESP_LOGI(TAG, "decoder: %s", esp_audio_simple_dec_get_name(dtype));

    esp_audio_simple_dec_cfg_t dcfg = {.dec_type = dtype, .use_frame_dec = false};
    esp_audio_simple_dec_handle_t dec = NULL;
    if (esp_audio_simple_dec_open(&dcfg, &dec) != ESP_AUDIO_ERR_OK) {
        free_session(s, true);
        set_error_state("解码器打开失败");
        return;
    }

    const size_t IN_CAP = 64 * 1024;
    const size_t PCM_CAP = 128 * 1024;
    uint8_t *inbuf = heap_caps_malloc(IN_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pcm = heap_caps_malloc(PCM_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t pcm_cap = PCM_CAP;
    size_t pcm32_cap = PCM_CAP / 2;
    int32_t *pcm32 = heap_caps_malloc(pcm32_cap * sizeof(int32_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!inbuf || !pcm || !pcm32) {
        free(inbuf); free(pcm); free(pcm32);
        esp_audio_simple_dec_close(dec);
        free_session(s, true);
        set_error_state("音频内存不足");
        return;
    }

    size_t in_len = 0, in_used = 0;
    uint32_t sample_rate = 0;
    int channels = 2, bits = 16;
    bool stop_req = false;
    int eos_tries = 0;
    int errors = 0;

    pcm_writer_t *pw = heap_caps_calloc(1, sizeof(*pw),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pw || !pcm_ring_init(&pw->ring, 512 * 1024)) {
        if (pw) heap_caps_free(pw);
        esp_audio_simple_dec_close(dec);
        free(inbuf); free(pcm); free(pcm32);
        free_session(s, true);
        set_error_state("PCM 输出缓冲不足");
        return;
    }
    /* The writer must preempt the decoder whenever DMA space is available,
     * otherwise the decoder can starve I2S and the track plays in slow
     * motion.  It spends most of its life blocked in i2s_channel_write. */
    if (xTaskCreatePinnedToCore(pcm_writer_task, "pcm_writer", 4096, pw,
                                13, NULL, 1) != pdPASS) {
        pcm_ring_destroy(&pw->ring);
        heap_caps_free(pw);
        esp_audio_simple_dec_close(dec);
        free(inbuf); free(pcm); free(pcm32);
        free_session(s, true);
        set_error_state("PCM 输出任务创建失败");
        return;
    }

    gpio_set_level(PIN_DAC_XSMT, 1);
    s_state = PLAYER_BUFFERING;

    for (;;) {
        if (poll_commands(&stop_req) < 0) break;
        if (s_paused) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (in_used >= in_len) {
            in_len = ring_read(&s->ring, inbuf, IN_CAP);
            in_used = 0;
            if (in_len == 0 && !s->eof) {
                if (s->error[0]) {
                    snprintf(s_error, sizeof(s_error), "%s", s->error);
                    s_state = PLAYER_ERROR;
                    post_event(PLAYER_EVT_ERROR);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            /* At EOF keep calling the decoder with eos=true.  FLAC (and
             * some MP3s) need a few zero-length flushes to emit their last
             * frames; the old code stopped after one and skipped short
             * local tracks. */
        }

        esp_audio_simple_dec_raw_t raw = {
            .buffer = inbuf + in_used,
            .len = (uint32_t)(in_len - in_used),
            .eos = (s->eof && in_used >= in_len),
        };
        esp_audio_simple_dec_out_t out = {
            .buffer = pcm,
            .len = (uint32_t)pcm_cap,
        };
        esp_audio_err_t err = esp_audio_simple_dec_process(dec, &raw, &out);
        in_used += raw.consumed;

        if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > 0) {
            size_t newcap = out.needed_size;
            uint8_t *np = heap_caps_realloc(pcm, newcap,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            int32_t *np32 = heap_caps_realloc(pcm32, (newcap / 2) * sizeof(int32_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!np || !np32) {
                set_error_state("PCM 缓冲不足");
                break;
            }
            pcm = np;
            pcm32 = np32;
            pcm_cap = newcap;
            pcm32_cap = newcap / 2;
            continue;
        }
        if (out.decoded_size > 0) {
            esp_audio_simple_dec_info_t info;
            if (esp_audio_simple_dec_get_info(dec, &info) == ESP_AUDIO_ERR_OK) {
                if (info.sample_rate && info.sample_rate != sample_rate) {
                    sample_rate = info.sample_rate;
                    if (!i2s_set_rate(sample_rate)) {
                        set_error_state("I2S 采样率设置失败");
                        break;
                    }
                }
                int new_bits = info.bits_per_sample ? info.bits_per_sample : 16;
                if (s_sample_rate != sample_rate || s_bits_per_sample != new_bits) {
                    bits = new_bits;
                    s_sample_rate = sample_rate;
                    s_bits_per_sample = bits;
                    ESP_LOGI(TAG, "source %" PRIu32 " Hz / %u bit / %u ch -> 32-bit I2S",
                             sample_rate, bits, info.channel);
                }
                channels = info.channel ? info.channel : 2;
                bits = new_bits;
            }
            size_t target = pcm_target_for_rate(sample_rate);
            if (target > pcm_cap) {
                uint8_t *np = heap_caps_malloc(target, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                int32_t *np32 = heap_caps_malloc((target / 2) * sizeof(int32_t),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (np && np32) {
                    memcpy(np, pcm, out.decoded_size);
                    heap_caps_free(pcm);
                    heap_caps_free(pcm32);
                    pcm = np;
                    pcm32 = np32;
                    pcm_cap = target;
                    pcm32_cap = target / 2;
                    ESP_LOGI(TAG, "hi-res PCM buffers: %u KB (rate=%" PRIu32 ")",
                             (unsigned)(target / 1024), sample_rate);
                } else {
                    free(np);
                    free(np32);
                    ESP_LOGW(TAG, "hi-res PCM buffer resize failed; keeping %u KB",
                             (unsigned)(pcm_cap / 1024));
                }
            }
            size_t samples = convert_pcm(pcm, out.decoded_size, channels, bits,
                                         pcm32, pcm32_cap, s_gain, s_volume_target * 1024 / 100);
            s_gain = s_volume_target * 1024 / 100;
            if (samples > 0) {
                size_t bytes = samples * 2 * sizeof(int32_t);
                size_t off = 0;
                while (off < bytes) {
                    if (poll_commands(&stop_req) < 0) break;
                    size_t w = pcm_ring_write(&pw->ring, (uint8_t *)pcm32 + off,
                                          bytes - off);
                    if (w) {
                        off += w;
                    } else {
                        vTaskDelay(pdMS_TO_TICKS(2));
                    }
                }
                if (stop_req) break;
            }
            eos_tries = 0;
            errors = 0;
        } else if (err != ESP_AUDIO_ERR_OK && err != ESP_AUDIO_ERR_DATA_LACK) {
            if (++errors > 200) {
                set_error_state("音频解码失败");
                break;
            }
        }

        if (raw.consumed == 0 && out.decoded_size == 0) {
            if (in_used >= in_len) {
                if (s->eof) {
                    if (++eos_tries > 20) break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
    }

    bool was_error = (s_state == PLAYER_ERROR);
    if (!was_error && !stop_req) {
        /* Let the writer drain the last buffered PCM before muting. */
        for (int i = 0; i < 200 && pcm_ring_used(&pw->ring) > 0; i++)
            vTaskDelay(pdMS_TO_TICKS(10));
        vTaskDelay(pdMS_TO_TICKS(80));
    }
    pw->stop = true;
    for (int i = 0; i < 200 && !pw->done; i++) vTaskDelay(pdMS_TO_TICKS(10));
    pcm_ring_destroy(&pw->ring);
    heap_caps_free(pw);

    gpio_set_level(PIN_DAC_XSMT, 0);
    esp_audio_simple_dec_close(dec);
    heap_caps_free(inbuf);
    heap_caps_free(pcm);
    heap_caps_free(pcm32);
    free_session(s, true);
    if (!was_error && !stop_req) {
        s_state = PLAYER_IDLE;
        post_event(PLAYER_EVT_FINISHED);
    } else if (!was_error && stop_req) {
        s_state = PLAYER_IDLE;
        post_event(PLAYER_EVT_STOPPED);
    }
}

static void player_task(void *arg)
{
    (void)arg;
    player_cmd_t cmd;
    for (;;) {
        if (xQueueReceive(s_cmdq, &cmd, portMAX_DELAY) != pdPASS) continue;
        if (cmd.type == CMD_PLAY || cmd.type == CMD_PLAY_FILE) {
            handle_play(&cmd);
        } else if (cmd.type == CMD_VOLUME) {
            s_volume = cmd.volume;
            s_volume_target = cmd.volume;
        } else if (cmd.type == CMD_PAUSE) {
            /* nothing playing */
        }
    }
}

void player_init(QueueHandle_t event_queue)
{
    s_events = event_queue;
    s_error[0] = 0;

    gpio_config_t mute_cfg = {
        .pin_bit_mask = 1ULL << PIN_DAC_XSMT,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&mute_cfg);
    gpio_set_level(PIN_DAC_XSMT, 0);

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &s_tx, NULL));
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                       I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = PIN_I2S_MCLK,
            .bclk = PIN_I2S_BCLK,
            .ws = PIN_I2S_LRCK,
            .dout = PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {false, false, false},
        },
    };
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(s_tx));
    s_i2s_rate = 44100;
    i2s_chan_info_t init_info;
    if (i2s_channel_get_info(s_tx, &init_info) == ESP_OK) {
        ESP_LOGI(TAG, "I2S init: bclk=%" PRIu32 " mclk=%" PRIu32,
                 init_info.bclk_hz, init_info.mclk_hz);
    }

    esp_audio_err_t aerr = esp_audio_dec_register_default();
    if (aerr != ESP_AUDIO_ERR_OK && aerr != ESP_AUDIO_ERR_ALREADY_EXIST) {
        ESP_LOGE(TAG, "raw decoder registration failed: %d", aerr);
    }
    aerr = esp_audio_simple_dec_register_default();
    if (aerr != ESP_AUDIO_ERR_OK && aerr != ESP_AUDIO_ERR_ALREADY_EXIST) {
        ESP_LOGE(TAG, "simple decoder registration failed: %d", aerr);
    }

    s_volume = config_get_volume();
    s_volume_target = s_volume;
    s_gain = s_volume * 1024 / 100;
    s_cmdq = xQueueCreate(8, sizeof(player_cmd_t));
    xTaskCreatePinnedToCore(player_task, "audio_player", 14336, NULL, 12, NULL, 1);
    ESP_LOGI(TAG, "I2S ready (MCLK=%d BCLK=%d LRCK=%d DIN=%d, XSMT=%d)",
             PIN_I2S_MCLK, PIN_I2S_BCLK, PIN_I2S_LRCK, PIN_I2S_DOUT, PIN_DAC_XSMT);
}

void player_play(int64_t song_id, uint32_t duration_ms, int quality)
{
    player_cmd_t stop = {.type = CMD_STOP};
    player_cmd_t play = {
        .type = CMD_PLAY,
        .song_id = song_id,
        .duration_ms = duration_ms,
        .quality = quality,
    };
    xQueueSend(s_cmdq, &stop, 0);
    if (xQueueSend(s_cmdq, &play, 0) != pdPASS) {
        ESP_LOGW(TAG, "command queue full");
    }
}

void player_play_file(const char *path, uint32_t duration_ms,
                      uint32_t sample_rate, int bits, int channels)
{
    if (!path || !path[0]) return;
    player_cmd_t stop = {.type = CMD_STOP};
    player_cmd_t play = {
        .type = CMD_PLAY_FILE,
        .duration_ms = duration_ms,
        .local = true,
        .sample_rate = sample_rate,
        .bits = (uint16_t)(bits > 0 ? bits : 16),
        .channels = (uint8_t)(channels > 0 ? channels : 2),
    };
    snprintf(play.path, sizeof(play.path), "%s", path);
    xQueueSend(s_cmdq, &stop, 0);
    if (xQueueSend(s_cmdq, &play, 0) != pdPASS) {
        ESP_LOGW(TAG, "command queue full");
    }
}

void player_stop(void)
{
    player_cmd_t cmd = {.type = CMD_STOP};
    xQueueSend(s_cmdq, &cmd, 0);
}

void player_toggle_pause(void)
{
    player_cmd_t cmd = {.type = CMD_PAUSE};
    xQueueSend(s_cmdq, &cmd, 0);
}

void player_set_volume(int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    player_cmd_t cmd = {.type = CMD_VOLUME, .volume = volume};
    xQueueSend(s_cmdq, &cmd, 0);
}

int player_get_volume(void) { return s_volume; }
player_state_t player_get_state(void) { return s_state; }
uint32_t player_get_position_ms(void) { return s_position_ms; }
uint32_t player_get_duration_ms(void) { return s_duration_ms; }
uint32_t player_get_sample_rate(void) { return s_sample_rate; }
int player_get_bits_per_sample(void) { return s_bits_per_sample; }
const char *player_get_error(void) { return s_error; }

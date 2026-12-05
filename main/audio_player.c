#include "audio_player.h"
#include "board.h"
#include "config_store.h"
#include "netease.h"
#include "sd_card.h"
#include "wifi_manager.h"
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
#include "freertos/semphr.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <stdatomic.h>

static const char *TAG = "player";
static atomic_uint s_request_id;

#define STREAM_BLOCK_BYTES 8192
#define NETWORK_STALL_US 150000
#define PRELOAD_TTL_US 12000000

/* A newer play, stop or abort invalidates all work for the old request. */
static bool interrupted(void *arg)
{
    return *(const uint32_t *)arg != atomic_load(&s_request_id);
}

/* ------------------------------------------------------------------ */
/* Single-producer/single-consumer byte ring. Each task owns one index;     */
/* publishing it after copying keeps PSRAM copies out of critical sections. */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t head;
    size_t tail;
} byte_ring_t;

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
    r->cap = 0;
}

static size_t ring_used(byte_ring_t *r)
{
    size_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    return head - tail;
}

static size_t ring_space(byte_ring_t *r)
{
    return r->cap - ring_used(r);
}

static size_t ring_write(byte_ring_t *r, const uint8_t *src, size_t len)
{
    size_t head = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    size_t n = r->cap - (head - tail);
    if (n > len) n = len;
    if (!n) return 0;
    size_t pos = head % r->cap;
    size_t first = r->cap - pos;
    if (first > n) first = n;
    memcpy(r->buf + pos, src, first);
    if (n > first) memcpy(r->buf, src + first, n - first);
    __atomic_store_n(&r->head, head + n, __ATOMIC_RELEASE);
    return n;
}

static size_t ring_peek(byte_ring_t *r, uint8_t *dst, size_t len)
{
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    size_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    size_t n = head - tail;
    if (n > len) n = len;
    if (!n) return 0;
    size_t pos = tail % r->cap;
    size_t first = r->cap - pos;
    if (first > n) first = n;
    memcpy(dst, r->buf + pos, first);
    if (n > first) memcpy(dst + first, r->buf, n - first);
    return n;
}

static size_t ring_read(byte_ring_t *r, uint8_t *dst, size_t len)
{
    size_t n = ring_peek(r, dst, len);
    size_t tail = __atomic_load_n(&r->tail, __ATOMIC_RELAXED);
    __atomic_store_n(&r->tail, tail + n, __ATOMIC_RELEASE);
    return n;
}

/* ------------------------------------------------------------------ */
/* stream session                                                     */
/* ------------------------------------------------------------------ */
typedef enum {
    PRELOAD_FILLING,
    PRELOAD_ADOPTED,
    PRELOAD_EXPIRED,
} preload_state_t;

typedef struct {
    atomic_bool abort;
    atomic_bool done;
    atomic_int preload_state;
    atomic_uint refs;
    uint32_t request;
    int64_t preload_until_us;
    int http_status;
    int64_t content_length;
    char error[96];
    char url[800];
    bool local;
    char path[640];
    byte_ring_t ring;
} stream_session_t;

static bool stream_stopped(stream_session_t *s)
{
    if (atomic_load(&s->abort) || (s->local && !sd_card_is_mounted())) return true;
    if (!s->preload_until_us) return interrupted(&s->request);
    int state = atomic_load(&s->preload_state);
    if (state == PRELOAD_FILLING && esp_timer_get_time() >= s->preload_until_us) {
        if (atomic_compare_exchange_strong(&s->preload_state, &state, PRELOAD_EXPIRED)) return true;
    }
    return state == PRELOAD_EXPIRED;
}

static void release_stream(stream_session_t *s)
{
    if (atomic_fetch_sub(&s->refs, 1) == 1) {
        ring_destroy(&s->ring);
        heap_caps_free(s);
    }
}

static void finish_stream(stream_session_t *s, uint8_t *tmp)
{
    heap_caps_free(tmp);
    ESP_LOGI(TAG, "stream task finished%s%s", s->error[0] ? ": " : "", s->error);
    atomic_store(&s->done, true);
    release_stream(s);
    vTaskDelete(NULL);
}

/* The FLAC parser inside esp_audio_simple_dec has a 512 KB sync-search
 * limit.  Local FLACs with large embedded artwork otherwise fail with
 * "Search overlimited 512000" before the first audio frame.  Feed the
 * decoder a minimal fLaC + STREAMINFO header (last-metadata flag set) and
 * start reading at the first audio frame; the UI still reads the original
 * file separately for cover/lyrics. */
static bool flac_decoder_header(FILE *fp, stream_session_t *s, uint8_t *out, size_t *out_len,
                                 long *audio_off)
{
    uint8_t magic[4], bh[4], si[34];
    bool have_si = false;
    if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "fLaC", 4) != 0)
        return false;
    for (;;) {
        if (stream_stopped(s)) return false;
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
    uint8_t *tmp = s->local ? heap_caps_aligned_alloc(64, STREAM_BLOCK_BYTES, MALLOC_CAP_DMA) : NULL;
    if (!tmp) tmp = heap_caps_malloc(STREAM_BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) {
        snprintf(s->error, sizeof(s->error), "内存不足");
        finish_stream(s, NULL);
        return;
    }

    if (s->local) {
        if (!sd_card_acquire()) {
            snprintf(s->error, sizeof(s->error), "SD 卡未挂载");
            finish_stream(s, tmp);
            return;
        }
        FILE *fp = fopen(s->path, "rb");
        if (!fp) {
            snprintf(s->error, sizeof(s->error), "无法打开本地文件");
            sd_card_release();
            finish_stream(s, tmp);
            return;
        }
        /* Leave sector-sized reads intact through stdio so the SD driver
         * can perform a multi-sector DMA transfer directly into tmp. */
        setvbuf(fp, NULL, _IONBF, 0);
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
            if (flac_decoder_header(fp, s, fh, &fhlen, &audio_off)) {
                fseek(fp, audio_off, SEEK_SET);
                size_t off = 0;
                while (off < fhlen && !stream_stopped(s)) {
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
        long offset = ftell(fp);
        size_t partial = offset >= 0 ? (512 - (size_t)offset % 512) % 512 : 0;
        uint64_t bytes_read = 0;
        int64_t read_us = 0, longest_read_us = 0;
        while (!stream_stopped(s)) {
            size_t want = partial ? partial : STREAM_BLOCK_BYTES;
            size_t space = ring_space(&s->ring);
            if (space < want) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            int64_t started = esp_timer_get_time();
            size_t n = fread(tmp, 1, want, fp);
            int64_t elapsed = esp_timer_get_time() - started;
            bytes_read += n;
            read_us += elapsed;
            if (elapsed > longest_read_us) longest_read_us = elapsed;
            if (n > 0) {
                partial = 0;
                size_t off = 0;
                while (off < n && !stream_stopped(s)) {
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
        sd_card_release();
        if (read_us > 0) {
            ESP_LOGI(TAG, "SD read throughput %" PRIu64 " kB/s, longest block %" PRId64 " ms",
                     bytes_read * 1000 / (uint64_t)read_us, longest_read_us / 1000);
        }
    } else {
        esp_http_client_config_t cfg = {
            .url = s->url,
            .timeout_ms = 2500,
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
            finish_stream(s, tmp);
            return;
        }
        esp_http_client_set_header(client, "User-Agent",
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36");
        esp_http_client_set_header(client, "Referer", "https://music.163.com/");

        bool opened = false;
        for (int redirects = 0; redirects < 5 && !stream_stopped(s); redirects++) {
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
            int64_t receive_deadline = esp_timer_get_time() + 8000000;
            while (!stream_stopped(s)) {
                size_t space = ring_space(&s->ring);
                if (space < 2048) {
                    receive_deadline = esp_timer_get_time() + 8000000;
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
                size_t want = space > STREAM_BLOCK_BYTES ? STREAM_BLOCK_BYTES : space;
                int n = esp_http_client_read(client, (char *)tmp, (int)want);
                if (n > 0) {
                    receive_deadline = esp_timer_get_time() + 8000000;
                    size_t off = 0;
                    while (off < (size_t)n && !stream_stopped(s)) {
                        size_t w = ring_write(&s->ring, tmp + off, (size_t)n - off);
                        if (!w) {
                            vTaskDelay(pdMS_TO_TICKS(10));
                            continue;
                        }
                        off += w;
                    }
                    continue;
                }
                if (n == 0 || n == -ESP_ERR_HTTP_EAGAIN) {
                    if (esp_http_client_is_complete_data_received(client)) break;
                    if (esp_timer_get_time() >= receive_deadline) {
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

    finish_stream(s, tmp);
}

/* ------------------------------------------------------------------ */
/* player state                                                       */
/* ------------------------------------------------------------------ */
typedef enum {
    CMD_PLAY = 1,
    CMD_STOP,
    CMD_ABORT,
} cmd_type_t;

typedef struct {
    cmd_type_t type;
    uint32_t request;
    int64_t song_id;
    uint32_t duration_ms;
    int quality;
    bool local;
    uint32_t sample_rate;
    uint16_t bits;
    uint8_t channels;
    char path[640];
} player_cmd_t;

typedef struct {
    stream_session_t *stream;
    uint32_t request;
    uint32_t generation;
    int64_t song_id;
    int quality;
    int actual_quality;
    size_t prebuffer;
    char type[8];
} preloaded_track_t;

static QueueHandle_t s_cmdq;
static QueueHandle_t s_events;
static SemaphoreHandle_t s_control_lock;
static player_cmd_t s_last_play;
/* Protected by s_control_lock; owns one reference until taken or discarded. */
static preloaded_track_t s_preloaded;
static i2s_chan_handle_t s_tx;
static atomic_int s_state = PLAYER_IDLE;
static volatile uint32_t s_position_ms;
static uint32_t s_dma_frames;
/* Updated with the submitted position under s_control_lock. */
static int64_t s_pcm_written_us;
static uint32_t s_audible_position_ms;
static volatile uint32_t s_duration_ms;
static volatile uint32_t s_sample_rate;
static volatile uint32_t s_i2s_rate;
static volatile int s_bits_per_sample;
static atomic_int s_volume = AUDIO_DEFAULT_VOLUME;
static int s_gain = AUDIO_DEFAULT_VOLUME * 1024 / 100;
static atomic_bool s_paused;
static atomic_uint s_buffered_tail_request;
static atomic_uint s_preload_headroom_request;
static int64_t s_buffering_since_us;
static bool s_buffering_for_network;
static char s_error[96];
static portMUX_TYPE s_id_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_song_id;

static void discard_preloaded(void);

static void post_event(player_event_type_t type, uint32_t request)
{
    player_event_t ev = {.type = type, .request = request};
    if (s_events) xQueueSend(s_events, &ev, 0);
}

static void publish_state(uint32_t request, player_state_t state)
{
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    if (!interrupted(&request) && atomic_load(&s_state) != PLAYER_ERROR) {
        if (state == PLAYER_BUFFERING) {
            s_buffering_since_us = esp_timer_get_time();
            s_buffering_for_network = false;
        }
        atomic_store(&s_state, state);
    }
    xSemaphoreGive(s_control_lock);
}

static void note_network_input_wait(uint32_t request)
{
    if (atomic_load(&s_state) != PLAYER_BUFFERING) return;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    if (!interrupted(&request) && atomic_load(&s_state) == PLAYER_BUFFERING) {
        s_buffering_for_network = true;
    }
    xSemaphoreGive(s_control_lock);
}

static void set_error_state(uint32_t request, const char *msg)
{
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    if (!interrupted(&request)) {
        snprintf(s_error, sizeof(s_error), "%s", msg ? msg : "播放失败");
        atomic_store(&s_state, PLAYER_ERROR);
        discard_preloaded();
        gpio_set_level(PIN_DAC_XSMT, 0);
        post_event(PLAYER_EVT_ERROR, request);
    }
    xSemaphoreGive(s_control_lock);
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
        return (int32_t)((int16_t)((uint16_t)q[0] | ((uint16_t)q[1] << 8))) * 65536;
    }
    if (bps == 3) {
        int32_t t = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                              ((uint32_t)q[2] << 16));
        if (t & 0x800000) t |= (int32_t)0xFF000000;
        return t * 256;
    }
    return (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                     ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24));
}

static size_t convert_pcm(const uint8_t *src, size_t bytes, int channels, int bits,
                          int32_t *dst, size_t dst_samples, int gain_start, int gain_end)
{
    int bps = (bits + 7) / 8;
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

/* Decode and I2S output run in separate tasks.  Decoding a 192 kHz/24-bit
 * FLAC frame takes tens of milliseconds; if it shares a task with the
 * blocking I2S write, the two times add up and playback slows down.  The
 * PCM ring lets the decoder produce the next buffer while the writer drains
 * the previous one, so decode and playback overlap. */
typedef struct {
    byte_ring_t ring;
    uint32_t request;
    bool stop;
    bool done;
    bool draining;
    uint64_t played_frames;
    uint32_t underruns;
    int64_t speed_t0_us;
    uint64_t speed_frames0;
} pcm_writer_t;

static void pcm_writer_task(void *arg)
{
    pcm_writer_t *w = (pcm_writer_t *)arg;
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(4096);
    if (!buf) {
        __atomic_store_n(&w->done, true, __ATOMIC_RELEASE);
        vTaskDelete(NULL);
        return;
    }
    bool first = false;
    while (!__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE) && !interrupted(&w->request)) {
        if (atomic_load(&s_paused)) {
            w->speed_t0_us = esp_timer_get_time();
            w->speed_frames0 = w->played_frames;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        uint32_t sr = s_sample_rate ? s_sample_rate : 44100;
        /* Give 192 kHz decoding a head start; shorter buffers are enough
         * for lower sample rates. Release short tracks on decoder EOF. */
        unsigned prime_ms = sr >= 176400 ? 300 : 100;
        if (!first && !__atomic_load_n(&w->draining, __ATOMIC_ACQUIRE) &&
            ring_used(&w->ring) < sr * 8 * prime_ms / 1000) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        size_t n = ring_read(&w->ring, buf, 4096);
        if (n == 0) {
            if (first && !__atomic_load_n(&w->draining, __ATOMIC_ACQUIRE)) {
                first = false;
                w->underruns++;
                publish_state(w->request, PLAYER_BUFFERING);
            }
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        if (!first) {
            xSemaphoreTake(s_control_lock, portMAX_DELAY);
            if (!interrupted(&w->request) && atomic_load(&s_state) != PLAYER_ERROR)
                gpio_set_level(PIN_DAC_XSMT, 1);
            xSemaphoreGive(s_control_lock);
        }
        size_t off = 0;
        while (off < n && !__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE) && !interrupted(&w->request)) {
            size_t written = 0;
            esp_err_t err = i2s_channel_write(s_tx, buf + off, n - off,
                                              &written, 100);
            if (err != ESP_OK && written == 0) {
                ESP_LOGW(TAG, "i2s write: %s", esp_err_to_name(err));
                break;
            }
            off += written;
        }
        if (off > 0) {
            uint32_t frames = (uint32_t)(off / (2 * sizeof(int32_t)));
            w->played_frames += frames;
            int64_t now_us = esp_timer_get_time();
            xSemaphoreTake(s_control_lock, portMAX_DELAY);
            if (!interrupted(&w->request) && atomic_load(&s_state) != PLAYER_ERROR) {
                s_position_ms = (uint32_t)(w->played_frames * 1000 / sr);
                s_pcm_written_us = now_us;
                if (!first) atomic_store(&s_state, PLAYER_PLAYING);
            }
            xSemaphoreGive(s_control_lock);
            if (!first) {
                first = true;
                w->speed_t0_us = now_us;
                w->speed_frames0 = w->played_frames;
            }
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
    __atomic_store_n(&w->done, true, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}

static void free_session(stream_session_t *s, bool wait)
{
    atomic_store(&s->abort, true);
    while (wait && !atomic_load(&s->done)) vTaskDelay(pdMS_TO_TICKS(10));
    release_stream(s);
}

/* The reader releases its own reference at EOF or after cancellation. */
static void discard_preloaded(void)
{
    if (!s_preloaded.stream) return;
    free_session(s_preloaded.stream, false);
    s_preloaded = (preloaded_track_t){0};
}

static size_t prebuffer_for_bitrate(uint64_t bits_per_sec, size_t min, unsigned seconds)
{
    uint64_t bytes = bits_per_sec * seconds / 8;
    if (bytes < min) return min;
    if (bytes > 768 * 1024) return 768 * 1024;
    return bytes;
}

static stream_session_t *start_stream(const player_cmd_t *cmd, const char *url, int64_t preload_until_us)
{
    stream_session_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) {
        if (!preload_until_us) set_error_state(cmd->request, "内存不足");
        return NULL;
    }
    s->request = cmd->request;
    s->preload_until_us = preload_until_us;
    atomic_init(&s->done, false);
    atomic_init(&s->abort, false);
    atomic_init(&s->preload_state, PRELOAD_FILLING);
    atomic_init(&s->refs, 2); /* controller/decoder and reader task */
    s->local = cmd->local;
    if (cmd->local) {
        snprintf(s->path, sizeof(s->path), "%s", cmd->path);
    } else {
        snprintf(s->url, sizeof(s->url), "%s", url);
    }

    if (!ring_init(&s->ring, AUDIO_RING_SIZE)) {
        heap_caps_free(s);
        if (!preload_until_us) set_error_state(cmd->request, "缓冲内存不足");
        return NULL;
    }

    if (xTaskCreatePinnedToCore(stream_task, "audio_stream", 6144, s, 7, NULL, 0) != pdPASS) {
        release_stream(s);
        free_session(s, false);
        if (!preload_until_us) set_error_state(cmd->request, "音频读取任务创建失败");
        return NULL;
    }
    return s;
}

static int quality_for_url(const ne_song_url_t *url, int requested)
{
    for (int q = QUALITY_STANDARD; q < requested; q++) {
        if (strcmp(url->level, config_quality_level(q)) == 0) return q;
    }
    return requested;
}

static size_t online_prebuffer(const ne_song_url_t *url)
{
    return url->bitrate > 0 ? prebuffer_for_bitrate(url->bitrate, 64 * 1024, 2) : AUDIO_PREBUFFER_BYTES;
}

static bool wait_for_stream(uint32_t request, stream_session_t *s, size_t prebuffer,
                            int quality, char *error, size_t error_size)
{
    publish_state(request, PLAYER_BUFFERING);
    int64_t timeout = quality > QUALITY_STANDARD ? 5500000 : 20000000;
    int64_t deadline = esp_timer_get_time() + timeout;
    while (!interrupted(&request) && !stream_stopped(s) && !atomic_load(&s->done) &&
           ring_used(&s->ring) < prebuffer && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bool done = atomic_load(&s->done);
    size_t buffered = ring_used(&s->ring);
    if (!interrupted(&request) && !stream_stopped(s) &&
        ((done && !s->error[0] && buffered) || (!done && buffered >= prebuffer))) {
        return true;
    }
    snprintf(error, error_size, "%s", done ? (s->error[0] ? s->error : "无音频数据") : "音频缓冲超时");
    return false;
}

static preloaded_track_t take_preloaded(uint32_t request)
{
    preloaded_track_t next = {0};
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    if (s_preloaded.request == request && s_preloaded.stream) {
        next = s_preloaded;
        s_preloaded = (preloaded_track_t){0};
    }
    xSemaphoreGive(s_control_lock);
    return next;
}

static stream_session_t *prepare_stream(player_cmd_t *cmd, char *src_type, size_t type_size)
{
    char error[96] = "当前歌曲暂无可用音质";
    size_t local_prebuffer = AUDIO_PREBUFFER_BYTES;
    if (cmd->local) {
        const char *ext = strrchr(cmd->path, '.');
        snprintf(src_type, type_size, "%s", ext ? ext + 1 : "");
        uint64_t bitrate = (uint64_t)cmd->sample_rate * cmd->channels * cmd->bits;
        local_prebuffer = prebuffer_for_bitrate(bitrate / 2, AUDIO_PREBUFFER_BYTES, 1);
    }
    preloaded_track_t next = take_preloaded(cmd->request);
    if (next.stream) {
        size_t ready = ring_used(&next.stream->ring);
        if (!cmd->local) snprintf(src_type, type_size, "%s", next.type);
        if (wait_for_stream(cmd->request, next.stream, cmd->local ? local_prebuffer : next.prebuffer,
                            next.actual_quality, error, sizeof(error))) {
            ESP_LOGI(TAG, "using preloaded %s stream (%u bytes ready at handoff)",
                     cmd->local ? "local" : "online", (unsigned)ready);
            return next.stream;
        }
        free_session(next.stream, true);
    }
    int quality = cmd->local ? QUALITY_STANDARD : cmd->quality;
    for (; quality >= QUALITY_STANDARD && !interrupted(&cmd->request); quality--) {
        size_t prebuffer = local_prebuffer;
        ne_song_url_t su;
        if (!cmd->local) {
            if (!wifi_manager_connected()) {
                snprintf(error, sizeof(error), "网络已断开");
                break;
            }
            publish_state(cmd->request, PLAYER_LOADING);
            esp_err_t err = ne_request_song_url(cmd->song_id, quality, &su, interrupted, &cmd->request);
            if (err != ESP_OK) {
                if (err != ESP_ERR_NOT_FOUND) snprintf(error, sizeof(error), "获取播放地址失败");
                continue;
            }
            snprintf(src_type, type_size, "%s", su.type);
            prebuffer = online_prebuffer(&su);
            /* The service can return a lower quality itself. If this CDN
             * stream fails, avoid requesting the very same quality again. */
            quality = quality_for_url(&su, quality);
        }
        if (interrupted(&cmd->request)) return NULL;
        stream_session_t *s = start_stream(cmd, cmd->local ? NULL : su.url, 0);
        if (!s) return NULL;
        /* Give higher qualities a bounded startup buffer window. If the
         * connection cannot fill it, try the next permitted quality. */
        if (wait_for_stream(cmd->request, s, prebuffer, quality, error, sizeof(error))) return s;
        free_session(s, true);
        if (!cmd->local && !interrupted(&cmd->request))
            ESP_LOGW(TAG, "%s: %s", config_quality_level(quality), error);
    }
    set_error_state(cmd->request, error);
    return NULL;
}

static void handle_play(player_cmd_t *cmd)
{
    if (interrupted(&cmd->request)) return;
    char src_type[8] = "";
    stream_session_t *s = prepare_stream(cmd, src_type, sizeof(src_type));
    if (!s) return;
    if (interrupted(&cmd->request)) {
        free_session(s, true);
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
        set_error_state(cmd->request, "解码器打开失败");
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
        set_error_state(cmd->request, "音频内存不足");
        return;
    }

    size_t in_len = 0, in_used = 0;
    uint32_t sample_rate = 0;
    int channels = 2, bits = 16;
    int eos_tries = 0;
    int errors = 0;

    pcm_writer_t *pw = heap_caps_calloc(1, sizeof(*pw),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool high_rate = cmd->local ? cmd->sample_rate >= 176400 : cmd->quality == QUALITY_JYMASTER;
    size_t ring_size = high_rate ? 1024 * 1024 : 512 * 1024;
    if (!pw || !ring_init(&pw->ring, ring_size)) {
        if (pw) heap_caps_free(pw);
        esp_audio_simple_dec_close(dec);
        free(inbuf); free(pcm); free(pcm32);
        free_session(s, true);
        set_error_state(cmd->request, "PCM 输出缓冲不足");
        return;
    }
    pw->request = cmd->request;
    /* The decoder runs on core 1. Keep short, high-priority DMA writes on
     * core 0 so they can overlap decoding without preempting it. */
    if (xTaskCreatePinnedToCore(pcm_writer_task, "pcm_writer", 4096, pw,
                                13, NULL, 0) != pdPASS) {
        ring_destroy(&pw->ring);
        heap_caps_free(pw);
        esp_audio_simple_dec_close(dec);
        free(inbuf); free(pcm); free(pcm32);
        free_session(s, true);
        set_error_state(cmd->request, "PCM 输出任务创建失败");
        return;
    }

    bool decode_failed = false;
    bool buffered_tail = false;
    bool had_headroom = false;
    int64_t yielded_at = esp_timer_get_time();
    int64_t input_wait_us = 0;
    while (!interrupted(&cmd->request)) {
        int64_t now = esp_timer_get_time();
        if (now - yielded_at >= 100000) {
            vTaskDelay(1);
            yielded_at = now;
        }
        if (__atomic_load_n(&pw->done, __ATOMIC_ACQUIRE)) {
            set_error_state(cmd->request, "PCM 输出任务未能启动");
            decode_failed = true;
            break;
        }
        if (atomic_load(&s_paused)) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        bool eof = atomic_load(&s->done);
        if (eof && !buffered_tail && !s->error[0] && !atomic_load(&s->abort)) {
            buffered_tail = true;
            atomic_store(&s_buffered_tail_request, cmd->request);
        }
        bool headroom = buffered_tail || ring_used(&s->ring) >= s->ring.cap / 2;
        if (headroom != had_headroom) {
            atomic_store(&s_preload_headroom_request, headroom ? cmd->request : 0);
            had_headroom = headroom;
        }
        if (in_used >= in_len) {
            in_len = ring_read(&s->ring, inbuf, IN_CAP);
            in_used = 0;
            if (in_len == 0 && !eof) {
                if (!cmd->local) note_network_input_wait(cmd->request);
                int64_t waiting = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(10));
                input_wait_us += esp_timer_get_time() - waiting;
                continue;
            }
            if (in_len == 0 && s->error[0]) {
                set_error_state(cmd->request, s->error);
                decode_failed = true;
                break;
            }
            /* At EOF keep calling the decoder with eos=true.  FLAC (and
             * some MP3s) need a few zero-length flushes to emit their last
             * frames; the old code stopped after one and skipped short
             * local tracks. */
        }

        esp_audio_simple_dec_raw_t raw = {
            .buffer = inbuf + in_used,
            .len = (uint32_t)(in_len - in_used),
            .eos = (eof && in_used >= in_len),
        };
        esp_audio_simple_dec_out_t out = {
            .buffer = pcm,
            .len = (uint32_t)pcm_cap,
        };
        esp_audio_err_t err = esp_audio_simple_dec_process(dec, &raw, &out);
        if (interrupted(&cmd->request)) break;
        if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > 0) {
            size_t newcap = out.needed_size;
            if (newcap <= pcm_cap || newcap > 1024 * 1024 || raw.consumed > raw.len) {
                set_error_state(cmd->request, "无效的 PCM 缓冲请求");
                decode_failed = true;
                break;
            }
            uint8_t *np = heap_caps_realloc(pcm, newcap,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!np) {
                set_error_state(cmd->request, "PCM 缓冲不足");
                decode_failed = true;
                break;
            }
            pcm = np;
            int32_t *np32 = heap_caps_realloc(pcm32, (newcap / 2) * sizeof(int32_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!np32) {
                set_error_state(cmd->request, "PCM 缓冲不足");
                decode_failed = true;
                break;
            }
            pcm32 = np32;
            pcm_cap = newcap;
            pcm32_cap = newcap / 2;
            in_used += raw.consumed;
            continue;
        }
        if (raw.consumed > raw.len || out.decoded_size > pcm_cap) {
            set_error_state(cmd->request, "无效的音频解码结果");
            decode_failed = true;
            break;
        }
        in_used += raw.consumed;
        if (out.decoded_size > 0) {
            esp_audio_simple_dec_info_t info;
            if (esp_audio_simple_dec_get_info(dec, &info) == ESP_AUDIO_ERR_OK) {
                if (info.sample_rate && info.sample_rate != sample_rate) {
                    sample_rate = info.sample_rate;
                    if (!i2s_set_rate(sample_rate)) {
                        set_error_state(cmd->request, "I2S 采样率设置失败");
                        decode_failed = true;
                        break;
                    }
                }
                int new_bits = info.bits_per_sample ? info.bits_per_sample : 16;
                if (s_sample_rate != sample_rate || s_bits_per_sample != new_bits) {
                    bits = new_bits;
                    xSemaphoreTake(s_control_lock, portMAX_DELAY);
                    if (!interrupted(&cmd->request)) {
                        s_sample_rate = sample_rate;
                        s_bits_per_sample = bits;
                    }
                    xSemaphoreGive(s_control_lock);
                    ESP_LOGI(TAG, "source %" PRIu32 " Hz / %u bit / %u ch -> 32-bit I2S",
                             sample_rate, bits, info.channel);
                }
                channels = info.channel ? info.channel : 2;
                bits = new_bits;
            }
            int gain = atomic_load(&s_volume) * 1024 / 100;
            size_t samples = convert_pcm(pcm, out.decoded_size, channels, bits,
                                          pcm32, pcm32_cap, s_gain, gain);
            s_gain = gain;
            if (samples > 0) {
                size_t bytes = samples * 2 * sizeof(int32_t);
                size_t off = 0;
                while (off < bytes && !interrupted(&cmd->request)) {
                    if (atomic_load(&s_paused)) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    }
                    size_t w = ring_write(&pw->ring, (uint8_t *)pcm32 + off, bytes - off);
                    if (w) {
                        off += w;
                    } else {
                        vTaskDelay(pdMS_TO_TICKS(2));
                    }
                }
            }
            eos_tries = 0;
            errors = 0;
        } else if (err != ESP_AUDIO_ERR_OK && err != ESP_AUDIO_ERR_DATA_LACK) {
            if (++errors > 200) {
                set_error_state(cmd->request, "音频解码失败");
                decode_failed = true;
                break;
            }
        }

        if (raw.consumed == 0 && out.decoded_size == 0) {
            size_t remaining = in_len - in_used;
            if (remaining) {
                memmove(inbuf, inbuf + in_used, remaining);
                in_used = 0;
                in_len = remaining + ring_read(&s->ring, inbuf + remaining, IN_CAP - remaining);
                if (in_len == remaining && !eof && !cmd->local) note_network_input_wait(cmd->request);
                if (in_len == remaining && (eof || remaining == IN_CAP)) {
                    set_error_state(cmd->request, "音频帧不完整或无法解码");
                    decode_failed = true;
                    break;
                }
            } else if (eof && ++eos_tries > 20) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }

    if (!decode_failed && !interrupted(&cmd->request)) {
        /* Let the writer drain the last buffered PCM before muting. */
        __atomic_store_n(&pw->draining, true, __ATOMIC_RELEASE);
        while (!interrupted(&cmd->request) && !__atomic_load_n(&pw->done, __ATOMIC_ACQUIRE) &&
               (atomic_load(&s_paused) || ring_used(&pw->ring) > 0)) vTaskDelay(pdMS_TO_TICKS(10));
        if (!interrupted(&cmd->request)) vTaskDelay(pdMS_TO_TICKS(80));
    }
    __atomic_store_n(&pw->stop, true, __ATOMIC_RELEASE);
    /* i2s_channel_write has a timeout; the writer must release its ring first. */
    while (!__atomic_load_n(&pw->done, __ATOMIC_ACQUIRE)) vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "PCM underruns=%" PRIu32 ", waiting for compressed audio=%" PRId64 " ms",
             pw->underruns, input_wait_us / 1000);
    ring_destroy(&pw->ring);
    heap_caps_free(pw);

    gpio_set_level(PIN_DAC_XSMT, 0);
    esp_audio_simple_dec_close(dec);
    heap_caps_free(inbuf);
    heap_caps_free(pcm);
    heap_caps_free(pcm32);
    free_session(s, true);
    if (!decode_failed && !interrupted(&cmd->request)) {
        publish_state(cmd->request, PLAYER_IDLE);
        post_event(PLAYER_EVT_FINISHED, cmd->request);
    }
}

static void player_task(void *arg)
{
    (void)arg;
    player_cmd_t cmd;
    for (;;) {
        if (xQueueReceive(s_cmdq, &cmd, portMAX_DELAY) != pdPASS) continue;
        if (cmd.type == CMD_PLAY) handle_play(&cmd);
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
    s_dma_frames = chan_cfg.dma_desc_num * chan_cfg.dma_frame_num;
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

    int volume = config_get_volume();
    atomic_store(&s_volume, volume);
    s_gain = volume * 1024 / 100;
    s_cmdq = xQueueCreate(1, sizeof(player_cmd_t));
    s_control_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(s_cmdq && s_control_lock ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(player_task, "audio_player", 14336, NULL, 12, NULL, 1)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "I2S ready (MCLK=%d BCLK=%d LRCK=%d DIN=%d, XSMT=%d)",
              PIN_I2S_MCLK, PIN_I2S_BCLK, PIN_I2S_LRCK, PIN_I2S_DOUT, PIN_DAC_XSMT);
}

bool player_can_preload_next(uint32_t request)
{
    return request != 0 && request == atomic_load(&s_buffered_tail_request) &&
           !interrupted(&request) && player_get_state() == PLAYER_PLAYING;
}

bool player_has_preload_headroom(uint32_t request)
{
    return request != 0 && request == atomic_load(&s_preload_headroom_request) &&
           !interrupted(&request) && player_get_state() == PLAYER_PLAYING;
}

static void preload_stream(const player_cmd_t *plan, const ne_song_url_t *url, uint32_t generation)
{
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    uint32_t current_generation = plan->local ? sd_card_mount_generation() : config_cookie_generation();
    if (!s_preloaded.stream && generation == current_generation && player_can_preload_next(plan->request)) {
        stream_session_t *s = start_stream(plan, url ? url->url : NULL,
                                            esp_timer_get_time() + PRELOAD_TTL_US);
        if (s) {
            s_preloaded = (preloaded_track_t){
                .stream = s, .request = plan->request, .generation = generation,
                .song_id = plan->song_id, .quality = plan->quality,
                .actual_quality = url ? quality_for_url(url, plan->quality) : QUALITY_STANDARD,
                .prebuffer = url ? online_prebuffer(url) : 0,
            };
            if (url) snprintf(s_preloaded.type, sizeof(s_preloaded.type), "%s", url->type);
            ESP_LOGI(TAG, "preloading next %s stream", plan->local ? "local" : "online");
        }
    }
    xSemaphoreGive(s_control_lock);
}

typedef struct {
    uint32_t request;
    uint32_t cookie_generation;
} preload_request_t;

static bool preload_canceled(void *arg)
{
    const preload_request_t *job = arg;
    return job->cookie_generation != config_cookie_generation() || !player_can_preload_next(job->request);
}

void player_preload_song(int64_t song_id, int quality, uint32_t request, uint32_t cookie_generation)
{
    preload_request_t job = {.request = request, .cookie_generation = cookie_generation};
    if (song_id <= 0 || quality < QUALITY_STANDARD || quality >= QUALITY_COUNT || preload_canceled(&job)) return;
    ne_song_url_t url;
    if (ne_request_song_url(song_id, quality, &url, preload_canceled, &job) != ESP_OK) return;
    player_cmd_t plan = {.song_id = song_id, .request = request, .quality = quality};
    preload_stream(&plan, &url, cookie_generation);
}

void player_preload_file(const char *path, uint32_t request)
{
    if (!path || !path[0] || !sd_card_is_mounted() || !player_can_preload_next(request)) return;
    player_cmd_t plan = {.local = true, .request = request};
    snprintf(plan.path, sizeof(plan.path), "%s", path);
    preload_stream(&plan, NULL, sd_card_mount_generation());
}

static bool adopt_preloaded(const player_cmd_t *cmd)
{
    stream_session_t *s = s_preloaded.stream;
    if (!s || cmd->type != CMD_PLAY || s_preloaded.request != atomic_load(&s_request_id) ||
        s->local != cmd->local || stream_stopped(s)) return false;
    if (cmd->local) {
        if (s_preloaded.generation != sd_card_mount_generation() || strcmp(cmd->path, s->path) != 0) return false;
    } else if (s_preloaded.generation != config_cookie_generation() ||
               s_preloaded.song_id != cmd->song_id || s_preloaded.quality != cmd->quality) {
        return false;
    }
    int state = PRELOAD_FILLING;
    return atomic_compare_exchange_strong(&s->preload_state, &state, PRELOAD_ADOPTED);
}

/* Call with the control lock held. Only the latest request is actionable. */
static uint32_t submit(player_cmd_t *cmd)
{
    /* Transfer the reader before invalidating the outgoing playback request. */
    bool reuse = adopt_preloaded(cmd);
    if (!reuse) discard_preloaded();
    cmd->request = atomic_fetch_add(&s_request_id, 1) + 1;
    if (reuse) s_preloaded.request = cmd->request;
    gpio_set_level(PIN_DAC_XSMT, 0);
    atomic_store(&s_paused, false);
    if (cmd->type == CMD_PLAY) {
        s_last_play = *cmd;
        s_error[0] = 0;
        s_position_ms = 0;
        s_pcm_written_us = 0;
        s_audible_position_ms = 0;
        s_duration_ms = cmd->duration_ms;
        s_sample_rate = cmd->sample_rate;
        s_bits_per_sample = cmd->bits;
        set_current_id(cmd->song_id);
        atomic_store(&s_state, PLAYER_LOADING);
    } else {
        atomic_store(&s_state, cmd->type == CMD_ABORT ? PLAYER_PAUSED : PLAYER_IDLE);
    }
    xQueueOverwrite(s_cmdq, cmd);
    return cmd->request;
}

static uint32_t submit_play(player_cmd_t *cmd)
{
    if (!s_control_lock) return 0;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    uint32_t request = submit(cmd);
    xSemaphoreGive(s_control_lock);
    return request;
}

uint32_t player_play(int64_t song_id, uint32_t duration_ms, int quality)
{
    player_cmd_t play = {
        .type = CMD_PLAY,
        .song_id = song_id,
        .duration_ms = duration_ms,
        .quality = quality >= 0 && quality < QUALITY_COUNT ? quality : QUALITY_LOSSLESS,
    };
    return submit_play(&play);
}

uint32_t player_play_file(const char *path, uint32_t duration_ms,
                          uint32_t sample_rate, int bits, int channels)
{
    if (!path || !path[0]) return 0;
    player_cmd_t play = {
        .type = CMD_PLAY,
        .duration_ms = duration_ms,
        .local = true,
        .sample_rate = sample_rate,
        .bits = (uint16_t)(bits > 0 ? bits : 16),
        .channels = (uint8_t)(channels > 0 ? channels : 2),
    };
    snprintf(play.path, sizeof(play.path), "%s", path);
    return submit_play(&play);
}

void player_stop(void)
{
    player_cmd_t cmd = {.type = CMD_STOP};
    if (!s_control_lock) return;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    submit(&cmd);
    xSemaphoreGive(s_control_lock);
}

static bool is_active(player_state_t state)
{
    return state == PLAYER_LOADING || state == PLAYER_BUFFERING || state == PLAYER_PLAYING;
}

bool player_abort_blocked(void)
{
    if (!s_control_lock) return false;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    player_state_t state = atomic_load(&s_state);
    bool startup = state == PLAYER_LOADING || (state == PLAYER_BUFFERING && s_position_ms == 0);
    bool stalled = state == PLAYER_BUFFERING && s_buffering_for_network &&
                   esp_timer_get_time() - s_buffering_since_us >= NETWORK_STALL_US;
    /* A lost Wi-Fi link is a playback failure for network streams. */
    bool blocked = (startup || stalled) && !atomic_load(&s_paused) &&
                   (s_last_play.local || wifi_manager_connected());
    if (blocked) {
        player_cmd_t cmd = {.type = CMD_ABORT};
        submit(&cmd);
    }
    xSemaphoreGive(s_control_lock);
    return blocked;
}

uint32_t player_toggle_pause(void)
{
    if (!s_control_lock) return 0;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    player_state_t state = atomic_load(&s_state);
    uint32_t request = atomic_load(&s_request_id);
    if (state == PLAYER_PAUSED) {
        request = submit(&s_last_play);
    } else if (is_active(state)) {
        bool paused = !atomic_load(&s_paused);
        atomic_store(&s_paused, paused);
        if (paused) discard_preloaded();
    }
    xSemaphoreGive(s_control_lock);
    return request;
}

void player_set_volume(int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    atomic_store(&s_volume, volume);
}

int player_get_volume(void) { return atomic_load(&s_volume); }
player_state_t player_get_state(void)
{
    player_state_t state = atomic_load(&s_state);
    return is_active(state) && atomic_load(&s_paused) ? PLAYER_PAUSED : state;
}
uint32_t player_get_request_id(void) { return atomic_load(&s_request_id); }
uint32_t player_get_position_ms(void) { return s_position_ms; }

uint32_t player_get_audible_position_ms(void)
{
    if (!s_control_lock) return 0;
    xSemaphoreTake(s_control_lock, portMAX_DELAY);
    uint32_t pos = s_position_ms;
    if (s_pcm_written_us && s_sample_rate) {
        /* Estimate the queued DMA tail. It drains after a pause or underrun,
         * but the lyric clock must never advance beyond the submitted PCM. */
        int64_t dma_us = (int64_t)s_dma_frames * 1000000 / s_sample_rate;
        int64_t pending_us = dma_us - (esp_timer_get_time() - s_pcm_written_us);
        if (pending_us > 0) {
            uint32_t pending_ms = (uint32_t)((pending_us + 999) / 1000);
            pos = pos > pending_ms ? pos - pending_ms : 0;
        }
    }
    if (pos > s_audible_position_ms) s_audible_position_ms = pos;
    pos = s_audible_position_ms;
    xSemaphoreGive(s_control_lock);
    return pos;
}

uint32_t player_get_duration_ms(void) { return s_duration_ms; }
uint32_t player_get_sample_rate(void) { return s_sample_rate; }
int player_get_bits_per_sample(void) { return s_bits_per_sample; }
const char *player_get_error(void) { return s_error; }

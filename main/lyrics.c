#include "lyrics.h"
#include "netease.h"
#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "lyrics";

typedef struct {
    uint32_t start_ms;
    uint32_t dur_ms;
    char text[256];
    uint16_t word_off[64];   /* byte offset in text */
    uint32_t word_ms[64];    /* absolute start time */
    uint8_t word_count;
} lyric_line_t;

static lyric_line_t *s_lines;
static int s_count;
static SemaphoreHandle_t s_lock;
static bool s_lock_init;

static void lock(void)
{
    if (!s_lock_init) {
        s_lock = xSemaphoreCreateMutex();
        s_lock_init = true;
    }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

static int cmp_line(const void *a, const void *b)
{
    const lyric_line_t *x = a, *y = b;
    if (x->start_ms < y->start_ms) return -1;
    if (x->start_ms > y->start_ms) return 1;
    return 0;
}

/* Return the start of an inline translation marker such as
 * "（翻译：...）", "(翻译:...)" or "Translation: ...".  Both full-width and
 * half-width brackets/colons are accepted. */
static const char *translation_marker(const char *s)
{
    static const char *keys[] = {
        "翻译", "翻譯", "译文", "譯文", "译", "譯", "Translation", "translation"
    };
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        const char *p = s;
        size_t kl = strlen(keys[k]);
        while ((p = strstr(p, keys[k])) != NULL) {
            const char *q = p + kl;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == ':' ||
                (q[0] == '\xEF' && q[1] == '\xBC' && q[2] == '\x9A'))
                return p;   /* ASCII : or full-width ： */
            p += kl;
        }
    }
    return NULL;
}

static void strip_translation(char *s)
{
    if (!s) return;
    const char *m = translation_marker(s);
    if (!m) return;
    size_t n = (size_t)(m - s);
    s[n] = 0;
    /* Drop whitespace/dashes and the opening bracket that belongs to the
     * translation.  Handle both ASCII "(" and the full-width forms. */
    for (;;) {
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                         s[n - 1] == '\r' || s[n - 1] == '-'))
            s[--n] = 0;
        size_t br = 0;
        if (n >= 3 &&
            (memcmp(s + n - 3, "\xEF\xBC\x88", 3) == 0 || /* （ */
             memcmp(s + n - 3, "\xE3\x80\x90", 3) == 0 || /* 【 */
             memcmp(s + n - 3, "\xE3\x80\x94", 3) == 0 || /* 〔 */
             memcmp(s + n - 3, "\xE3\x80\x8A", 3) == 0))  /* 《 */
            br = 3;
        else if (n >= 1 && (s[n - 1] == '(' || s[n - 1] == '[' ||
                            s[n - 1] == '{'))
            br = 1;
        if (!br) break;
        n -= br;
        s[n] = 0;
    }
}

static lyric_line_t *add_line(uint32_t start, uint32_t dur, const char *text)
{
    if (!text || !text[0]) return NULL;
    if (s_count >= 800) return NULL;
    if (s_count > 0 && s_lines[s_count - 1].start_ms == start)
        return NULL;   /* second line at the same timestamp is a translation */
    char cleaned[256];
    snprintf(cleaned, sizeof(cleaned), "%s", text);
    strip_translation(cleaned);
    if (!cleaned[0]) return NULL;
    lyric_line_t *n = heap_caps_realloc(s_lines, (s_count + 1) * sizeof(*s_lines),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!n) return NULL;
    s_lines = n;
    lyric_line_t *l = &s_lines[s_count++];
    memset(l, 0, sizeof(*l));
    l->start_ms = start;
    l->dur_ms = dur;
    snprintf(l->text, sizeof(l->text), "%s", cleaned);
    return l;
}

static uint32_t parse_time(const char *p)
{
    /* mm:ss.xx or mm:ss.xxx */
    int mm = 0, ss = 0, ms = 0;
    if (sscanf(p, "%d:%d.%d", &mm, &ss, &ms) == 3) {
        if (ms < 10) ms *= 100;
        else if (ms < 100) ms *= 10;
        return (uint32_t)mm * 60000 + (uint32_t)ss * 1000 + (uint32_t)ms;
    }
    return 0;
}

static void parse_lrc(const char *raw)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *p = line;
        while (*p == '[') {
            char *end = strchr(p, ']');
            if (!end) break;
            if (!isdigit((unsigned char)p[1])) break;  /* [ar:], [ti:] etc. */
            uint32_t t = parse_time(p + 1);
            char *txt = end + 1;
            while (*txt == ' ') txt++;
            if (*txt) add_line(t, 0, txt);
            p = end + 1;
        }
    }
    heap_caps_free(copy);
}

static void parse_yrc(const char *raw)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        if (line[0] != '[') continue;
        unsigned start = 0, dur = 0;
        if (sscanf(line, "[%u,%u]", &start, &dur) != 2) continue;
        char *p = strchr(line, ']');
        if (!p) continue;
        p++;
        lyric_line_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.start_ms = start;
        tmp.dur_ms = dur;
        while (*p == '(') {
            unsigned ws = 0, wd = 0, flag = 0;
            int n = sscanf(p, "(%u,%u,%u)", &ws, &wd, &flag);
            if (n < 2) break;
            char *close = strchr(p, ')');
            if (!close) break;
            p = close + 1;
            char *next = strchr(p, '(');
            size_t len = next ? (size_t)(next - p) : strlen(p);
            if (tmp.word_count < 64 && len) {
                size_t off = strlen(tmp.text);
                if (off + len >= sizeof(tmp.text) - 1) len = sizeof(tmp.text) - 1 - off;
                memcpy(tmp.text + off, p, len);
                tmp.text[off + len] = 0;
                tmp.word_off[tmp.word_count] = (uint16_t)off;
                tmp.word_ms[tmp.word_count] = ws;
                tmp.word_count++;
            }
            p += len;
            if (!next) break;
        }
        if (tmp.text[0]) {
            lyric_line_t *dst = add_line(tmp.start_ms, tmp.dur_ms, tmp.text);
            if (dst) {
                memcpy(dst->word_off, tmp.word_off, sizeof(dst->word_off));
                memcpy(dst->word_ms, tmp.word_ms, sizeof(dst->word_ms));
                dst->word_count = tmp.word_count;
            }
        }
    }
    heap_caps_free(copy);
}

static void sort_lines(void)
{
    if (s_count > 1) qsort(s_lines, s_count, sizeof(*s_lines), cmp_line);
}

void lyrics_clear(void)
{
    lock();
    if (s_lines) heap_caps_free(s_lines);
    s_lines = NULL;
    s_count = 0;
    unlock();
}

esp_err_t lyrics_load_online(int64_t song_id)
{
    ne_lyric_t lyr;
    if (ne_fetch_lyric(song_id, &lyr) != ESP_OK) return ESP_FAIL;
    lock();
    if (s_lines) heap_caps_free(s_lines);
    s_lines = NULL;
    s_count = 0;
    if (lyr.yrc && lyr.yrc[0]) parse_yrc(lyr.yrc);
    else if (lyr.lrc && lyr.lrc[0]) parse_lrc(lyr.lrc);
    sort_lines();
    ESP_LOGI(TAG, "loaded %d lyric lines%s", s_count, lyr.yrc ? " (word)" : "");
    unlock();
    ne_lyric_free(&lyr);
    return s_count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t lyrics_load_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 512 * 1024) { fclose(f); return ESP_ERR_INVALID_SIZE; }
    char *buf = heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { fclose(f); return ESP_ERR_NO_MEM; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    lock();
    if (s_lines) heap_caps_free(s_lines);
    s_lines = NULL;
    s_count = 0;
    parse_lrc(buf);
    sort_lines();
    unlock();
    heap_caps_free(buf);
    return s_count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static bool has_timed_line(const char *text)
{
    for (const char *p = text; p && *p; p++) {
        if (*p == '[' && isdigit((unsigned char)p[1]) && p[2] &&
            isdigit((unsigned char)p[2]))
            return true;
    }
    return false;
}

/* Embedded USLT / FLAC LYRICS often have no timestamps.  Distribute those
 * lines evenly across the track so they can still be shown in order. */
static void parse_plain(const char *raw, uint32_t duration_ms)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);

    int lines = 0;
    char *save = NULL;
    for (char *p = strtok_r(copy, "\r\n", &save); p; p = strtok_r(NULL, "\r\n", &save)) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '[') lines++;
    }
    if (lines <= 0) { heap_caps_free(copy); return; }

    uint32_t usable = duration_ms > 6000 ? duration_ms - 4000 : 176000;
    uint32_t step = usable / (uint32_t)lines;
    if (step < 1200) step = 1200;
    save = NULL;
    int i = 0;
    for (char *p = strtok_r(copy, "\r\n", &save); p; p = strtok_r(NULL, "\r\n", &save)) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '[') continue;
        add_line(2000 + (uint32_t)i * step, 0, p);
        i++;
    }
    heap_caps_free(copy);
}

esp_err_t lyrics_load_text(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0]) return ESP_ERR_INVALID_ARG;
    lock();
    if (s_lines) heap_caps_free(s_lines);
    s_lines = NULL;
    s_count = 0;
    if (has_timed_line(text)) parse_lrc(text);
    else parse_plain(text, duration_ms);
    sort_lines();
    int n = s_count;
    unlock();
    ESP_LOGI(TAG, "loaded %d embedded lyric lines", n);
    return n ? ESP_OK : ESP_ERR_NOT_FOUND;
}

int lyrics_count(void)
{
    lock();
    int n = s_count;
    unlock();
    return n;
}

const char *lyrics_line(int index)
{
    if (index < 0 || index >= s_count) return "";
    return s_lines[index].text;
}

int lyrics_current(uint32_t pos_ms, char *now, size_t now_len, char *next, size_t next_len)
{
    lock();
    int idx = -1;
    for (int i = 0; i < s_count; i++) {
        if (s_lines[i].start_ms <= pos_ms) idx = i;
        else break;
    }
    /* Before the first timestamp, show the first lyric instead of
     * "暂无歌词"; once playback reaches it, normal timing takes over. */
    if (idx < 0 && s_count > 0) idx = 0;
    if (now && now_len) {
        snprintf(now, now_len, "%s", idx >= 0 ? s_lines[idx].text : "");
    }
    if (next && next_len) {
        int ni = idx + 1;
        snprintf(next, next_len, "%s", ni < s_count ? s_lines[ni].text : "");
    }
    unlock();
    return idx;
}

int lyrics_word_at(uint32_t pos_ms, int *offset, int *length)
{
    lock();
    int idx = -1;
    for (int i = 0; i < s_count; i++) {
        if (s_lines[i].start_ms <= pos_ms) idx = i;
        else break;
    }
    if (idx < 0) { unlock(); return -1; }
    lyric_line_t *l = &s_lines[idx];
    int w = -1;
    for (int i = 0; i < l->word_count; i++) {
        if (l->word_ms[i] <= pos_ms) w = i;
        else break;
    }
    if (w >= 0) {
        int start = l->word_off[w];
        int end = (w + 1 < l->word_count) ? l->word_off[w + 1] : (int)strlen(l->text);
        if (offset) *offset = start;
        if (length) *length = end - start;
    }
    unlock();
    return w;
}

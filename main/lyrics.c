#include "lyrics.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "lyrics";
#define MAX_LINES 800

typedef struct {
    uint32_t start_ms;
    uint16_t order;
    char text[LYRIC_LINE_MAX];
    uint16_t word_off[64];   /* byte offset in text */
    uint32_t word_ms[64];    /* absolute start time */
    uint8_t word_count;
} lyric_line_t;

static lyric_line_t *s_lines;
static int s_count;
static int s_capacity;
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
    return (int)x->order - (int)y->order;
}

static size_t space_len(const char *p)
{
    if (isspace((unsigned char)*p)) return 1;
    if (strncmp(p, "\xe3\x80\x80", 3) == 0 || strncmp(p, "\xef\xbb\xbf", 3) == 0) return 3;
    if (strncmp(p, "\xc2\xa0", 2) == 0) return 2;
    return 0;
}

static const char *skip_space(const char *p)
{
    size_t n;
    while ((n = space_len(p)) != 0) p += n;
    return p;
}

static size_t trim_end(char *s)
{
    char *end = s;
    for (char *p = s; *p;) {
        size_t space = space_len(p);
        if (space) p += space;
        else end = ++p;
    }
    *end = 0;
    return end - s;
}

/* Return the start of an inline translation marker such as
 * "（翻译：...）", "(翻译:...)" or "Translation: ...".  Both full-width and
 * half-width brackets/colons are accepted. */
static const char *translation_marker(const char *s)
{
    static const char *keys[] = {
        "翻译", "翻譯", "译文", "譯文", "译", "譯", "Translation", "translation"
    };
    const char *marker = NULL;
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        const char *p = s;
        size_t kl = strlen(keys[k]);
        while ((p = strstr(p, keys[k])) != NULL) {
            const char *q = skip_space(p + kl);
            if (*q == ':' || strncmp(q, "：", 3) == 0) {
                if (!marker || p < marker) marker = p;
                break;
            }
            p += kl;
        }
    }
    return marker;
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
    while ((n = trim_end(s)) > 0) {
        size_t br = 0;
        if (n >= 3 &&
            (memcmp(s + n - 3, "（", 3) == 0 ||
             memcmp(s + n - 3, "［", 3) == 0 ||
             memcmp(s + n - 3, "【", 3) == 0 ||
             memcmp(s + n - 3, "〔", 3) == 0 ||
             memcmp(s + n - 3, "《", 3) == 0))
            br = 3;
        else if (strchr("([{-", s[n - 1]))
            br = 1;
        if (!br) break;
        n -= br;
        s[n] = 0;
    }
}

static size_t text_bytes(const char *text, size_t capacity)
{
    size_t n = strnlen(text, capacity);
    while (n > 0 && ((unsigned char)text[n] & 0xc0) == 0x80) n--;
    return n;
}

static lyric_line_t *add_line(uint32_t start, const char *text)
{
    if (s_count == MAX_LINES) return NULL;
    text = skip_space(text);
    if (!*text) return NULL;
    char cleaned[LYRIC_LINE_MAX];
    size_t len = text_bytes(text, sizeof(cleaned) - 1);
    memcpy(cleaned, text, len);
    cleaned[len] = 0;
    strip_translation(cleaned);
    len = trim_end(cleaned);
    if (!len) return NULL;
    if (s_count == s_capacity) {
        int cap = s_capacity ? s_capacity * 2 : 32;
        if (cap > MAX_LINES) cap = MAX_LINES;
        lyric_line_t *lines = heap_caps_realloc(s_lines, cap * sizeof(*s_lines),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!lines) return NULL;
        s_lines = lines;
        s_capacity = cap;
    }
    lyric_line_t *l = &s_lines[s_count];
    memset(l, 0, sizeof(*l));
    l->start_ms = start;
    l->order = s_count++;
    memcpy(l->text, cleaned, len + 1);
    return l;
}

static const char *parse_time(const char *p, uint32_t *time)
{
    if (*p++ != '[' || !isdigit((unsigned char)*p)) return NULL;
    char *end;
    unsigned long min = strtoul(p, &end, 10);
    if (*end != ':' || !isdigit((unsigned char)end[1]) || min > UINT32_MAX / 60000) return NULL;
    unsigned long sec = strtoul(end + 1, &end, 10);
    if (sec >= 60) return NULL;
    unsigned ms = 0;
    if (*end == '.') {
        end++;
        if (!isdigit((unsigned char)*end)) return NULL;
        for (int place = 100; isdigit((unsigned char)*end); end++, place /= 10) {
            ms += (*end - '0') * place;
        }
    }
    uint64_t total = (uint64_t)min * 60000 + sec * 1000 + ms;
    if (*end != ']' || total > UINT32_MAX) return NULL;
    *time = (uint32_t)total;
    return end + 1;
}

static void parse_lrc(const char *raw)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        const char *first = skip_space(line);
        const char *text = first;
        const char *after;
        uint32_t time;
        while ((after = parse_time(text, &time)) != NULL) text = after;
        for (const char *tag = first; tag < text;) {
            tag = parse_time(tag, &time);
            add_line(time, text);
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
        line = (char *)skip_space(line);
        if (line[0] != '[') continue;
        unsigned start = 0, dur = 0;
        if (sscanf(line, "[%u,%u]", &start, &dur) != 2) continue;
        char *p = strchr(line, ']');
        if (!p) continue;
        p++;
        lyric_line_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.start_ms = start;
        while (*p == '(') {
            unsigned ws = 0, wd = 0, flag = 0;
            int n = sscanf(p, "(%u,%u,%u)", &ws, &wd, &flag);
            if (n < 2) break;
            char *close = strchr(p, ')');
            if (!close) break;
            p = close + 1;
            char *next = strchr(p, '(');
            while (next && !isdigit((unsigned char)next[1])) next = strchr(next + 1, '(');
            size_t len = next ? (size_t)(next - p) : strlen(p);
            size_t off = strlen(tmp.text);
            size_t room = sizeof(tmp.text) - 1 - off;
            size_t copied = len <= room ? len : text_bytes(p, room);
            memcpy(tmp.text + off, p, copied);
            tmp.text[off + copied] = 0;
            if (tmp.word_count < 64 && copied) {
                tmp.word_off[tmp.word_count] = (uint16_t)off;
                tmp.word_ms[tmp.word_count] = ws;
                tmp.word_count++;
            }
            if (!next || copied < len) break;
            p = next;
        }
        if (tmp.text[0]) {
            const size_t leading = skip_space(tmp.text) - tmp.text;
            lyric_line_t *dst = add_line(tmp.start_ms, tmp.text);
            if (dst) {
                size_t len = strlen(dst->text);
                for (int i = 0; i < tmp.word_count && tmp.word_off[i] < len + leading; i++) {
                    dst->word_off[i] = tmp.word_off[i] > leading ? tmp.word_off[i] - leading : 0;
                    dst->word_ms[i] = tmp.word_ms[i];
                    dst->word_count++;
                }
            }
        }
    }
    heap_caps_free(copy);
}

static void sort_lines(void)
{
    if (s_count <= 1) return;
    qsort(s_lines, s_count, sizeof(*s_lines), cmp_line);
    /* The earliest entry in the file wins when the same timestamp has a
     * second line (translation), even when translations are appended later. */
    int count = 1;
    for (int i = 1; i < s_count; i++) {
        if (s_lines[i].start_ms == s_lines[count - 1].start_ms) continue;
        if (i != count) s_lines[count] = s_lines[i];
        count++;
    }
    s_count = count;
}

static void clear_lines(void)
{
    heap_caps_free(s_lines);
    s_lines = NULL;
    s_count = 0;
    s_capacity = 0;
}

void lyrics_clear(void)
{
    lock();
    clear_lines();
    unlock();
}

esp_err_t lyrics_load_remote(const char *lrc, const char *yrc)
{
    lock();
    clear_lines();
    if (yrc && yrc[0]) parse_yrc(yrc);
    if (s_count == 0 && lrc && lrc[0]) parse_lrc(lrc);
    sort_lines();
    int count = s_count;
    unlock();
    ESP_LOGI(TAG, "loaded %d lyric lines", count);
    return count ? ESP_OK : ESP_ERR_NOT_FOUND;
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
    clear_lines();
    parse_lrc(buf);
    sort_lines();
    int count = s_count;
    unlock();
    heap_caps_free(buf);
    return count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static bool has_timed_line(const char *text)
{
    for (const char *p = text; (p = strchr(p, '[')) != NULL; p++) {
        uint32_t time;
        if (parse_time(p, &time)) return true;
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

    char *save = NULL;
    for (char *p = strtok_r(copy, "\r\n", &save); p; p = strtok_r(NULL, "\r\n", &save)) {
        const char *text = skip_space(p);
        if (*text != '[') add_line(0, text);
    }
    heap_caps_free(copy);
    if (!s_count) return;
    uint32_t usable = duration_ms > 6000 ? duration_ms - 4000 : 176000;
    uint32_t step = usable / (uint32_t)s_count;
    if (step < 1200) step = 1200;
    for (int i = 0; i < s_count; i++) s_lines[i].start_ms = 2000 + (uint32_t)i * step;
}

esp_err_t lyrics_load_text(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0]) return ESP_ERR_INVALID_ARG;
    lock();
    clear_lines();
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

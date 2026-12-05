#include "lyrics.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "lyrics";
#define MAX_LINES 800
#define MAX_WORDS 64

typedef struct {
    uint32_t start_ms;
    uint32_t end_ms;
    uint16_t offset;
    uint16_t length;
} lyric_word_t;

typedef struct {
    uint32_t start_ms;
    uint16_t order;
    char text[LYRIC_LINE_MAX];
    lyric_word_t words[MAX_WORDS];
    uint8_t word_count;
} lyric_line_t;

struct lyric_sheet {
    lyric_line_t *lines;
    int count;
    int capacity;
    int32_t lrc_offset_ms;
};

static lyric_sheet_t *s_current;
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

static lyric_line_t *add_line(lyric_sheet_t *sheet, uint32_t start, const char *text)
{
    if (sheet->count == MAX_LINES) return NULL;
    text = skip_space(text);
    if (!*text) return NULL;
    char cleaned[LYRIC_LINE_MAX];
    size_t len = text_bytes(text, sizeof(cleaned) - 1);
    memcpy(cleaned, text, len);
    cleaned[len] = 0;
    strip_translation(cleaned);
    len = trim_end(cleaned);
    if (!len) return NULL;
    if (sheet->count == sheet->capacity) {
        int cap = sheet->capacity ? sheet->capacity * 2 : 32;
        if (cap > MAX_LINES) cap = MAX_LINES;
        lyric_line_t *lines = heap_caps_realloc(sheet->lines, cap * sizeof(*lines),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!lines) return NULL;
        sheet->lines = lines;
        sheet->capacity = cap;
    }
    lyric_line_t *l = &sheet->lines[sheet->count];
    memset(l, 0, sizeof(*l));
    l->start_ms = start;
    l->order = sheet->count++;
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

static void parse_lrc(lyric_sheet_t *sheet, const char *raw)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        const char *first = skip_space(line);
        if (strncasecmp(first, "[offset:", 8) == 0) {
            const char *number = first + 8;
            char *end;
            long long offset = strtoll(number, &end, 10);
            if (end != number && *skip_space(end) == ']' && offset >= INT32_MIN && offset <= INT32_MAX)
                sheet->lrc_offset_ms = (int32_t)offset;
            continue;
        }
        const char *text = first;
        const char *after;
        uint32_t time;
        while ((after = parse_time(text, &time)) != NULL) text = after;
        for (const char *tag = first; tag < text;) {
            tag = parse_time(tag, &time);
            add_line(sheet, time, text);
        }
    }
    heap_caps_free(copy);
}

/* YRC word boundaries are absolute times. Only a complete tag ends a word,
 * since the lyric itself can contain text like "(2020)". */
static const char *parse_word_tag(const char *tag, lyric_word_t *word)
{
    unsigned start, duration;
    int consumed = 0;
    if (sscanf(tag, "(%u,%u,%*d)%n", &start, &duration, &consumed) != 2 || !consumed) {
        if (sscanf(tag, "(%u,%u)%n", &start, &duration, &consumed) != 2 || !consumed) return NULL;
    }
    uint64_t end = (uint64_t)start + duration;
    *word = (lyric_word_t){
        .start_ms = start, .end_ms = end > UINT32_MAX ? UINT32_MAX : (uint32_t)end,
    };
    return tag + consumed;
}

static void parse_yrc(lyric_sheet_t *sheet, const char *raw)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        line = (char *)skip_space(line);
        if (line[0] != '[') continue;
        unsigned start;
        int consumed = 0;
        if (sscanf(line, "[%u,%*u]%n", &start, &consumed) != 1 || !consumed) continue;
        lyric_line_t tmp = {0};
        lyric_word_t word;
        const char *p = parse_word_tag(skip_space(line + consumed), &word);
        size_t off = 0;
        while (p) {
            lyric_word_t next_word;
            const char *next_text = NULL;
            const char *next = strchr(p, '(');
            while (next && !(next_text = parse_word_tag(next, &next_word))) next = strchr(next + 1, '(');
            size_t len = next ? (size_t)(next - p) : strlen(p);
            size_t room = sizeof(tmp.text) - 1 - off;
            size_t copied = len <= room ? len : text_bytes(p, room);
            memcpy(tmp.text + off, p, copied);
            if (tmp.word_count < MAX_WORDS && copied) {
                word.offset = (uint16_t)off;
                word.length = (uint16_t)copied;
                tmp.words[tmp.word_count++] = word;
            }
            off += copied;
            if (!next_text || copied < len) break;
            word = next_word;
            p = next_text;
        }
        lyric_line_t *dst = add_line(sheet, start, tmp.text);
        if (dst) {
            size_t leading = skip_space(tmp.text) - tmp.text;
            size_t limit = leading + strlen(dst->text);
            for (int i = 0; i < tmp.word_count && tmp.words[i].offset < limit; i++) {
                word = tmp.words[i];
                size_t begin = word.offset > leading ? word.offset : leading;
                size_t end = (size_t)word.offset + word.length;
                if (end > limit) end = limit;
                if (begin >= end) continue;
                word.offset = (uint16_t)(begin - leading);
                word.length = (uint16_t)(end - begin);
                dst->words[dst->word_count++] = word;
            }
        }
    }
    heap_caps_free(copy);
}

static lyric_sheet_t *finish_sheet(lyric_sheet_t *sheet)
{
    if (sheet->count == 0) {
        lyrics_sheet_free(sheet);
        return NULL;
    }
    lyric_line_t *lines = sheet->lines;
    qsort(lines, sheet->count, sizeof(*lines), cmp_line);
    /* The earliest entry in the file wins when the same timestamp has a
     * second line (translation), even when translations are appended later. */
    int count = 1;
    for (int i = 1; i < sheet->count; i++) {
        if (lines[i].start_ms == lines[count - 1].start_ms) continue;
        if (i != count) lines[count] = lines[i];
        count++;
    }
    sheet->count = count;
    return sheet;
}

void lyrics_sheet_free(lyric_sheet_t *sheet)
{
    if (!sheet) return;
    heap_caps_free(sheet->lines);
    heap_caps_free(sheet);
}

void lyrics_take(lyric_sheet_t **sheet)
{
    lock();
    lyric_sheet_t *old = s_current;
    s_current = *sheet;
    int count = s_current ? s_current->count : 0;
    *sheet = NULL;
    unlock();
    lyrics_sheet_free(old);
    if (count) ESP_LOGI(TAG, "loaded %d lyric lines", count);
}

void lyrics_clear(void)
{
    lyric_sheet_t *empty = NULL;
    lyrics_take(&empty);
}

lyric_sheet_t *lyrics_prepare_remote(const char *lrc, const char *yrc)
{
    if ((!lrc || !lrc[0]) && (!yrc || !yrc[0])) return NULL;
    lyric_sheet_t *sheet = heap_caps_calloc(1, sizeof(*sheet), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sheet) return NULL;
    parse_yrc(sheet, yrc);
    if (sheet->count == 0) parse_lrc(sheet, lrc);
    return finish_sheet(sheet);
}

esp_err_t lyrics_load_remote(const char *lrc, const char *yrc)
{
    lyric_sheet_t *sheet = lyrics_prepare_remote(lrc, yrc);
    esp_err_t err = sheet ? ESP_OK : ESP_ERR_NOT_FOUND;
    lyrics_take(&sheet);
    return err;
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
    esp_err_t err = lyrics_load_remote(buf, NULL);
    heap_caps_free(buf);
    return err;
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
static void parse_plain(lyric_sheet_t *sheet, const char *raw, uint32_t duration_ms)
{
    if (!raw) return;
    char *copy = heap_caps_malloc(strlen(raw) + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    strcpy(copy, raw);

    char *save = NULL;
    for (char *p = strtok_r(copy, "\r\n", &save); p; p = strtok_r(NULL, "\r\n", &save)) {
        const char *text = skip_space(p);
        if (*text != '[') add_line(sheet, 0, text);
    }
    heap_caps_free(copy);
    if (!sheet->count) return;
    uint32_t usable = duration_ms > 6000 ? duration_ms - 4000 : 176000;
    uint32_t step = usable / (uint32_t)sheet->count;
    if (step < 1200) step = 1200;
    for (int i = 0; i < sheet->count; i++) sheet->lines[i].start_ms = 2000 + (uint32_t)i * step;
}

lyric_sheet_t *lyrics_prepare_text(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0]) return NULL;
    lyric_sheet_t *sheet = heap_caps_calloc(1, sizeof(*sheet), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sheet) return NULL;
    if (has_timed_line(text)) parse_lrc(sheet, text);
    else parse_plain(sheet, text, duration_ms);
    return finish_sheet(sheet);
}

esp_err_t lyrics_load_text(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0]) return ESP_ERR_INVALID_ARG;
    lyric_sheet_t *sheet = lyrics_prepare_text(text, duration_ms);
    esp_err_t err = sheet ? ESP_OK : ESP_ERR_NOT_FOUND;
    lyrics_take(&sheet);
    return err;
}

int lyrics_count(void)
{
    lock();
    int n = s_current ? s_current->count : 0;
    unlock();
    return n;
}

const char *lyrics_line(int index)
{
    if (!s_current || index < 0 || index >= s_current->count) return "";
    return s_current->lines[index].text;
}

int lyrics_current(uint32_t pos_ms, char *now, size_t now_len, lyric_highlight_t *highlight)
{
    lock();
    /* Positive LRC offsets advance the lyric clock. YRC uses its own absolute times. */
    const lyric_sheet_t *sheet = s_current;
    int64_t time = (int64_t)pos_ms + (sheet ? sheet->lrc_offset_ms : 0);
    int count = sheet ? sheet->count : 0;
    int lo = 0, hi = count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (sheet->lines[mid].start_ms <= time) lo = mid + 1;
        else hi = mid;
    }
    /* Preview the first line before its timestamp without highlighting it. */
    int idx = lo > 0 ? lo - 1 : (count > 0 ? 0 : -1);
    const lyric_line_t *line = idx >= 0 ? &sheet->lines[idx] : NULL;
    const char *text = line ? line->text : "";
    size_t len = strlen(text);
    if (now && now_len) {
        if (len >= now_len) len = text_bytes(text, now_len - 1);
        memcpy(now, text, len);
        now[len] = '\0';
    }
    if (highlight) {
        *highlight = (lyric_highlight_t){.timed = line && line->word_count > 0};
        if (lo > 0) {
            for (int i = line->word_count - 1; i >= 0; i--) {
                const lyric_word_t *word = &line->words[i];
                if (time < word->start_ms || time >= word->end_ms || word->offset >= len) continue;
                highlight->offset = word->offset;
                size_t available = len - word->offset;
                highlight->length = word->length <= available ? word->length : (uint16_t)available;
                break;
            }
        }
    }
    unlock();
    return idx;
}

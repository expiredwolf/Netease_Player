#include "ime.h"
#include "board.h"
#include "sd_card.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ime";

#define MAX_SPELLING 63
#define MAX_SYLLABLE_LEN 6

typedef struct {
    const char *key;
    const char *text;
    uint64_t syllable_starts;
} dict_entry_t;

typedef struct {
    char *buf;
    dict_entry_t *entries;
    int count;
} text_dict_t;

static text_dict_t s_chars, s_phrases, s_shuang, s_english;
static uint32_t s_mount_generation;
static uint32_t s_syllables[1024];
static size_t s_n_syllables;

static size_t utf8_char_len(const char *s)
{
    unsigned char c = (unsigned char)s[0];
    if (c >= 0xc2 && c <= 0xdf) return 2;
    if (c >= 0xe0 && c <= 0xef) return 3;
    if (c >= 0xf0 && c <= 0xf4) return 4;
    return c > 0 && c < 0x80 ? 1 : 0;
}

static int character_count(const char *text)
{
    int count = 0;
    while (*text) {
        size_t len = utf8_char_len(text);
        if (!len || (len == 1 && (unsigned char)*text <= ' ')) return 0;
        for (size_t i = 1; i < len; i++) {
            if (((unsigned char)text[i] & 0xc0) != 0x80) return 0;
        }
        text += len;
        count++;
    }
    return count;
}

static bool letters_only(const char *text)
{
    size_t len = strspn(text, "abcdefghijklmnopqrstuvwxyz");
    return len > 0 && len <= MAX_SPELLING && text[len] == 0;
}

static void load_text(const char *path, text_dict_t *dict)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    rewind(f);
    if (len <= 0 || len > 2 * 1024 * 1024) {
        fclose(f);
        return;
    }
    char *buf = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t got = buf ? fread(buf, 1, len, f) : 0;
    fclose(f);
    if (got != (size_t)len || memchr(buf, 0, got)) {
        heap_caps_free(buf);
        return;
    }
    buf[got] = 0;
    int rows = 1;
    for (size_t i = 0; i < got; i++) if (buf[i] == '\n') rows++;
    dict_entry_t *entries = heap_caps_calloc(rows, sizeof(*entries), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!entries) {
        heap_caps_free(buf);
        return;
    }

    char *start = strncmp(buf, "\xef\xbb\xbf", 3) == 0 ? buf + 3 : buf;
    char *save = NULL;
    int count = 0;
    for (char *line = strtok_r(start, "\r\n", &save); line && count < rows;
         line = strtok_r(NULL, "\r\n", &save)) {
        char *text = line;
        if (dict != &s_english) {
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = 0;
            text = tab + 1;
        }
        if (!letters_only(line)) continue;
        if (dict == &s_shuang && (strlen(line) != 2 || !letters_only(text) ||
                                  strlen(text) > MAX_SYLLABLE_LEN)) continue;
        if (dict == &s_chars && !character_count(text)) continue;
        if (dict == &s_phrases && (character_count(text) < 2 || strlen(text) >= sizeof(((ime_candidate_t *)0)->text)))
            continue;
        entries[count++] = (dict_entry_t){.key = line, .text = text};
    }
    if (!count) {
        heap_caps_free(entries);
        heap_caps_free(buf);
        return;
    }
    *dict = (text_dict_t){.buf = buf, .entries = entries, .count = count};
    ESP_LOGI(TAG, "%s: %d entries", path, count);
}

static void clear_dict(text_dict_t *dict)
{
    heap_caps_free(dict->entries);
    heap_caps_free(dict->buf);
    *dict = (text_dict_t){0};
}

/* Base 27 encodes up to six letters without a hash collision. */
static uint32_t syllable_code(const char *s, size_t len)
{
    uint32_t code = 0;
    for (size_t i = 0; i < len; i++) code = code * 27 + (uint32_t)(s[i] - 'a' + 1);
    return code;
}

static int compare_codes(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void index_syllables(const text_dict_t *dict, bool use_value)
{
    for (int i = 0; i < dict->count && s_n_syllables < sizeof(s_syllables) / sizeof(s_syllables[0]); i++) {
        const char *s = use_value ? dict->entries[i].text : dict->entries[i].key;
        size_t len = strlen(s);
        if (len > MAX_SYLLABLE_LEN || (len == 1 && !strchr("aeo", s[0]))) continue;
        s_syllables[s_n_syllables++] = syllable_code(s, len);
    }
}

void ime_init(void)
{
    if (!sd_card_is_mounted()) return;
    uint32_t generation = sd_card_mount_generation();
    if (s_mount_generation == generation) return;

    clear_dict(&s_chars);
    clear_dict(&s_phrases);
    clear_dict(&s_shuang);
    clear_dict(&s_english);
    load_text(SD_IME_DIR "/char_dict.txt", &s_chars);
    load_text(SD_IME_DIR "/phrase_dict.txt", &s_phrases);
    load_text(SD_IME_DIR "/shuangpin_xiaohe.txt", &s_shuang);
    load_text(SD_IME_DIR "/english_dict.txt", &s_english);
    s_n_syllables = 0;
    index_syllables(&s_chars, false);
    index_syllables(&s_shuang, true);
    qsort(s_syllables, s_n_syllables, sizeof(s_syllables[0]), compare_codes);
    s_mount_generation = generation;
}

static void add_candidate(ime_candidate_t *out, int *count, int max, const char *text, size_t len)
{
    if (*count >= max || !len || len >= sizeof(out[0].text)) return;
    for (int i = 0; i < *count; i++) {
        if (strlen(out[i].text) == len && memcmp(out[i].text, text, len) == 0) return;
    }
    memcpy(out[*count].text, text, len);
    out[*count].text[len] = 0;
    (*count)++;
}

static int digit_of(char c)
{
    static const char digits[] = "22233344455566677778889999";
    return c >= 'a' && c <= 'z' ? digits[c - 'a'] : 0;
}

static bool spelling_matches(const char *spelling, const char *comp, bool k9, bool exact)
{
    while (*comp) {
        if ((k9 ? digit_of(*spelling) : *spelling) != *comp) return false;
        spelling++;
        comp++;
    }
    return !exact || *spelling == 0;
}

static bool lookup_chars(const char *comp, bool k9, bool exact,
                         ime_candidate_t *out, int *count, int max)
{
    bool matched = false;
    /* For an unfinished syllable, show the top character of each matching
     * syllable before lower-ranked homophones from the same row. */
    const char *remaining[64];
    int rows = 0;
    for (int i = 0; i < s_chars.count && *count < max; i++) {
        const dict_entry_t *entry = &s_chars.entries[i];
        if (!spelling_matches(entry->key, comp, k9, exact)) continue;
        matched = true;
        const char *p = entry->text;
        if (exact) {
            while (*p && *count < max) {
                size_t len = utf8_char_len(p);
                add_candidate(out, count, max, p, len);
                p += len;
            }
        } else if (rows < sizeof(remaining) / sizeof(remaining[0])) {
            remaining[rows++] = p;
        }
    }
    while (rows > 0 && *count < max) {
        int next = 0;
        for (int i = 0; i < rows && *count < max; i++) {
            const char *p = remaining[i];
            size_t len = utf8_char_len(p);
            add_candidate(out, count, max, p, len);
            if (p[len]) remaining[next++] = p + len;
        }
        rows = next;
    }
    return matched;
}

/* Legacy SD dictionaries store concatenated pinyin. Split it into as many
 * valid syllables as there are characters in the phrase (e.g. ni+hao). */
static uint64_t phrase_syllables(dict_entry_t *entry)
{
    if (entry->syllable_starts) return entry->syllable_starts;
    size_t len = strlen(entry->key);
    int count = character_count(entry->text);
    uint64_t suffix[MAX_SPELLING + 1] = {0};
    uint8_t matches[MAX_SPELLING] = {0};
    suffix[len] = 1;
    for (int i = (int)len - 1; i >= 0; i--) {
        for (size_t n = 1; n <= MAX_SYLLABLE_LEN && i + n <= len; n++) {
            if (!suffix[i + n]) continue;
            uint32_t code = syllable_code(entry->key + i, n);
            if (bsearch(&code, s_syllables, s_n_syllables, sizeof(code), compare_codes)) {
                matches[i] |= 1U << n;
                suffix[i] |= suffix[i + n] << 1;
            }
        }
    }
    uint64_t starts = 1;
    if (suffix[0] & (UINT64_C(1) << count)) {
        for (size_t i = 0; count > 0; count--) {
            starts |= UINT64_C(1) << i;
            for (int n = MAX_SYLLABLE_LEN; n > 0; n--) {
                if ((matches[i] & (1U << n)) && (suffix[i + n] & (UINT64_C(1) << (count - 1)))) {
                    i += n;
                    break;
                }
            }
        }
    }
    entry->syllable_starts = starts;
    return starts;
}

static bool abbreviated_match(dict_entry_t *entry, const char *comp)
{
    if (entry->key[0] != comp[0]) return false;
    uint64_t starts = phrase_syllables(entry);
    while (*comp && starts) {
        unsigned i = (unsigned)__builtin_ctzll(starts);
        if (entry->key[i] != *comp++) return false;
        starts &= starts - 1;
    }
    return *comp == 0;
}

static void lookup_pinyin(const char *comp, bool k9, ime_candidate_t *out, int *count, int max)
{
    if (!s_chars.count) return;
    if (lookup_chars(comp, k9, true, out, count, max) ||
        lookup_chars(comp, k9, false, out, count, max) || !comp[1]) return;

    for (int i = 0; i < s_phrases.count && *count < max; i++) {
        const dict_entry_t *entry = &s_phrases.entries[i];
        if (spelling_matches(entry->key, comp, k9, true))
            add_candidate(out, count, max, entry->text, strlen(entry->text));
    }
    for (int i = 0; i < s_phrases.count && *count < max; i++) {
        dict_entry_t *entry = &s_phrases.entries[i];
        if (spelling_matches(entry->key, comp, k9, false) ||
            (!k9 && abbreviated_match(entry, comp)))
            add_candidate(out, count, max, entry->text, strlen(entry->text));
    }
}

static void lookup_shuang(const char *comp, ime_candidate_t *out, int *count, int max)
{
    if (!s_shuang.count) return;
    if (comp[1] == 0) {
        lookup_pinyin(comp, false, out, count, max);
        return;
    }
    char full[8][MAX_SPELLING + 1] = {{0}};
    int variants = 1;
    while (comp[0] && comp[1]) {
        char next[8][MAX_SPELLING + 1];
        int nnext = 0;
        for (int i = 0; i < s_shuang.count && nnext < 8; i++) {
            const dict_entry_t *entry = &s_shuang.entries[i];
            if (strncmp(entry->key, comp, 2) != 0) continue;
            size_t syllable_len = strlen(entry->text);
            for (int j = 0; j < variants && nnext < 8; j++) {
                size_t len = strlen(full[j]);
                if (len + syllable_len > MAX_SPELLING) continue;
                memcpy(next[nnext], full[j], len);
                memcpy(next[nnext] + len, entry->text, syllable_len + 1);
                nnext++;
            }
        }
        if (!nnext) return;
        memcpy(full, next, nnext * sizeof(next[0]));
        variants = nnext;
        comp += 2;
    }
    for (int i = 0; i < variants && *count < max; i++) {
        size_t len = strlen(full[i]);
        if (*comp && len < MAX_SPELLING) {
            full[i][len++] = *comp;
            full[i][len] = 0;
        }
        lookup_pinyin(full[i], false, out, count, max);
    }
}

static void lookup_english(const char *comp, bool k9, ime_candidate_t *out, int *count, int max)
{
    if (!s_english.count) return;
    if (comp[1] == 0) {
        for (char c = 'a'; c <= 'z'; c++) {
            if ((k9 ? digit_of(c) : c) == comp[0]) add_candidate(out, count, max, &c, 1);
        }
        return;
    }
    for (int i = 0; i < s_english.count && *count < max; i++) {
        const char *word = s_english.entries[i].key;
        if (spelling_matches(word, comp, k9, false))
            add_candidate(out, count, max, word, strlen(word));
    }
}

int ime_lookup(const char *comp, ime_mode_t mode, bool english, ime_candidate_t *out, int max)
{
    if (!comp || !comp[0] || !out || max <= 0 || !sd_card_is_mounted()) return 0;
    ime_init();
    int count = 0;
    if (english) lookup_english(comp, mode == IME_MODE_K9, out, &count, max);
    else if (mode == IME_MODE_SHUANGPIN) lookup_shuang(comp, out, &count, max);
    else lookup_pinyin(comp, mode == IME_MODE_K9, out, &count, max);
    return count;
}

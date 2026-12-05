#include "ime.h"
#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static const char *TAG = "ime";

typedef struct {
    char *buf;
    char **lines;
    int count;
} text_dict_t;

static text_dict_t s_chars;
static text_dict_t s_phrases;
static text_dict_t s_assoc;
static text_dict_t s_shuang;
static bool s_ready;

static bool load_text(const char *path, text_dict_t *d)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "missing %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 2 * 1024 * 1024) { fclose(f); return false; }
    char *buf = heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) { fclose(f); return false; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    int lines = 1;
    for (size_t i = 0; i < got; i++) if (buf[i] == '\n') lines++;
    char **arr = heap_caps_malloc((size_t)lines * sizeof(char *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) { heap_caps_free(buf); return false; }
    int k = 0;
    char *save = NULL;
    for (char *p = strtok_r(buf, "\r\n", &save); p && k < lines; p = strtok_r(NULL, "\r\n", &save)) {
        if (p[0] && p[0] != '#') arr[k++] = p;
    }
    d->buf = buf;
    d->lines = arr;
    d->count = k;
    ESP_LOGI(TAG, "%s: %d entries", path, k);
    return true;
}

bool ime_init(void)
{
    s_ready = load_text(SD_IME_DIR "/char_dict.txt", &s_chars);
    s_ready = load_text(SD_IME_DIR "/phrase_dict.txt", &s_phrases) || s_ready;
    /* Word association is intentionally disabled: candidates come only from
     * the typed pinyin/shuangpin composition. */
    load_text(SD_IME_DIR "/shuangpin_xiaohe.txt", &s_shuang);
    return s_ready;
}

bool ime_ready(void) { return s_ready; }

static size_t utf8_char_len(const char *s)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static void add_cand(ime_candidate_t *out, int *n, int max, const char *text, const char *py)
{
    if (!text || !text[0] || *n >= max) return;
    for (int i = 0; i < *n; i++) if (strcmp(out[i].text, text) == 0) return;
    snprintf(out[*n].text, sizeof(out[*n].text), "%s", text);
    snprintf(out[*n].pinyin, sizeof(out[*n].pinyin), "%s", py ? py : "");
    (*n)++;
}

static void lookup_full(const char *comp, ime_candidate_t *out, int *n, int max)
{
    size_t clen = strlen(comp);
    for (int i = 0; i < s_phrases.count && *n < max; i++) {
        char *line = s_phrases.lines[i];
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        size_t plen = (size_t)(tab - line);
        if (plen == clen && strncmp(line, comp, clen) == 0) {
            add_cand(out, n, max, tab + 1, comp);
        }
    }
    for (int i = 0; i < s_phrases.count && *n < max; i++) {
        char *line = s_phrases.lines[i];
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        size_t plen = (size_t)(tab - line);
        if (plen > clen && strncmp(line, comp, clen) == 0) {
            add_cand(out, n, max, tab + 1, line);
        }
    }
    for (int i = 0; i < s_chars.count && *n < max; i++) {
        char *line = s_chars.lines[i];
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        size_t plen = (size_t)(tab - line);
        if (plen == clen && strncmp(line, comp, clen) == 0) {
            for (char *p = tab + 1; *p && *n < max;) {
                int l = (int)utf8_char_len(p);
                char ch[8] = {0};
                memcpy(ch, p, l > 7 ? 7 : (size_t)l);
                add_cand(out, n, max, ch, comp);
                p += l;
            }
        }
    }
}

static int digit_of(char c)
{
    if (c >= 'a' && c <= 'c') return 2;
    if (c >= 'd' && c <= 'f') return 3;
    if (c >= 'g' && c <= 'i') return 4;
    if (c >= 'j' && c <= 'l') return 5;
    if (c >= 'm' && c <= 'o') return 6;
    if (c >= 'p' && c <= 's') return 7;
    if (c >= 't' && c <= 'v') return 8;
    if (c >= 'w' && c <= 'z') return 9;
    return 0;
}

static bool t9_match(const char *py, const char *digits)
{
    size_t n = strlen(digits);
    for (size_t i = 0; i < n; i++) {
        if (!py[i]) return false;
        if (digit_of(py[i]) != digits[i] - '0') return false;
    }
    return n > 0;
}

static void lookup_t9(const char *digits, ime_candidate_t *out, int *n, int max)
{
    for (int i = 0; i < s_phrases.count && *n < max; i++) {
        char *line = s_phrases.lines[i];
        char *tab = strchr(line, '\t');
        if (tab && t9_match(line, digits)) add_cand(out, n, max, tab + 1, line);
    }
    for (int i = 0; i < s_chars.count && *n < max; i++) {
        char *line = s_chars.lines[i];
        char *tab = strchr(line, '\t');
        if (!tab || !t9_match(line, digits)) continue;
        for (char *p = tab + 1; *p && *n < max;) {
            int l = (int)utf8_char_len(p);
            char ch[8] = {0};
            memcpy(ch, p, l > 7 ? 7 : (size_t)l);
            add_cand(out, n, max, ch, line);
            p += l;
        }
    }
}

static void lookup_shuang(const char *comp, ime_candidate_t *out, int *n, int max)
{
    size_t len = strlen(comp);
    if (len < 2 || (len & 1)) return;
    /* Build up to 8 full-pinyin combinations from 2-letter codes. */
    char full[8][64];
    int nfull = 1;
    full[0][0] = 0;
    for (size_t pos = 0; pos < len; pos += 2) {
        char code[3] = {comp[pos], comp[pos + 1], 0};
        char options[8][16];
        int no = 0;
        for (int i = 0; i < s_shuang.count && no < 8; i++) {
            char *line = s_shuang.lines[i];
            if (line[0] == code[0] && line[1] == code[1] && line[2] == '\t') {
                snprintf(options[no++], sizeof(options[0]), "%s", line + 3);
            }
        }
        if (!no) return;
        int nnew = 0;
        char next[8][64];
        for (int a = 0; a < nfull && nnew < 8; a++) {
            for (int b = 0; b < no && nnew < 8; b++) {
                size_t la = strlen(full[a]), lb = strlen(options[b]);
                if (la + lb < sizeof(next[0])) {
                    memcpy(next[nnew], full[a], la);
                    memcpy(next[nnew] + la, options[b], lb + 1);
                }
                nnew++;
            }
        }
        nfull = nnew;
        for (int i = 0; i < nfull; i++) {
            size_t l = strlen(next[i]);
            if (l >= sizeof(full[0])) l = sizeof(full[0]) - 1;
            memcpy(full[i], next[i], l);
            full[i][l] = 0;
        }
    }
    for (int i = 0; i < nfull && *n < max; i++) lookup_full(full[i], out, n, max);
}

int ime_lookup(const char *comp, int mode, ime_candidate_t *out, int max)
{
    if (!out || max <= 0) return 0;
    int n = 0;
    if (!comp || !comp[0] || !s_ready) return 0;
    if (mode == IME_MODE_SHUANGPIN) lookup_shuang(comp, out, &n, max);
    else if (mode == IME_MODE_K9) lookup_t9(comp, out, &n, max);
    else lookup_full(comp, out, &n, max);
    return n;
}

int ime_assoc(const char *word, ime_candidate_t *out, int max)
{
    if (!word || !word[0] || !out || max <= 0 || !s_assoc.count) return 0;
    size_t clen = utf8_char_len(word);
    int n = 0;
    for (int i = 0; i < s_assoc.count && n < max; i++) {
        char *line = s_assoc.lines[i];
        if (strncmp(line, word, clen) != 0 || line[clen] != '\t') continue;
        char *p = line + clen + 1;
        while (*p && n < max) {
            char *comma = strchr(p, ',');
            size_t l = comma ? (size_t)(comma - p) : strlen(p);
            char tmp[64] = {0};
            if (l >= sizeof(tmp)) l = sizeof(tmp) - 1;
            memcpy(tmp, p, l);
            add_cand(out, &n, max, tmp, word);
            if (!comma) break;
            p = comma + 1;
        }
        break;
    }
    return n;
}

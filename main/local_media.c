#include "local_media.h"
#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <dirent.h>
#include <sys/stat.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "local";

#define MAX_TAG_ALLOC   (8 * 1024 * 1024)
#define MAX_COVER_ALLOC (8 * 1024 * 1024)
#define MAX_LYRICS_ALLOC (512 * 1024)

typedef struct {
    char *lyrics;
    uint8_t *cover;
    size_t cover_len;
    bool (*cancel)(void *);
    void *cancel_user;
} extras_t;

static bool canceled(const extras_t *ex)
{
    return ex && ex->cancel && ex->cancel(ex->cancel_user);
}

static size_t read_metadata_bytes(FILE *f, uint8_t *buf, size_t len, const extras_t *ex)
{
    if (!ex) return fread(buf, 1, len, f);
    size_t off = 0;
    while (off < len && !canceled(ex)) {
        size_t block = len - off < 8192 ? len - off : 8192;
        size_t read = fread(buf + off, 1, block, f);
        off += read;
        if (read < block) break;
    }
    return off;
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t be64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}

static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) | (p[3] & 0x7F);
}

static void trim_text(char *s)
{
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == 0))
        s[--n] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

/* Copy UTF-8 without leaving half a multi-byte character at the end. */
static void copy_utf8_trunc(char *dst, size_t cap, const char *src, size_t len)
{
    if (!dst || cap == 0) return;
    size_t max = len < cap - 1 ? len : cap - 1;
    while (max > 0 && max < len && ((unsigned char)src[max] & 0xC0) == 0x80)
        max--;
    memcpy(dst, src, max);
    dst[max] = 0;
}

static size_t put_utf8(char *dst, size_t cap, size_t o, uint32_t cp)
{
    if (cp < 0x80) {
        if (o + 1 < cap) dst[o++] = (char)cp;
    } else if (cp < 0x800) {
        if (o + 2 < cap) {
            dst[o++] = (char)(0xC0 | (cp >> 6));
            dst[o++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp < 0x10000) {
        if (o + 3 < cap) {
            dst[o++] = (char)(0xE0 | (cp >> 12));
            dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[o++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp <= 0x10FFFF) {
        if (o + 4 < cap) {
            dst[o++] = (char)(0xF0 | (cp >> 18));
            dst[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    return o;
}

/* ID3v2 text encodings: 0 Latin-1, 1 UTF-16 with BOM, 2 UTF-16BE,
 * 3 UTF-8.  Chinese tags are commonly UTF-16, which the old code dropped. */
static void decode_id3_text(char *dst, size_t cap, uint8_t enc,
                            const uint8_t *src, size_t len)
{
    if (!dst || cap == 0) return;
    size_t o = 0;
    if ((enc == 1 || enc == 2) && len >= 2) {
        bool little = false;
        if (enc == 1) {
            if (src[0] == 0xFF && src[1] == 0xFE) {
                little = true;
                src += 2; len -= 2;
            } else if (src[0] == 0xFE && src[1] == 0xFF) {
                little = false;
                src += 2; len -= 2;
            } else {
                /* Missing BOM: guess from the first ASCII character. */
                little = !(src[0] == 0 && src[1] != 0);
            }
        }
        for (size_t i = 0; i + 1 < len; i += 2) {
            uint32_t u = little ? ((uint32_t)src[i] | ((uint32_t)src[i + 1] << 8))
                                : (((uint32_t)src[i] << 8) | src[i + 1]);
            if (u == 0) break;
            if (u >= 0xD800 && u <= 0xDBFF && i + 3 < len) {
                uint32_t lo = little
                    ? ((uint32_t)src[i + 2] | ((uint32_t)src[i + 3] << 8))
                    : (((uint32_t)src[i + 2] << 8) | src[i + 3]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            o = put_utf8(dst, cap, o, u);
        }
    } else if (enc == 3) {
        size_t n = 0;
        while (n < len && src[n]) n++;
        copy_utf8_trunc(dst, cap, (const char *)src, n);
        o = strlen(dst);
    } else {
        for (size_t i = 0; i < len && src[i]; i++) {
            uint8_t c = src[i];
            if (c < 0x80) {
                if (o + 1 < cap) dst[o++] = (char)c;
            } else {
                if (o + 2 < cap) {
                    dst[o++] = (char)(0xC0 | (c >> 6));
                    dst[o++] = (char)(0x80 | (c & 0x3F));
                }
            }
        }
    }
    dst[o] = 0;
    trim_text(dst);
}

static size_t id3_skip_string(const uint8_t *buf, size_t len, size_t p, uint8_t enc)
{
    if (enc == 1 || enc == 2) {
        while (p + 1 < len && (buf[p] || buf[p + 1])) p += 2;
        if (p + 1 < len) p += 2;
    } else {
        while (p < len && buf[p]) p++;
        if (p < len) p++;
    }
    return p;
}

static void copy_cover(const uint8_t *data, size_t len, extras_t *ex)
{
    if (ex->cover || canceled(ex) || len < 16 || len > MAX_COVER_ALLOC ||
        (memcmp(data, "\xff\xd8\xff", 3) != 0 &&
         memcmp(data, "\x89PNG\r\n\x1a\n", 8) != 0)) return;
    ex->cover = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ex->cover) return;
    memcpy(ex->cover, data, len);
    ex->cover_len = len;
}

static bool id3_picture(const uint8_t *buf, size_t len, const uint8_t **data, size_t *data_len)
{
    if (len < 6) return false;
    uint8_t enc = buf[0];
    size_t p = 1;
    while (p < len && buf[p]) p++;
    if (p >= len) return false;
    p++;                                  /* MIME terminator */
    if (p >= len) return false;
    p++;                                  /* picture type */
    p = id3_skip_string(buf, len, p, enc);
    if (p >= len) return false;
    *data = buf + p;
    *data_len = len - p;
    return *data_len > 0;
}

static void read_id3v1(FILE *f, local_file_t *out)
{
    uint8_t b[128];
    if (fseek(f, -128, SEEK_END) != 0) return;
    if (fread(b, 1, sizeof(b), f) != sizeof(b) || memcmp(b, "TAG", 3) != 0) return;
    char tmp[32];
    if (!out->name[0]) {
        decode_id3_text(tmp, sizeof(tmp), 0, b + 3, 30);
        if (tmp[0]) snprintf(out->name, sizeof(out->name), "%s", tmp);
    }
    if (!out->artist[0]) {
        decode_id3_text(tmp, sizeof(tmp), 0, b + 33, 30);
        if (tmp[0]) snprintf(out->artist, sizeof(out->artist), "%s", tmp);
    }
    if (!out->album[0]) {
        decode_id3_text(tmp, sizeof(tmp), 0, b + 63, 30);
        if (tmp[0]) snprintf(out->album, sizeof(out->album), "%s", tmp);
    }
}

static void parse_mp3_stream_info(FILE *f, long tag_end, long file_size,
                                  local_file_t *out)
{
    if (tag_end < 0 || tag_end >= file_size) return;
    uint8_t *buf = heap_caps_malloc(64 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return;
    if (fseek(f, tag_end, SEEK_SET) != 0) { heap_caps_free(buf); return; }
    size_t n = fread(buf, 1, 64 * 1024, f);
    size_t off = 0;
    bool found = false;
    for (size_t i = 0; i + 4 < n; i++) {
        if (buf[i] != 0xFF || (buf[i + 1] & 0xE0) != 0xE0) continue;
        uint8_t b1 = buf[i + 1], b2 = buf[i + 2], b3 = buf[i + 3];
        int ver = (b1 >> 3) & 3;
        int layer = (b1 >> 1) & 3;
        int br_idx = (b2 >> 4) & 0xF;
        int sr_idx = (b2 >> 2) & 3;
        if (ver == 1 || layer == 0 || br_idx == 0 || br_idx == 15 || sr_idx == 3)
            continue;
        static const int br_mpeg1_l3[] = {0, 32, 40, 48, 56, 64, 80, 96,
                                          112, 128, 160, 192, 224, 256, 320, 0};
        static const int br_mpeg2_l3[] = {0, 8, 16, 24, 32, 40, 48, 56,
                                          64, 80, 96, 112, 128, 144, 160, 0};
        int kbps;
        if (layer != 1) {  /* layer III */
            kbps = (ver == 3) ? br_mpeg1_l3[br_idx] : br_mpeg2_l3[br_idx];
        } else {
            kbps = (ver == 3) ? br_mpeg1_l3[br_idx] : br_mpeg2_l3[br_idx];
        }
        static const int sr_mpeg1[] = {44100, 48000, 32000, 0};
        static const int sr_mpeg2[] = {22050, 24000, 16000, 0};
        static const int sr_mpeg25[] = {11025, 12000, 8000, 0};
        int rate = (ver == 3) ? sr_mpeg1[sr_idx] :
                   (ver == 2 ? sr_mpeg2[sr_idx] : sr_mpeg25[sr_idx]);
        if (!rate || !kbps) continue;
        out->sample_rate = (uint32_t)rate;
        out->bits = 16;
        out->channels = ((b3 >> 6) == 3) ? 1 : 2;
        long audio = file_size - tag_end;
        if (audio > 128) audio -= 128;   /* possible ID3v1 tag */
        out->duration_ms = (uint32_t)((int64_t)audio * 8 / kbps);
        found = true;
        off = i;
        ESP_LOGI(TAG, "MP3 info: %u Hz, %u ch, %d kbps, %u ms",
                 (unsigned)out->sample_rate, out->channels, kbps,
                 (unsigned)out->duration_ms);
        break;
    }
    (void)off;
    heap_caps_free(buf);
    (void)found;
}

static void parse_mp3(const char *path, local_file_t *out, extras_t *ex)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t h[10];
    long tag_end = 0;
    if (fread(h, 1, sizeof(h), f) == sizeof(h) && memcmp(h, "ID3", 3) == 0) {
        int ver = h[3];
        uint32_t size = syncsafe32(h + 6);
        if (size > 0 && size <= MAX_TAG_ALLOC) {
            uint8_t *buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (buf) {
                size_t got = read_metadata_bytes(f, buf, size, ex);
                size_t p = 0;
                if (ver >= 3 && (h[5] & 0x40) && got >= 4) {
                    uint32_t ext = (ver == 4) ? syncsafe32(buf) : be32(buf);
                    if (ext <= got) p = 4 + ext;
                }
                while (p < got && !canceled(ex)) {
                    char id[5] = {0};
                    uint32_t len = 0;
                    size_t hdr = 0;
                    if (ver == 2) {
                        if (p + 6 > got) break;
                        memcpy(id, buf + p, 3);
                        len = ((uint32_t)buf[p + 3] << 16) |
                              ((uint32_t)buf[p + 4] << 8) | buf[p + 5];
                        hdr = 6;
                    } else {
                        if (p + 10 > got) break;
                        memcpy(id, buf + p, 4);
                        len = (ver == 4) ? syncsafe32(buf + p + 4) : be32(buf + p + 4);
                        hdr = 10;
                    }
                    if (len == 0 || p + hdr + len > got) break;
                    const uint8_t *body = buf + p + hdr;
                    if (strcmp(id, "TIT2") == 0 || strcmp(id, "TT2") == 0) {
                        if (len > 1) {
                            char tmp[sizeof(out->name)];
                            decode_id3_text(tmp, sizeof(tmp), body[0], body + 1, len - 1);
                            if (tmp[0]) snprintf(out->name, sizeof(out->name), "%s", tmp);
                        }
                    } else if (strcmp(id, "TPE1") == 0 || strcmp(id, "TP1") == 0) {
                        if (len > 1) {
                            char tmp[sizeof(out->artist)];
                            decode_id3_text(tmp, sizeof(tmp), body[0], body + 1, len - 1);
                            if (tmp[0]) snprintf(out->artist, sizeof(out->artist), "%s", tmp);
                        }
                    } else if (strcmp(id, "TALB") == 0 || strcmp(id, "TAL") == 0) {
                        if (len > 1) {
                            char tmp[sizeof(out->album)];
                            decode_id3_text(tmp, sizeof(tmp), body[0], body + 1, len - 1);
                            if (tmp[0]) snprintf(out->album, sizeof(out->album), "%s", tmp);
                        }
                    } else if (ex && strcmp(id, "PIC") == 0) {
                        if (len > 6) {
                            uint8_t enc = body[0];
                            size_t sp = 4;        /* encoding + 3-byte format */
                            sp++;                 /* picture type */
                            sp = id3_skip_string(body, len, sp, enc);
                            if (sp < len)
                                copy_cover(body + sp, len - sp, ex);
                        }
                    } else if (ex && strcmp(id, "APIC") == 0) {
                        const uint8_t *data = NULL;
                        size_t dlen = 0;
                        if (id3_picture(body, len, &data, &dlen)) {
                            copy_cover(data, dlen, ex);
                        }
                    } else if (ex && strcmp(id, "TXXX") == 0) {
                        if (len > 3 && !ex->lyrics) {
                            uint8_t enc = body[0];
                            size_t sp = id3_skip_string(body, len, 1, enc);
                            if (sp < len) {
                                char desc[48];
                                decode_id3_text(desc, sizeof(desc), enc, body + 1,
                                                sp - 1);
                                if (strcasecmp(desc, "LYRICS") == 0 ||
                                    strcasecmp(desc, "UNSYNCEDLYRICS") == 0 ||
                                    strcasecmp(desc, "USLT") == 0 ||
                                    strcasecmp(desc, "LYRIC") == 0) {
                                    size_t lcap = (len - sp) * 2 + 1;
                                    if (lcap > MAX_LYRICS_ALLOC) lcap = MAX_LYRICS_ALLOC;
                                    char *lyr = heap_caps_malloc(lcap,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                                    if (lyr) {
                                        decode_id3_text(lyr, lcap, enc, body + sp,
                                                        len - sp);
                                        if (lyr[0]) {
                                            ex->lyrics = lyr;
                                        } else {
                                            heap_caps_free(lyr);
                                        }
                                    }
                                }
                            }
                        }
                    } else if (ex &&
                               (strcmp(id, "USLT") == 0 || strcmp(id, "ULT") == 0)) {
                        if (len > 5) {
                            uint8_t enc = body[0];
                            size_t sp = 1 + 3;  /* encoding + language */
                            sp = id3_skip_string(body, len, sp, enc);
                            if (sp < len && !ex->lyrics) {
                                size_t lcap = (len - sp) * 2 + 1;
                                if (lcap > MAX_LYRICS_ALLOC) lcap = MAX_LYRICS_ALLOC;
                                char *lyr = heap_caps_malloc(lcap,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                                if (lyr) {
                                    decode_id3_text(lyr, lcap, enc, body + sp, len - sp);
                                    if (lyr[0]) {
                                        ex->lyrics = lyr;
                                    } else {
                                        heap_caps_free(lyr);
                                    }
                                }
                            }
                        }
                    }
                    p += hdr + len;
                }
                heap_caps_free(buf);
            }
        }
        tag_end = 10 + (long)size;
        /* ID3v2.4 optional footer. */
        if (ver == 4 && (h[5] & 0x10)) tag_end += 10;
    }

    if (!ex) {
        if (!out->name[0] || !out->artist[0] || !out->album[0]) read_id3v1(f, out);
        parse_mp3_stream_info(f, tag_end, file_size, out);
    }
    fclose(f);
}

static void parse_flac(const char *path, local_file_t *out, extras_t *ex)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "fLaC", 4) != 0) {
        fclose(f);
        return;
    }
    bool last = false;
    while (!last && !canceled(ex)) {
        uint8_t bh[4];
        if (fread(bh, 1, 4, f) != 4) break;
        last = (bh[0] & 0x80) != 0;
        int type = bh[0] & 0x7F;
        uint32_t len = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | bh[3];
        if (type == 0 && len >= 34) {
            uint8_t si[34];
            if (fread(si, 1, 34, f) == 34) {
                uint64_t x = be64(si + 10);
                uint32_t rate = (uint32_t)((x >> 44) & 0xFFFFF);
                int channels = (int)((x >> 41) & 0x7) + 1;
                int bits = (int)((x >> 36) & 0x1F) + 1;
                uint64_t total = x & 0xFFFFFFFFFULL;
                out->sample_rate = rate;
                out->channels = (uint8_t)channels;
                out->bits = (uint16_t)bits;
                if (rate) out->duration_ms = (uint32_t)(total * 1000 / rate);
                ESP_LOGI(TAG, "FLAC info: %u Hz, %u ch, %u bit, %u ms",
                         (unsigned)rate, channels, bits, (unsigned)out->duration_ms);
            }
            if (len > 34) fseek(f, len - 34, SEEK_CUR);
        } else if (type == 4 && len > 8 && len <= 2 * 1024 * 1024) {
            uint8_t *buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!buf) { fseek(f, len, SEEK_CUR); continue; }
            size_t got = read_metadata_bytes(f, buf, len, ex);
            if (got >= 8) {
                uint32_t vl = le32(buf);
                if (vl <= got - 8) {
                    size_t p = 4 + vl;
                    uint32_t n = le32(buf + p);
                    p += 4;
                    for (uint32_t i = 0; i < n && p + 4 <= got && !canceled(ex); i++) {
                        uint32_t l = le32(buf + p);
                        p += 4;
                        if (l > got - p) break;
                        const char *field = (const char *)buf + p;
                        size_t key_len = 0;
                        while (key_len < l && field[key_len] != '=') key_len++;
                        if (key_len < l && key_len + 1 <= l) {
                            const char *val = field + key_len + 1;
                            size_t vlen = l - key_len - 1;
                            if (key_len == 5 && strncasecmp(field, "TITLE", 5) == 0) {
                                copy_utf8_trunc(out->name, sizeof(out->name), val, vlen);
                                trim_text(out->name);
                            } else if (key_len == 6 && strncasecmp(field, "ARTIST", 6) == 0) {
                                copy_utf8_trunc(out->artist, sizeof(out->artist), val, vlen);
                                trim_text(out->artist);
                            } else if (key_len == 5 && strncasecmp(field, "ALBUM", 5) == 0) {
                                copy_utf8_trunc(out->album, sizeof(out->album), val, vlen);
                                trim_text(out->album);
                            } else if (ex && !ex->lyrics &&
                                       ((key_len == 6 && strncasecmp(field, "LYRICS", 6) == 0) ||
                                        (key_len == 14 && strncasecmp(field, "UNSYNCEDLYRICS", 14) == 0))) {
                                if (vlen > MAX_LYRICS_ALLOC) vlen = MAX_LYRICS_ALLOC;
                                char *lyr = heap_caps_malloc(vlen + 1,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                                if (lyr) {
                                    memcpy(lyr, val, vlen);
                                    lyr[vlen] = 0;
                                    trim_text(lyr);
                                    if (lyr[0]) {
                                        ex->lyrics = lyr;
                                    } else {
                                        heap_caps_free(lyr);
                                    }
                                }
                            }
                        }
                        p += l;
                    }
                }
            }
            heap_caps_free(buf);
            if (got < len) fseek(f, (long)(len - got), SEEK_CUR);
        } else if (type == 6 && ex && !ex->cover && len > 32 && len <= MAX_COVER_ALLOC) {
            uint8_t *buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!buf) { fseek(f, len, SEEK_CUR); continue; }
            size_t got = read_metadata_bytes(f, buf, len, ex);
            if (got >= 32) {
                size_t p = 4;                     /* picture type */
                uint32_t mlen = be32(buf + p); p += 4;
                if (mlen <= got - p - 4) {
                    p += mlen;
                    uint32_t dlen = be32(buf + p); p += 4;
                    if (got - p >= 20 && dlen <= got - p - 20) {
                        p += dlen + 16;            /* description + dimensions */
                        uint32_t plen = be32(buf + p); p += 4;
                        if (plen <= got - p)
                            copy_cover(buf + p, plen, ex);
                    }
                }
            }
            heap_caps_free(buf);
            if (got < len) fseek(f, (long)(len - got), SEEK_CUR);
        } else {
            fseek(f, len, SEEK_CUR);
        }
    }
    fclose(f);
}

static bool is_audio(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".mp3") == 0 || strcasecmp(dot, ".flac") == 0;
}

static void make_display_name(const char *path, char *out, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(out, cap, "%.*s", (int)(cap - 1), base);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

static void read_metadata(const char *path, local_file_t *out, extras_t *ex)
{
    const char *dot = strrchr(path, '.');
    if (dot && strcasecmp(dot, ".mp3") == 0) parse_mp3(path, out, ex);
    else if (dot && strcasecmp(dot, ".flac") == 0) parse_flac(path, out, ex);
}

static void scan_dir(const char *dir, local_file_t **list, int *count, int *cap, int depth)
{
    if (depth > 4) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char path[640];
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_dir(path, list, count, cap, depth + 1);
            continue;
        }
        if (!is_audio(de->d_name)) continue;
        if (*count >= *cap) {
            int ncap = *cap ? *cap * 2 : 64;
            if (ncap > MAX_TRACKS) ncap = MAX_TRACKS;
            if (*count >= ncap) continue;
            local_file_t *n = heap_caps_realloc(*list, (size_t)ncap * sizeof(**list),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!n) continue;
            *list = n;
            *cap = ncap;
        }
        local_file_t *f = &(*list)[(*count)++];
        memset(f, 0, sizeof(*f));
        snprintf(f->path, sizeof(f->path), "%s", path);
        make_display_name(path, f->name, sizeof(f->name));
        read_metadata(path, f, NULL);
        if (!f->name[0]) make_display_name(path, f->name, sizeof(f->name));
    }
    closedir(d);
}

int local_media_scan(local_file_t **out)
{
    if (!out) return 0;
    *out = NULL;
    int count = 0, cap = 0;
    scan_dir(SD_MOUNT_POINT, out, &count, &cap, 0);
    ESP_LOGI(TAG, "found %d local audio files", count);
    return count;
}

void local_media_free(local_file_t *list)
{
    if (list) heap_caps_free(list);
}

static bool sidecar_path(const char *audio_path, const char *ext, char *out, size_t out_len)
{
    const char *dot = strrchr(audio_path, '.');
    if (!dot || (size_t)(dot - audio_path) + strlen(ext) >= out_len) return false;
    snprintf(out, out_len, "%.*s%s", (int)(dot - audio_path), audio_path, ext);
    return true;
}

static uint8_t *read_sidecar(const char *path, const char *ext, size_t capacity,
                             size_t *out_len, const extras_t *ex)
{
    char file[640];
    if (canceled(ex) || !sidecar_path(path, ext, file, sizeof(file))) return NULL;
    FILE *f = fopen(file, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    rewind(f);
    uint8_t *buf = NULL;
    if (len > 0 && (size_t)len <= capacity) {
        buf = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf && read_metadata_bytes(f, buf, len, ex) != (size_t)len) {
            heap_caps_free(buf);
            buf = NULL;
        }
        if (buf) {
            buf[len] = 0;
            if (out_len) *out_len = (size_t)len;
        }
    }
    fclose(f);
    return buf;
}

void local_media_load_metadata(const char *path, local_metadata_t *out,
                               bool (*cancel)(void *), void *cancel_user)
{
    extras_t ex = {.cancel = cancel, .cancel_user = cancel_user};
    local_file_t tmp = {0};
    read_metadata(path, &tmp, &ex);
    if (!ex.lyrics) ex.lyrics = (char *)read_sidecar(path, ".lrc", MAX_LYRICS_ALLOC, NULL, &ex);
    if (!ex.cover) {
        static const char *const extensions[] = {".jpg", ".jpeg", ".png"};
        for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]) && !ex.cover; i++) {
            ex.cover = read_sidecar(path, extensions[i], MAX_COVER_ALLOC, &ex.cover_len, &ex);
        }
    }
    if (canceled(&ex)) {
        heap_caps_free(ex.lyrics);
        heap_caps_free(ex.cover);
        return;
    }
    out->lyrics = ex.lyrics;
    out->cover = ex.cover;
    out->cover_len = ex.cover_len;
}

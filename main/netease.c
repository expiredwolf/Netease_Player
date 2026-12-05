#include "netease.h"
#include "http_util.h"
#include "netease_crypto.h"
#include "config_store.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

static const char *TAG = "netease";
static char s_error[128] = "";

#define API_MAX_BODY   (3 * 1024 * 1024)

static void *ne_malloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = malloc(size);
    return p;
}

static void ne_free_cb(void *p)
{
    heap_caps_free(p);
}

void ne_free(void *p)
{
    if (p) heap_caps_free(p);
}

void ne_init(void)
{
    cJSON_Hooks hooks = {.malloc_fn = ne_malloc, .free_fn = ne_free_cb};
    cJSON_InitHooks(&hooks);
    s_error[0] = 0;
}

const char *ne_last_error(void)
{
    return s_error;
}

static void set_error(const char *msg)
{
    snprintf(s_error, sizeof(s_error), "%s", msg ? msg : "未知错误");
    ESP_LOGW(TAG, "%s", s_error);
}

static void copy_clean(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    if (!src) {
        dst[0] = 0;
        return;
    }
    size_t o = 0;
    for (const char *p = src; *p && o + 1 < cap; p++) {
        if (*p == '<') {
            if (strncmp(p, "<em>", 4) == 0) { p += 3; continue; }
            if (strncmp(p, "</em>", 5) == 0) { p += 4; continue; }
        }
        if (*p == '&') {
            if (strncmp(p, "&amp;", 5) == 0) { dst[o++] = '&'; p += 4; continue; }
            if (strncmp(p, "&quot;", 6) == 0) { dst[o++] = '"'; p += 5; continue; }
            if (strncmp(p, "&#39;", 5) == 0) { dst[o++] = '\''; p += 4; continue; }
            if (strncmp(p, "&lt;", 4) == 0) { dst[o++] = '<'; p += 3; continue; }
            if (strncmp(p, "&gt;", 4) == 0) { dst[o++] = '>'; p += 3; continue; }
        }
        dst[o++] = *p;
    }
    dst[o] = 0;
}

static int64_t jid(cJSON *o, const char *key)
{
    cJSON *v = cJSON_GetObjectItem(o, key);
    if (!v) return 0;
    if (cJSON_IsString(v)) return strtoll(v->valuestring, NULL, 10);
    if (cJSON_IsNumber(v)) return (int64_t)v->valuedouble;
    return 0;
}

static cJSON *get_json_cookie(const char *url, const char *body, const char *ctype,
                              size_t max, const char *cookie,
                              http_cancel_cb_t cancel, void *cancel_user)
{
    http_response_t r;
    esp_err_t err = http_request_cancelable(url, body, ctype, cookie, &r, max, cancel, cancel_user);
    if (err != ESP_OK || r.status != 200) {
        if (!cancel || !cancel(cancel_user)) {
            char msg[96];
            snprintf(msg, sizeof(msg), "网络错误 (HTTP %d)", r.status);
            set_error(msg);
        }
        http_response_free(&r);
        return NULL;
    }
    cJSON *root = cJSON_Parse(r.data);
    if (!root) {
        ESP_LOGW(TAG, "JSON parse failed: status=%d len=%u", r.status, (unsigned)r.len);
    }
    http_response_free(&r);
    if (!root) {
        set_error("JSON 解析失败");
        return NULL;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code && cJSON_IsNumber(code) && code->valueint != 200) {
        char msg[96];
        snprintf(msg, sizeof(msg), "接口返回 %d", code->valueint);
        set_error(msg);
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static cJSON *get_json(const char *url, const char *body, const char *ctype, size_t max)
{
    char cookie[COOKIE_MAX_LEN];
    config_get_cookie(cookie, sizeof(cookie));
    return get_json_cookie(url, body, ctype, max, cookie, NULL, NULL);
}

static void parse_artists(cJSON *song, char *out, size_t cap)
{
    out[0] = 0;
    cJSON *ar = cJSON_GetObjectItem(song, "ar");
    if (!ar) ar = cJSON_GetObjectItem(song, "artists");
    if (!ar || !cJSON_IsArray(ar)) return;
    size_t o = 0;
    int n = cJSON_GetArraySize(ar);
    for (int i = 0; i < n && i < 4; i++) {
        cJSON *a = cJSON_GetArrayItem(ar, i);
        cJSON *name = cJSON_GetObjectItem(a, "name");
        if (!name || !cJSON_IsString(name)) continue;
        if (o && o + 1 < cap) out[o++] = '/';
        copy_clean(out + o, cap > o ? cap - o : 0, name->valuestring);
        o = strlen(out);
        if (o + 1 >= cap) break;
    }
    out[cap - 1] = 0;
}

static void parse_track(cJSON *song, ne_track_t *t)
{
    memset(t, 0, sizeof(*t));
    t->id = jid(song, "id");
    cJSON *name = cJSON_GetObjectItem(song, "name");
    if (name && cJSON_IsString(name)) copy_clean(t->name, sizeof(t->name), name->valuestring);
    parse_artists(song, t->artist, sizeof(t->artist));
    cJSON *al = cJSON_GetObjectItem(song, "al");
    if (!al) al = cJSON_GetObjectItem(song, "album");
    cJSON *album = cJSON_GetObjectItem(al, "name");
    if (album && cJSON_IsString(album)) copy_clean(t->album, sizeof(t->album), album->valuestring);
    cJSON *pic = cJSON_GetObjectItem(al, "picUrl");
    if (pic && cJSON_IsString(pic)) copy_clean(t->cover_url, sizeof(t->cover_url), pic->valuestring);
    cJSON *dt = cJSON_GetObjectItem(song, "dt");
    if (!dt) dt = cJSON_GetObjectItem(song, "duration");
    if (dt && cJSON_IsNumber(dt)) t->duration_ms = (uint32_t)dt->valuedouble;
}

static int parse_song_array(cJSON *arr, ne_track_t **out, int max, int *total)
{
    int n = cJSON_GetArraySize(arr);
    if (total) *total = n;
    if (n > max) n = max;
    ne_track_t *list = heap_caps_calloc(n ? n : 1, sizeof(ne_track_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!list) {
        set_error("内存不足");
        return 0;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        cJSON *song = cJSON_GetArrayItem(arr, i);
        if (!song) continue;
        parse_track(song, &list[k]);
        if (list[k].id) k++;
    }
    *out = list;
    return k;
}

static esp_err_t fetch_account_impl(const char *cookie, ne_account_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    cJSON *root = get_json_cookie("https://music.163.com/api/nuser/account/get",
                                   NULL, NULL, 131072, cookie, NULL, NULL);
    if (!root) return ESP_FAIL;
    cJSON *profile = cJSON_GetObjectItem(root, "profile");
    if (!profile) {
        set_error("Cookie 已失效");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    out->user_id = jid(profile, "userId");
    cJSON *nick = cJSON_GetObjectItem(profile, "nickname");
    if (nick && cJSON_IsString(nick)) copy_clean(out->nickname, sizeof(out->nickname), nick->valuestring);
    cJSON *vip = cJSON_GetObjectItem(profile, "vipType");
    out->vip_type = (vip && cJSON_IsNumber(vip)) ? vip->valueint : 0;
    cJSON_Delete(root);
    if (!out->user_id) {
        set_error("未获取到用户信息");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ne_fetch_account(ne_account_t *out)
{
    char cookie[COOKIE_MAX_LEN];
    if (!config_get_cookie(cookie, sizeof(cookie))) {
        set_error("请先扫码登录");
        return ESP_ERR_NOT_FOUND;
    }
    return fetch_account_impl(cookie, out);
}

esp_err_t ne_fetch_account_with_cookie(const char *cookie, ne_account_t *out)
{
    return fetch_account_impl(cookie, out);
}

esp_err_t ne_fetch_vip_info(int64_t uid, const char *cookie, ne_vip_info_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    char url[192];
    snprintf(url, sizeof(url),
             "https://music.163.com/api/music-vip-membership/client/vip/info?userId=%lld",
             (long long)uid);
    cJSON *root = get_json_cookie(url, NULL, NULL, 65536, cookie, NULL, NULL);
    if (!root) return ESP_FAIL;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (!data) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    cJSON *red = cJSON_GetObjectItem(data, "redVipLevel");
    cJSON *assoc = cJSON_GetObjectItem(data, "associator");
    cJSON *vl = cJSON_GetObjectItem(assoc, "vipLevel");
    cJSON *exp = cJSON_GetObjectItem(assoc, "expireTime");
    out->red_vip_level = red && cJSON_IsNumber(red) ? red->valueint : 0;
    out->vip_level = vl && cJSON_IsNumber(vl) ? vl->valueint : 0;
    out->expire_ms = exp && cJSON_IsNumber(exp) ? (int64_t)exp->valuedouble : 0;
    if (!out->vip_level) {
        cJSON *pkg = cJSON_GetObjectItem(data, "musicPackage");
        cJSON *pvl = cJSON_GetObjectItem(pkg, "vipLevel");
        cJSON *pexp = cJSON_GetObjectItem(pkg, "expireTime");
        if (pvl && cJSON_IsNumber(pvl)) out->vip_level = pvl->valueint;
        if (pexp && cJSON_IsNumber(pexp)) out->expire_ms = (int64_t)pexp->valuedouble;
    }
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t ne_fetch_playlists(int64_t uid, ne_playlist_t **out, int *count, int max)
{
    if (!out || !count) return ESP_ERR_INVALID_ARG;
    char url[192];
    snprintf(url, sizeof(url),
             "https://music.163.com/api/user/playlist?uid=%lld&limit=1000&offset=0",
             (long long)uid);
    cJSON *root = get_json(url, NULL, NULL, 512 * 1024);
    if (!root) return ESP_FAIL;
    cJSON *arr = cJSON_GetObjectItem(root, "playlist");
    if (!arr || !cJSON_IsArray(arr)) {
        set_error("歌单列表为空");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    int n = cJSON_GetArraySize(arr);
    if (n > max) n = max;
    ne_playlist_t *list = heap_caps_calloc(n ? n : 1, sizeof(ne_playlist_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!list) {
        set_error("内存不足");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        cJSON *p = cJSON_GetArrayItem(arr, i);
        ne_playlist_t *dst = &list[k];
        dst->id = jid(p, "id");
        cJSON *name = cJSON_GetObjectItem(p, "name");
        if (name && cJSON_IsString(name)) copy_clean(dst->name, sizeof(dst->name), name->valuestring);
        cJSON *tc = cJSON_GetObjectItem(p, "trackCount");
        dst->track_count = tc ? tc->valueint : 0;
        cJSON *sub = cJSON_GetObjectItem(p, "subscribed");
        dst->subscribed = sub && cJSON_IsTrue(sub);
        cJSON *st = cJSON_GetObjectItem(p, "specialType");
        dst->special = st && st->valueint == 5;
        if (dst->id) k++;
    }
    cJSON_Delete(root);
    *out = list;
    *count = k;
    return ESP_OK;
}

esp_err_t ne_fetch_playlist_tracks(int64_t playlist_id, ne_track_t **out, int *count,
                                   int max, int *total, char *name, size_t name_len)
{
    if (!out || !count) return ESP_ERR_INVALID_ARG;
    char url[192];
    snprintf(url, sizeof(url),
             "https://music.163.com/api/v6/playlist/detail?id=%lld&n=1000&s=8",
             (long long)playlist_id);
    cJSON *root = get_json(url, NULL, NULL, API_MAX_BODY);
    if (!root) return ESP_FAIL;
    cJSON *pl = cJSON_GetObjectItem(root, "playlist");
    if (!pl) {
        set_error("歌单不存在");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    if (name && name_len) {
        cJSON *nm = cJSON_GetObjectItem(pl, "name");
        copy_clean(name, name_len, (nm && cJSON_IsString(nm)) ? nm->valuestring : "");
    }
    cJSON *tracks = cJSON_GetObjectItem(pl, "tracks");
    if (!tracks || !cJSON_IsArray(tracks) || cJSON_GetArraySize(tracks) == 0) {
        set_error("歌单暂无歌曲");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    int n = parse_song_array(tracks, out, max, total);
    cJSON_Delete(root);
    *count = n;
    return n > 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t ne_fetch_daily(ne_track_t **out, int *count)
{
    const char *json = "{\"csrf_token\":\"\"}";
    char params[1024], key[300];
    if (ne_weapi_encrypt(json, params, sizeof(params), key, sizeof(key)) != ESP_OK) {
        set_error("加密失败");
        return ESP_FAIL;
    }
    char enc_params[1536];
    http_url_encode(params, enc_params, sizeof(enc_params));
    char body[1900];
    snprintf(body, sizeof(body), "params=%s&encSecKey=%s", enc_params, key);
    cJSON *root = get_json("https://music.163.com/weapi/v3/discovery/recommend/songs",
                           body, "application/x-www-form-urlencoded", 512 * 1024);
    if (!root) return ESP_FAIL;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    cJSON *songs = cJSON_GetObjectItem(data, "dailySongs");
    if (!songs || !cJSON_IsArray(songs)) {
        set_error("每日推荐为空");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    int total = 0;
    int n = parse_song_array(songs, out, 100, &total);
    cJSON_Delete(root);
    *count = n;
    return n > 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t ne_search(const char *keyword, ne_track_t **out, int *count, int limit)
{
    if (!keyword || !keyword[0] || !out || !count) return ESP_ERR_INVALID_ARG;
    char enc[512];
    http_url_encode(keyword, enc, sizeof(enc));
    char body[640];
    snprintf(body, sizeof(body), "s=%s&type=1&limit=%d", enc, limit);
    cJSON *root = get_json("https://music.163.com/api/cloudsearch/pc", body,
                           "application/x-www-form-urlencoded", 512 * 1024);
    if (!root) return ESP_FAIL;
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *songs = cJSON_GetObjectItem(result, "songs");
    if (!songs || !cJSON_IsArray(songs)) {
        set_error("没有搜索结果");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    int total = 0;
    int n = parse_song_array(songs, out, limit, &total);
    cJSON_Delete(root);
    *count = n;
    return n > 0 ? ESP_OK : ESP_FAIL;
}

static int service_quality_rank(const char *level)
{
    static const char *const levels[] = {
        "standard", "exhigh", "lossless", "hires", "jyeffect", "sky", "jymaster"
    };
    for (int i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        if (strcmp(level, levels[i]) == 0) return i;
    }
    return -1;
}

esp_err_t ne_request_song_url(int64_t song_id, int quality, ne_song_url_t *out,
                             http_cancel_cb_t cancel, void *cancel_user)
{
    if (!out || quality < 0 || quality >= QUALITY_COUNT) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    const char *level = config_quality_level(quality);
    const char *fmt = quality <= QUALITY_EXHIGH ? "mp3" : "flac";
    const char *endpoint = "https://interface3.music.163.com/eapi/song/enhance/player/url/v1";

    char payload[256];
    snprintf(payload, sizeof(payload),
             "{\"ids\":[%lld],\"level\":\"%s\",\"encodeType\":\"%s\","
             "\"header\":\"{\\\"os\\\":\\\"pc\\\",\\\"appver\\\":\\\"\\\",\\\"osver\\\":\\\"\\\","
             "\\\"deviceId\\\":\\\"pyncm!\\\",\\\"requestId\\\":\\\"%u\\\"}\"}",
             (long long)song_id, level, fmt, (unsigned)(esp_random() % 10000000 + 20000000));
    char params[1024];
    esp_err_t err = ne_eapi_encrypt(endpoint, payload, params, sizeof(params));
    if (err != ESP_OK) return err;

    char body[1100];
    snprintf(body, sizeof(body), "params=%s", params);
    char cookie[COOKIE_MAX_LEN];
    config_get_cookie(cookie, sizeof(cookie));
    http_response_t response;
    err = http_request_cancelable(endpoint, body, "application/x-www-form-urlencoded",
                                  cookie, &response, 131072, cancel, cancel_user);
    if (err != ESP_OK || response.status != 200) {
        http_response_free(&response);
        return err != ESP_OK ? err : ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *root = cJSON_Parse(response.data);
    http_response_free(&response);
    cJSON *item = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "data"), 0);
    cJSON *url = cJSON_GetObjectItem(item, "url");
    cJSON *alvl = cJSON_GetObjectItem(item, "level");
    const char *actual = cJSON_IsString(alvl) ? alvl->valuestring : level;
    if (!cJSON_IsString(url) || !url->valuestring[0] ||
        service_quality_rank(actual) > service_quality_rank(level)) {
        cJSON_Delete(root);
        return ESP_ERR_NOT_FOUND;
    }
    copy_clean(out->url, sizeof(out->url), url->valuestring);
    copy_clean(out->level, sizeof(out->level), actual);
    cJSON *type = cJSON_GetObjectItem(item, "type");
    if (cJSON_IsString(type)) copy_clean(out->type, sizeof(out->type), type->valuestring);
    if (!out->type[0]) snprintf(out->type, sizeof(out->type), "%s",
                               strstr(out->url, ".flac") ? "flac" : "mp3");
    out->bitrate = (int)jid(item, "br");
    out->size = jid(item, "size");
    cJSON_Delete(root);
    ESP_LOGI(TAG, "song %lld: requested %s, got %s %s %dkbps", (long long)song_id,
             level, out->level, out->type, out->bitrate / 1000);
    return ESP_OK;
}

esp_err_t ne_get_song_url(int64_t song_id, const char *level, ne_song_url_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    int max_rank = service_quality_rank(level ? level : "");
    if (max_rank < 0) max_rank = service_quality_rank(config_quality_level(QUALITY_LOSSLESS));
    for (int q = QUALITY_COUNT - 1; q >= QUALITY_STANDARD; q--) {
        if (service_quality_rank(config_quality_level(q)) > max_rank) continue;
        if (ne_request_song_url(song_id, q, out, NULL, NULL) == ESP_OK) return ESP_OK;
    }
    set_error("当前歌曲暂无可用音质");
    return ESP_FAIL;
}


static char *dup_clean(cJSON *obj, const char *key)
{
    cJSON *v = cJSON_GetObjectItem(obj, key);
    if (!v || !cJSON_IsString(v) || !v->valuestring[0]) return NULL;
    size_t n = strlen(v->valuestring);
    char *p = ne_malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, v->valuestring, n + 1);
    return p;
}

esp_err_t ne_fetch_lyric_cancelable(int64_t song_id, ne_lyric_t *out,
                                  http_cancel_cb_t cancel, void *cancel_user)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    char url[256];
    snprintf(url, sizeof(url),
             "https://music.163.com/api/song/lyric?id=%lld&lv=-1&kv=-1&tv=0&yv=1",
             (long long)song_id);
    char cookie[COOKIE_MAX_LEN];
    config_get_cookie(cookie, sizeof(cookie));
    cJSON *root = get_json_cookie(url, NULL, NULL, LYRIC_MAX_LEN, cookie, cancel, cancel_user);
    if (!root) return ESP_FAIL;
    out->lrc = dup_clean(cJSON_GetObjectItem(root, "lrc"), "lyric");
    out->yrc = dup_clean(cJSON_GetObjectItem(root, "yrc"), "lyric");
    cJSON_Delete(root);
    return out->lrc || out->yrc ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t ne_fetch_lyric(int64_t song_id, ne_lyric_t *out)
{
    return ne_fetch_lyric_cancelable(song_id, out, NULL, NULL);
}

void ne_lyric_free(ne_lyric_t *lyric)
{
    if (!lyric) return;
    if (lyric->lrc) heap_caps_free(lyric->lrc);
    if (lyric->yrc) heap_caps_free(lyric->yrc);
    memset(lyric, 0, sizeof(*lyric));
}

esp_err_t ne_like_song(int64_t song_id, bool like)
{
    cJSON *payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "alg", "itembased");
    cJSON_AddNumberToObject(payload, "trackId", (double)song_id);
    cJSON_AddStringToObject(payload, "like", like ? "true" : "false");
    cJSON_AddStringToObject(payload, "time", "3");
    char *json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!json) return ESP_ERR_NO_MEM;
    char params[1024], key[300];
    esp_err_t err = ne_weapi_encrypt(json, params, sizeof(params), key, sizeof(key));
    cJSON_free(json);
    if (err != ESP_OK) {
        set_error("加密失败");
        return err;
    }
    char enc_params[1536];
    http_url_encode(params, enc_params, sizeof(enc_params));
    char body[1900];
    snprintf(body, sizeof(body), "params=%s&encSecKey=%s", enc_params, key);
    cJSON *root = get_json("https://music.163.com/weapi/radio/like", body,
                           "application/x-www-form-urlencoded", 131072);
    if (!root) return ESP_FAIL;
    cJSON *code = cJSON_GetObjectItem(root, "code");
    bool ok = code && code->valueint == 200;
    cJSON_Delete(root);
    if (!ok) {
        set_error(like ? "收藏失败" : "取消收藏失败");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t ne_fetch_liked_ids(int64_t uid, int64_t **ids, int *count)
{
    if (!ids || !count) return ESP_ERR_INVALID_ARG;
    char json[64];
    snprintf(json, sizeof(json), "{\"uid\":%lld}", (long long)uid);
    char params[1024], key[300];
    if (ne_weapi_encrypt(json, params, sizeof(params), key, sizeof(key)) != ESP_OK) {
        set_error("加密失败");
        return ESP_FAIL;
    }
    char enc_params[1536];
    http_url_encode(params, enc_params, sizeof(enc_params));
    char body[1900];
    snprintf(body, sizeof(body), "params=%s&encSecKey=%s", enc_params, key);
    cJSON *root = get_json("https://music.163.com/weapi/song/like/get", body,
                           "application/x-www-form-urlencoded", 512 * 1024);
    if (!root) return ESP_FAIL;
    cJSON *arr = cJSON_GetObjectItem(root, "ids");
    if (!arr || !cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        set_error("无法读取喜欢列表");
        return ESP_FAIL;
    }
    int n = cJSON_GetArraySize(arr);
    int64_t *list = heap_caps_malloc((n ? n : 1) * sizeof(int64_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!list) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        cJSON *v = cJSON_GetArrayItem(arr, i);
        if (cJSON_IsNumber(v)) list[k++] = (int64_t)v->valuedouble;
    }
    cJSON_Delete(root);
    *ids = list;
    *count = k;
    return ESP_OK;
}

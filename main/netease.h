#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "board.h"
#include "http_util.h"

#pragma once

typedef struct {
    int64_t id;
    char name[TRACK_NAME_LEN];
    char artist[TRACK_ARTIST_LEN];
    char album[TRACK_ALBUM_LEN];
    char cover_url[TRACK_COVER_LEN];
    uint32_t duration_ms;
} ne_track_t;

typedef struct {
    int64_t id;
    char name[PLAYLIST_NAME_LEN];
    int track_count;
    bool subscribed;
    bool special;      /* specialType == 5: 我喜欢的音乐 */
} ne_playlist_t;

typedef struct {
    int64_t user_id;
    char nickname[48];
    int vip_type;
} ne_account_t;

typedef struct {
    char url[768];
    char type[8];
    char level[16];
    int bitrate;
    int64_t size;
} ne_song_url_t;

typedef struct {
    char *lrc;
    char *yrc;
} ne_lyric_t;

typedef struct {
    int red_vip_level;
    int vip_level;
    int64_t expire_ms;
} ne_vip_info_t;

void ne_init(void);
const char *ne_last_error(void);

esp_err_t ne_fetch_account(ne_account_t *out);
esp_err_t ne_fetch_account_with_cookie(const char *cookie, ne_account_t *out);
esp_err_t ne_fetch_vip_info(int64_t uid, const char *cookie, ne_vip_info_t *out);
esp_err_t ne_fetch_playlists(int64_t uid, ne_playlist_t **out, int *count, int max);
esp_err_t ne_fetch_playlist_tracks(int64_t playlist_id, ne_track_t **out, int *count,
                                   int max, int *total, char *name, size_t name_len);
esp_err_t ne_fetch_daily(ne_track_t **out, int *count);
esp_err_t ne_search(const char *keyword, ne_track_t **out, int *count, int limit);
esp_err_t ne_get_song_url(int64_t song_id, const char *level, ne_song_url_t *out);
esp_err_t ne_request_song_url(int64_t song_id, int quality, ne_song_url_t *out,
                             http_cancel_cb_t cancel, void *cancel_user);
esp_err_t ne_fetch_lyric(int64_t song_id, ne_lyric_t *out);
esp_err_t ne_fetch_lyric_cancelable(int64_t song_id, ne_lyric_t *out,
                                  http_cancel_cb_t cancel, void *cancel_user);
void ne_lyric_free(ne_lyric_t *lyric);
esp_err_t ne_like_song(int64_t song_id, bool like);
esp_err_t ne_fetch_liked_ids(int64_t uid, int64_t **ids, int *count);
void ne_free(void *p);

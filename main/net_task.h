#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "netease.h"
#include "netease_login.h"
#include "cover_cache.h"
#include "lyrics.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#pragma once

typedef enum {
    NET_ACCOUNT = 0,
    NET_PLAYLISTS,
    NET_TRACKS,
    NET_DAILY,
    NET_SEARCH,
    NET_LIKED_IDS,
    NET_LIKE,
    NET_LYRICS,
    NET_COVER,
    NET_LOCAL_METADATA,
    NET_LOGIN_QR_START,
    NET_LOGIN_QR_POLL,
    NET_LOGIN_COOKIE,
    NET_PRELOAD_SONG,
    NET_PRELOAD_METADATA,
} net_req_type_t;

typedef struct {
    net_req_type_t type;
    uint32_t seq;
    uint32_t cookie_generation;
    int64_t id;
    int limit;
    int quality;
    bool like;
    bool preload;
    char keyword[64];
    char title[80];
    union {
        char cover[TRACK_COVER_LEN];
        char *local_path;
        char login_key[NE_QR_KEY_SIZE];
        char *login_cookie;
    };
    uint32_t player_request;
    uint32_t card_generation;
    uint32_t duration_ms;
} net_req_t;

typedef struct {
    net_req_type_t type;
    uint32_t seq;
    uint32_t cookie_generation;
    esp_err_t err;
    char error[96];
    int64_t id;
    int count;
    int total;
    bool like;
    bool preload;
    bool local_ready;
    char title[80];
    ne_track_t *tracks;
    ne_playlist_t *playlists;
    ne_account_t account;
    int64_t *liked;
    lyric_sheet_t *lyrics;
    cover_image_t cover;
    uint32_t card_generation;
    int login_code;
    char login_key[NE_QR_KEY_SIZE];
    char *login_cookie;
} net_result_t;

void net_task_start(void);
/* On success the queue takes ownership of local_path or login_cookie for
 * NET_LOCAL_METADATA and NET_LOGIN_COOKIE requests, respectively. */
bool net_request(const net_req_t *req);
QueueHandle_t net_result_queue(void);
void net_result_free(net_result_t *res);

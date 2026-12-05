#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "netease.h"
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
} net_req_type_t;

typedef struct {
    net_req_type_t type;
    uint32_t seq;
    int64_t id;
    int limit;
    bool like;
    char keyword[64];
    char title[80];
    char cover[256];
} net_req_t;

typedef struct {
    net_req_type_t type;
    uint32_t seq;
    esp_err_t err;
    char error[96];
    int64_t id;
    int count;
    int total;
    bool like;
    char title[80];
    ne_track_t *tracks;
    ne_playlist_t *playlists;
    ne_account_t account;
    int64_t *liked;
} net_result_t;

void net_task_start(void);
bool net_request(const net_req_t *req);
QueueHandle_t net_result_queue(void);
void net_result_free(net_result_t *res);

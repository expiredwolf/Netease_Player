#include "net_task.h"
#include "board.h"
#include "cover_cache.h"
#include "lyrics.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "net_task";
static QueueHandle_t s_req_q;
static QueueHandle_t s_res_q;

void net_result_free(net_result_t *res)
{
    if (!res) return;
    if (res->tracks) heap_caps_free(res->tracks);
    if (res->playlists) heap_caps_free(res->playlists);
    if (res->liked) heap_caps_free(res->liked);
    res->tracks = NULL;
    res->playlists = NULL;
    res->liked = NULL;
}

static void send_result(net_result_t *res)
{
    if (xQueueSend(s_res_q, res, pdMS_TO_TICKS(1000)) != pdPASS) {
        ESP_LOGW(TAG, "result queue full, dropping");
        net_result_free(res);
    }
}

static void handle(const net_req_t *req)
{
    net_result_t res;
    memset(&res, 0, sizeof(res));
    res.type = req->type;
    res.seq = req->seq;
    res.id = req->id;
    res.like = req->like;
    snprintf(res.title, sizeof(res.title), "%s", req->title);
    res.err = ESP_FAIL;

    switch (req->type) {
        case NET_ACCOUNT:
            res.err = ne_fetch_account(&res.account);
            if (res.err == ESP_OK)
                ESP_LOGI(TAG, "account: %s uid=%lld", res.account.nickname,
                         (long long)res.account.user_id);
            break;
        case NET_PLAYLISTS:
            res.err = ne_fetch_playlists(req->id, &res.playlists, &res.count, MAX_PLAYLISTS);
            if (res.err == ESP_OK) ESP_LOGI(TAG, "playlists: %d", res.count);
            break;
        case NET_TRACKS: {
            char title[80] = "";
            int total = 0;
            res.err = ne_fetch_playlist_tracks(req->id, &res.tracks, &res.count,
                                               MAX_TRACKS, &total, title, sizeof(title));
            res.total = total;
            if (title[0]) snprintf(res.title, sizeof(res.title), "%s", title);
            if (res.err == ESP_OK) ESP_LOGI(TAG, "tracks: %s %d/%d", res.title,
                                            res.count, res.total);
            break;
        }
        case NET_DAILY:
            res.err = ne_fetch_daily(&res.tracks, &res.count);
            res.total = res.count;
            snprintf(res.title, sizeof(res.title), "每日推荐");
            if (res.err == ESP_OK) ESP_LOGI(TAG, "daily: %d", res.count);
            break;
        case NET_SEARCH:
            res.err = ne_search(req->keyword, &res.tracks, &res.count,
                                req->limit > 0 ? req->limit : 30);
            res.total = res.count;
            snprintf(res.title, sizeof(res.title), "搜索: %s", req->keyword);
            if (res.err == ESP_OK) ESP_LOGI(TAG, "search: %s -> %d", req->keyword, res.count);
            break;
        case NET_LIKED_IDS:
            res.err = ne_fetch_liked_ids(req->id, &res.liked, &res.count);
            if (res.err == ESP_OK) ESP_LOGI(TAG, "liked ids: %d", res.count);
            break;
        case NET_LIKE:
            res.err = ne_like_song(req->id, req->like);
            if (res.err == ESP_OK)
                ESP_LOGI(TAG, "like %lld -> %d", (long long)req->id, req->like);
            break;
        case NET_LYRICS:
            lyrics_clear();
            res.err = lyrics_load_online(req->id);
            res.count = lyrics_count();
            ESP_LOGI(TAG, "lyrics %lld -> %s lines=%d", (long long)req->id,
                     esp_err_to_name(res.err), res.count);
            break;
        case NET_COVER: {
            const char *p = cover_cache_fetch(req->cover);
            res.err = p ? ESP_OK : ESP_FAIL;
            ESP_LOGI(TAG, "cover -> %s", p ? p : "NULL");
            break;
        }
        default:
            res.err = ESP_ERR_INVALID_ARG;
            break;
    }

    if (res.err != ESP_OK) {
        snprintf(res.error, sizeof(res.error), "%s", ne_last_error());
        ESP_LOGW(TAG, "request %d failed: %s", req->type, res.error);
        if (res.tracks) { heap_caps_free(res.tracks); res.tracks = NULL; }
        if (res.playlists) { heap_caps_free(res.playlists); res.playlists = NULL; }
        if (res.liked) { heap_caps_free(res.liked); res.liked = NULL; }
        res.count = 0;
    }
    send_result(&res);
}

static void net_task(void *arg)
{
    (void)arg;
    net_req_t req;
    for (;;) {
        if (xQueueReceive(s_req_q, &req, portMAX_DELAY) == pdPASS) {
            handle(&req);
        }
    }
}

void net_task_start(void)
{
    s_req_q = xQueueCreate(8, sizeof(net_req_t));
    s_res_q = xQueueCreate(8, sizeof(net_result_t));
    xTaskCreatePinnedToCore(net_task, "net_task", 16384, NULL, 4, NULL, 0);
}

bool net_request(const net_req_t *req)
{
    if (!s_req_q || !req) return false;
    return xQueueSend(s_req_q, req, 0) == pdPASS;
}

QueueHandle_t net_result_queue(void)
{
    return s_res_q;
}

#include "net_task.h"
#include "board.h"
#include "config_store.h"
#include "cover_cache.h"
#include "audio_player.h"
#include "local_media.h"
#include "sd_card.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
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
    ne_lyric_free(&res->lyrics);
    heap_caps_free(res->cover.data);
    res->cover = (cover_image_t){0};
    heap_caps_free(res->local_lyrics);
    res->local_lyrics = NULL;
    if (res->login_cookie) {
        mbedtls_platform_zeroize(res->login_cookie, COOKIE_MAX_LEN);
        heap_caps_free(res->login_cookie);
        res->login_cookie = NULL;
    }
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

static bool local_metadata_canceled(void *arg)
{
    const net_req_t *req = arg;
    return req->player_request != player_get_request_id() || !sd_card_is_mounted() ||
           req->card_generation != sd_card_mount_generation();
}

static bool online_cover_canceled(void *arg)
{
    const net_req_t *req = arg;
    return req->player_request && req->player_request != player_get_request_id();
}

static void handle_local_metadata(net_req_t *req)
{
    if (local_metadata_canceled(req) || !sd_card_acquire()) return;
    local_metadata_t local = {0};
    if (!local_metadata_canceled(req))
        local_media_load_metadata(req->local_path, &local, local_metadata_canceled, req);
    sd_card_release();
    net_result_t res = {
        .type = req->type, .seq = req->seq, .card_generation = req->card_generation,
        .err = ESP_OK, .local_lyrics = local.lyrics,
        .cover = {.data = local.cover, .len = local.cover_len},
    };
    if (!local_metadata_canceled(req)) {
        cover_prepare(&res.cover, local_metadata_canceled, req);
    }
    if (local_metadata_canceled(req)) net_result_free(&res);
    else send_result(&res);
}

static void handle_login(const net_req_t *req)
{
    net_result_t res = {.type = req->type, .seq = req->seq, .err = ESP_OK};
    switch (req->type) {
        case NET_LOGIN_QR_START:
            res.err = ne_login_qr_start(res.login_key, sizeof(res.login_key));
            break;
        case NET_LOGIN_QR_POLL:
            res.login_cookie = heap_caps_malloc(COOKIE_MAX_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!res.login_cookie) {
                res.err = ESP_ERR_NO_MEM;
                res.login_code = NE_QR_FAILED;
                break;
            }
            res.login_code = ne_login_qr_poll(req->login_key, res.login_cookie, COOKIE_MAX_LEN);
            if (res.login_code != NE_QR_CONFIRMED) net_result_free(&res);
            break;
        case NET_LOGIN_COOKIE:
            res.login_cookie = req->login_cookie;
            res.err = ne_fetch_account_with_cookie(res.login_cookie, &res.account);
            break;
        default:
            return;
    }
    /* A login result ends an in-flight operation on the device or web page. */
    if (xQueueSend(s_res_q, &res, portMAX_DELAY) != pdPASS) net_result_free(&res);
}

static void handle(const net_req_t *req)
{
    net_result_t res;
    memset(&res, 0, sizeof(res));
    res.type = req->type;
    res.seq = req->seq;
    res.cookie_generation = req->cookie_generation;
    if (res.cookie_generation != config_cookie_generation()) return;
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
            res.err = ne_fetch_lyric(req->id, &res.lyrics);
            break;
        case NET_COVER: {
            if (online_cover_canceled((void *)req)) return;
            http_response_t image = {0};
            res.err = cover_cache_fetch(req->cover, &image);
            if (res.err == ESP_OK && !online_cover_canceled((void *)req)) {
                res.cover = (cover_image_t){.data = (uint8_t *)image.data, .len = image.len};
                image.data = NULL;
                cover_prepare(&res.cover, online_cover_canceled, (void *)req);
            }
            http_response_free(&image);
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
        if (xQueueReceive(s_req_q, &req, portMAX_DELAY) != pdPASS) continue;
        switch (req.type) {
            case NET_LOCAL_METADATA:
                handle_local_metadata(&req);
                heap_caps_free(req.local_path);
                break;
            case NET_LOGIN_QR_START:
            case NET_LOGIN_QR_POLL:
            case NET_LOGIN_COOKIE:
                handle_login(&req);
                break;
            default:
                handle(&req);
                break;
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
    net_req_t queued = *req;
    queued.cookie_generation = config_cookie_generation();
    return xQueueSend(s_req_q, &queued, 0) == pdPASS;
}

QueueHandle_t net_result_queue(void)
{
    return s_res_q;
}

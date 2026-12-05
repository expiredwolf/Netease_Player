#include "netease.h"
#include "audio_player.h"
#include "config_store.h"
#include "netease_crypto.h"
#include "wifi_manager.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"

static const char *TAG = "selftest";

static void check_heap(const char *where)
{
    bool ok = heap_caps_check_integrity_all(true);
    ESP_LOGI(TAG, "heap[%s] %s int=%u psram=%u", where, ok ? "OK" : "CORRUPT",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void selftest_body(void)
{
    QueueHandle_t events = xQueueCreate(8, sizeof(player_event_t));
    player_init(events);
    ne_init();

    ESP_LOGI(TAG, "Wi-Fi: %s  IP=%s", wifi_manager_ssid(), wifi_manager_ip());

    {
        const char *tj = "{\"ids\":[1986743401],\"level\":\"lossless\",\"encodeType\":\"flac\","
                         "\"header\":\"{\\\"os\\\":\\\"pc\\\",\\\"appver\\\":\\\"\\\","
                         "\\\"osver\\\":\\\"\\\",\\\"deviceId\\\":\\\"pyncm!\\\","
                         "\\\"requestId\\\":\\\"23456789\\\"}\"}";
        char th[2048];
        if (ne_eapi_encrypt("https://interface3.music.163.com/eapi/song/enhance/player/url/v1",
                            tj, th, sizeof(th)) == ESP_OK) {
            ESP_LOGI(TAG, "EAPI_TEST_JSON=%s", tj);
            ESP_LOGI(TAG, "EAPI_TEST_HEX=%s", th);
        }
    }

    ne_account_t acct;
    if (ne_fetch_account(&acct) != ESP_OK) {
        ESP_LOGE(TAG, "account FAILED: %s", ne_last_error());
        return;
    }
    ESP_LOGI(TAG, "account OK: %s uid=%lld vip=%d", acct.nickname,
             (long long)acct.user_id, acct.vip_type);
    check_heap("account");

    ne_playlist_t *pls = NULL;
    int pln = 0;
    if (ne_fetch_playlists(acct.user_id, &pls, &pln, MAX_PLAYLISTS) == ESP_OK) {
        ESP_LOGI(TAG, "playlists OK: %d", pln);
        for (int i = 0; i < pln && i < 4; i++)
            ESP_LOGI(TAG, "  %lld %s (%d)%s", (long long)pls[i].id, pls[i].name,
                     pls[i].track_count, pls[i].special ? " [liked]" : "");
        for (int i = 0; i < pln; i++) {
            if (!pls[i].special && i > 0) continue;
            ne_track_t *tracks = NULL;
            int n = 0, total = 0;
            char pname[80] = "";
            if (ne_fetch_playlist_tracks(pls[i].id, &tracks, &n, MAX_TRACKS, &total,
                                         pname, sizeof(pname)) == ESP_OK) {
                ESP_LOGI(TAG, "tracks OK: %s, %d/%d, first=%s", pname, n, total,
                         tracks[0].name);
            } else {
                ESP_LOGE(TAG, "tracks FAILED: %s", ne_last_error());
            }
            ne_free(tracks);
            break;
        }
    } else {
        ESP_LOGE(TAG, "playlists FAILED: %s", ne_last_error());
    }
    check_heap("playlists");
    ne_free(pls);

    int64_t *liked = NULL;
    int liked_n = 0;
    if (ne_fetch_liked_ids(acct.user_id, &liked, &liked_n) == ESP_OK) {
        ESP_LOGI(TAG, "liked ids OK: %d first=%lld", liked_n,
                 liked_n ? (long long)liked[0] : 0LL);
    } else {
        ESP_LOGE(TAG, "liked FAILED: %s", ne_last_error());
    }
    check_heap("liked");

    ne_track_t *daily = NULL;
    int daily_n = 0;
    if (ne_fetch_daily(&daily, &daily_n) == ESP_OK) {
        ESP_LOGI(TAG, "daily OK: %d first=%s / %s", daily_n,
                 daily[0].name, daily[0].artist);
    } else {
        ESP_LOGE(TAG, "daily FAILED: %s", ne_last_error());
    }
    check_heap("daily");

    ne_track_t *found = NULL;
    int found_n = 0;
    if (ne_search("daoxiang", &found, &found_n, 5) == ESP_OK) {
        ESP_LOGI(TAG, "search OK: %d first=%s / %s", found_n,
                 found[0].name, found[0].artist);
    } else {
        ESP_LOGE(TAG, "search FAILED: %s", ne_last_error());
    }
    check_heap("search");

    int64_t test_id = 0;
    uint32_t test_dur = 0;
    char test_name[96] = "";
    if (liked_n > 0) {
        test_id = liked[0];
        snprintf(test_name, sizeof(test_name), "liked[0]");
    } else if (daily_n > 0) {
        test_id = daily[0].id;
        test_dur = daily[0].duration_ms;
        snprintf(test_name, sizeof(test_name), "%s", daily[0].name);
    } else if (found_n > 0) {
        test_id = found[0].id;
        test_dur = found[0].duration_ms;
        snprintf(test_name, sizeof(test_name), "%s", found[0].name);
    }

    ne_song_url_t su;
    if (test_id && ne_get_song_url(test_id, "lossless", &su) == ESP_OK) {
        ESP_LOGI(TAG, "song URL OK: %s %s %.1f MB %d kbps", su.level, su.type,
                 su.size / 1048576.0, su.bitrate / 1000);
        ESP_LOGI(TAG, "url: %.120s", su.url);
    } else {
        ESP_LOGE(TAG, "song URL FAILED: %s", ne_last_error());
    }
    check_heap("url");

    ne_free(liked);
    ne_free(daily);
    ne_free(found);

    if (!test_id) return;
    ESP_LOGI(TAG, "PLAY TEST: %s (%lld), dur=%u", test_name, (long long)test_id, test_dur);
    player_play(test_id, test_dur, config_get_quality());

    player_event_t ev;
    for (int i = 0; i < 15; i++) {
        if (xQueueReceive(events, &ev, pdMS_TO_TICKS(1000)) == pdPASS) {
            ESP_LOGI(TAG, "event=%d state=%d pos=%u err=%s", ev,
                     player_get_state(), player_get_position_ms(), player_get_error());
            if (ev == PLAYER_EVT_ERROR) break;
        }
        ESP_LOGI(TAG, "state=%d pos=%u/%u err=%s", player_get_state(),
                 player_get_position_ms(), player_get_duration_ms(), player_get_error());
        if (player_get_state() == PLAYER_ERROR) break;
    }
    player_stop();
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGI(TAG, "SELFTEST DONE free_internal=%u free_psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void selftest_task(void *arg)
{
    (void)arg;
    selftest_body();
    vTaskDelete(NULL);
}

void selftest_run(void)
{
    if (xTaskCreatePinnedToCore(selftest_task, "selftest", 24576, NULL, 5, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "cannot create selftest task");
    }
}

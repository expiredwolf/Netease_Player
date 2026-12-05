#include "app.h"
#include "ui.h"
#include "input.h"
#include "net_task.h"
#include "audio_player.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "netease.h"
#include "web_server.h"
#include "lyrics.h"
#include "sd_card.h"
#include "download.h"
#include "cover_cache.h"
#include "debug_shell.h"
#include "display.h"
#include "usb_otg.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>

static const char *TAG = "app";
static app_state_t s_app;

static const char *s_color_names[COLOR_TEST_COUNT] = {
    "Red", "Green", "Blue", "White", "Black", "Yellow", "Cyan", "Magenta"
};
static const uint32_t s_color_hex[COLOR_TEST_COUNT] = {
    0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF,
    0x000000, 0xFFFF00, 0x00FFFF, 0xFF00FF
};
static QueueHandle_t s_player_events;
static QueueHandle_t s_net_results;
static QueueHandle_t s_debug_q;
static uint32_t s_load_seq = 1;
static uint32_t s_cookie_generation;
static uint32_t s_web_session;
static uint32_t s_web_qr_seq;
static int64_t s_web_poll_ms;
static uint32_t s_metadata_seq;
static uint32_t s_play_request;
static uint32_t s_audio_preload_requested;
static uint32_t s_preload_seq;
static struct {
    uint32_t request;
    uint32_t seq;
    uint32_t generation;
    int64_t expires_ms;
    int64_t song_id;
    char path[sizeof(((local_file_t *)0)->path)];
    bool local_ready;
    lyric_sheet_t *lyrics;
    cover_image_t cover;
} s_next_metadata;
static bool s_playlists_loading;
static bool s_playlists_waiting;
static bool s_like_pending;

typedef enum {
    PEND_NONE = 0,
    PEND_PLAYLISTS,
    PEND_LIKED,
} pending_t;
static pending_t s_pending;
static portMUX_TYPE s_account_lock = portMUX_INITIALIZER_UNLOCKED;

#define LOGOUT_HOLD_MS 1500
#define NEXT_PRELOAD_WINDOW_MS 8000
#define NEXT_METADATA_WINDOW_MS 16000
#define NEXT_METADATA_TTL_MS 20000

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_app.toast, sizeof(s_app.toast), fmt, ap);
    va_end(ap);
    s_app.toast_until_ms = now_ms() + 2600;
    s_app.dirty = true;
}

static void *psram_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = malloc(n);
    return p;
}

static bool is_liked(int64_t id)
{
    for (int i = 0; i < s_app.n_liked; i++) {
        if (s_app.liked[i] == id) return true;
    }
    return false;
}

static void liked_set(int64_t id, bool liked)
{
    if (liked) {
        if (is_liked(id)) return;
        int64_t *n = psram_alloc((s_app.n_liked + 1) * sizeof(int64_t));
        if (!n) return;
        if (s_app.n_liked) memcpy(n, s_app.liked, s_app.n_liked * sizeof(int64_t));
        n[s_app.n_liked] = id;
        heap_caps_free(s_app.liked);
        s_app.liked = n;
        s_app.n_liked++;
    } else {
        for (int i = 0; i < s_app.n_liked; i++) {
            if (s_app.liked[i] == id) {
                memmove(&s_app.liked[i], &s_app.liked[i + 1],
                        (s_app.n_liked - i - 1) * sizeof(int64_t));
                s_app.n_liked--;
                return;
            }
        }
    }
}

static void goto_now(void)
{
    if (s_app.screen != SCR_NOW) s_app.back_screen = s_app.screen;
    s_app.screen = SCR_NOW;
    s_app.tick = 0;
    s_app.dirty = true;
}

static void open_local_library(void)
{
    if (!sd_card_is_mounted()) {
        toast("未检测到 SD 卡");
        return;
    }
    if (!s_app.local_mode || s_app.n_local == 0) {
        local_media_free(s_app.local_files);
        s_app.local_files = NULL;
        s_app.n_local = local_media_scan(&s_app.local_files);
        s_app.local_sel = 0;
        s_app.local_top = 0;
    }
    s_app.screen = SCR_LOCAL;
    s_app.dirty = true;
}

static void discard_next_metadata(void)
{
    if (!s_next_metadata.request) return;
    lyrics_sheet_free(s_next_metadata.lyrics);
    heap_caps_free(s_next_metadata.cover.data);
    memset(&s_next_metadata, 0, sizeof(s_next_metadata));
}

static bool next_metadata_valid(void)
{
    if (!s_next_metadata.request || now_ms() >= s_next_metadata.expires_ms) return false;
    if (s_next_metadata.path[0])
        return sd_card_is_mounted() && s_next_metadata.generation == sd_card_mount_generation();
    return s_next_metadata.generation == config_cookie_generation();
}

static void schedule_track_metadata(uint32_t previous_request)
{
    s_metadata_seq++;
    s_app.meta_pending = true;
    s_app.meta_cover_pending = !s_app.local_mode;
    bool match = s_next_metadata.request == previous_request && next_metadata_valid();
    if (match && s_app.local_mode) {
        match = strcmp(s_next_metadata.path, s_app.local_files[s_app.local_index].path) == 0;
    } else if (match) {
        match = !s_next_metadata.path[0] && s_next_metadata.song_id == s_app.queue[s_app.q_index].id;
    }
    bool have_lyrics = match && s_next_metadata.lyrics;
    bool have_cover = match && cover_cache_take_image(&s_next_metadata.cover);
    if (have_lyrics) lyrics_take(&s_next_metadata.lyrics);
    else lyrics_clear();
    if (!have_cover) cover_cache_clear();
    if (match) {
        s_app.meta_pending = s_app.local_mode ? !s_next_metadata.local_ready : !have_lyrics;
        if (have_cover) s_app.meta_cover_pending = false;
    }
    if (have_lyrics || have_cover)
        ESP_LOGI(TAG, "using preloaded %s metadata (lyrics=%d, cover=%d)",
                 s_app.local_mode ? "local" : "online", have_lyrics, have_cover);
    discard_next_metadata();
    s_app.meta_due_ms = now_ms() + 250;
    s_app.tick = 0;
    s_app.dirty = true;
}

static bool play_local_at(int index)
{
    if (!sd_card_is_mounted()) {
        toast("未检测到 SD 卡");
        return false;
    }
    if (!s_app.local_files || index < 0 || index >= s_app.n_local) return false;
    local_file_t *f = &s_app.local_files[index];
    ne_track_t *track = psram_alloc(sizeof(*track));
    if (!track) {
        toast("内存不足");
        return false;
    }
    heap_caps_free(s_app.queue);
    s_app.queue = track;
    memset(s_app.queue, 0, sizeof(ne_track_t));
    snprintf(s_app.queue[0].name, sizeof(s_app.queue[0].name), "%.*s",
             (int)sizeof(s_app.queue[0].name) - 1, f->name);
    snprintf(s_app.queue[0].artist, sizeof(s_app.queue[0].artist), "%.*s",
             (int)sizeof(s_app.queue[0].artist) - 1,
             f->artist[0] ? f->artist : "本地音乐");
    snprintf(s_app.queue[0].album, sizeof(s_app.queue[0].album), "%s", f->album);
    s_app.queue[0].duration_ms = f->duration_ms;
    s_app.n_queue = 1;
    s_app.q_index = 0;
    s_app.local_mode = true;
    s_app.local_index = index;
    ESP_LOGI(TAG, "local play %s", f->path);
    ESP_LOGI(TAG, "local tags: title=%s artist=%s album=%s dur=%u rate=%u bits=%u ch=%u",
             f->name, f->artist, f->album, (unsigned)f->duration_ms,
             (unsigned)f->sample_rate, f->bits, f->channels);
    uint32_t previous_request = player_get_request_id();
    s_play_request = player_play_file(f->path, f->duration_ms, f->sample_rate, f->bits, f->channels);
    schedule_track_metadata(previous_request);
    return true;
}

static void apply_volume(int v)
{
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    s_app.volume = v;
    player_set_volume(v);
    config_set_volume(v);
    s_app.vol_overlay = true;
    s_app.vol_until_ms = now_ms() + 1600;
    s_app.dirty = true;
}

static void apply_brightness(int value)
{
    if (value < 20) value = 20;
    if (value > 100) value = 100;
    if (value == s_app.brightness) return;
    s_app.brightness = value;
    display_set_backlight(value);
    config_set_brightness(value);
    s_app.dirty = true;
}

static void cycle_quality(int dir)
{
    int q = (s_app.quality + dir + QUALITY_COUNT) % QUALITY_COUNT;
    s_app.quality = q;
    config_set_quality(q);
    toast("最高音质: %s (下一首)", config_quality_name(q));
    s_app.dirty = true;
}

static void play_online_at(int index)
{
    s_app.q_index = index;
    const ne_track_t *track = &s_app.queue[index];
    uint32_t previous_request = player_get_request_id();
    s_play_request = player_play(track->id, track->duration_ms, s_app.quality);
    schedule_track_metadata(previous_request);
    ESP_LOGI(TAG, "play %s", track->name);
}

static void start_queue(int index)
{
    if (index < 0 || index >= s_app.n_tracks) {
        toast("没有可播放歌曲");
        return;
    }
    ne_track_t *q = psram_alloc((size_t)s_app.n_tracks * sizeof(ne_track_t));
    if (!q) {
        toast("内存不足");
        return;
    }
    memcpy(q, s_app.tracks, (size_t)s_app.n_tracks * sizeof(ne_track_t));
    heap_caps_free(s_app.queue);
    s_app.queue = q;
    s_app.n_queue = s_app.n_tracks;
    s_app.local_mode = false;
    goto_now();
    play_online_at(index);
}

static void skip_track(int dir)
{
    if (s_app.local_mode && s_app.n_local > 0) {
        play_local_at((s_app.local_index + dir + s_app.n_local) % s_app.n_local);
        return;
    }
    if (s_app.n_queue == 0) {
        toast("播放队列为空");
        return;
    }
    play_online_at((s_app.q_index + dir + s_app.n_queue) % s_app.n_queue);
}

static void toggle_play(void)
{
    if (s_app.n_queue == 0) {
        toast("请先选择歌曲");
        return;
    }
    player_state_t st = player_get_state();
    if (st == PLAYER_IDLE || st == PLAYER_ERROR) {
        if (s_app.local_mode && s_app.n_local > 0) {
            play_local_at(s_app.local_index);
        } else {
            play_online_at(s_app.q_index);
        }
    } else {
        uint32_t before = player_get_request_id();
        uint32_t request = player_toggle_pause();
        if (request != before) {
            s_play_request = request;
            schedule_track_metadata(before);
        } else if (st == PLAYER_PAUSED) {
            discard_next_metadata();
            s_audio_preload_requested = 0;
        }
        s_app.dirty = true;
    }
}

static void preload_next_track(void)
{
    uint32_t request = s_play_request;
    if (s_next_metadata.request &&
        (s_next_metadata.request != player_get_request_id() || !next_metadata_valid()))
        discard_next_metadata();
    if (s_app.otg_active || !request) return;
    uint32_t duration = player_get_duration_ms();
    uint32_t position = player_get_position_ms();
    uint32_t remaining = duration > position ? duration - position : 0;
    bool tail_buffered = player_can_preload_next(request);
    bool load_audio = s_audio_preload_requested != request && tail_buffered &&
                      remaining <= NEXT_PRELOAD_WINDOW_MS;
    bool load_metadata = s_next_metadata.request != request &&
                         (tail_buffered || (duration && player_has_preload_headroom(request))) &&
                         remaining <= NEXT_METADATA_WINDOW_MS;
    if (!load_audio && !load_metadata) return;

    const local_file_t *file = NULL;
    const ne_track_t *track = NULL;
    uint32_t generation;
    if (s_app.local_mode) {
        if (s_app.n_local < 2) return;
        file = &s_app.local_files[(s_app.local_index + 1) % s_app.n_local];
        generation = sd_card_mount_generation();
    } else if (s_app.q_index >= 0 && s_app.q_index + 1 < s_app.n_queue) {
        track = &s_app.queue[s_app.q_index + 1];
        generation = config_cookie_generation();
    } else {
        return;
    }
    if (load_audio && file) {
        player_preload_file(file->path, request);
        s_audio_preload_requested = request;
    } else if (load_audio) {
        net_req_t audio = {
            .type = NET_PRELOAD_SONG, .id = track->id, .quality = s_app.quality, .player_request = request,
        };
        if (net_request(&audio)) s_audio_preload_requested = request;
    }
    if (!load_metadata) return;

    net_req_t next = {.seq = s_preload_seq + 1, .player_request = request, .preload = true};
    if (file) {
        next.type = NET_LOCAL_METADATA;
        next.local_path = strdup(file->path);
        if (!next.local_path) return;
        next.card_generation = generation;
        next.duration_ms = file->duration_ms;
    } else {
        next.type = NET_PRELOAD_METADATA;
        next.id = track->id;
        snprintf(next.cover, sizeof(next.cover), "%s", track->cover_url);
    }
    if (!net_request(&next)) {
        if (file) heap_caps_free(next.local_path);
        return;
    }
    s_preload_seq = next.seq;
    s_next_metadata.request = request;
    s_next_metadata.seq = next.seq;
    s_next_metadata.generation = generation;
    s_next_metadata.expires_ms = now_ms() + NEXT_METADATA_TTL_MS;
    s_next_metadata.song_id = next.id;
    if (file) snprintf(s_next_metadata.path, sizeof(s_next_metadata.path), "%s", file->path);
}

static void toggle_like(void)
{
    if (s_app.n_queue == 0 || s_app.q_index >= s_app.n_queue) {
        toast("没有正在播放的歌曲");
        return;
    }
    if (s_like_pending) {
        toast("请稍候...");
        return;
    }
    int64_t id = s_app.queue[s_app.q_index].id;
    bool like = !is_liked(id);
    net_req_t r = {.type = NET_LIKE, .id = id, .like = like};
    if (!net_request(&r)) {
        toast("请求队列已满");
        return;
    }
    s_like_pending = true;
    toast(like ? "正在收藏..." : "正在取消收藏...");
}

static void post_account(void)
{
    if (!wifi_manager_connected()) {
        toast("网络未连接");
        return;
    }
    if (!config_has_cookie()) {
        toast("请在设置中扫码登录");
        return;
    }
    net_req_t r = {.type = NET_ACCOUNT};
    if (!net_request(&r)) toast("请求队列已满");
    else toast("正在同步账号...");
}

static void request_playlists_boot(void)
{
    if (!s_app.account.user_id || s_playlists_loading) return;
    s_playlists_loading = true;
    net_req_t r = {.type = NET_PLAYLISTS, .id = s_app.account.user_id};
    if (!net_request(&r)) s_playlists_loading = false;
}

static void request_liked_boot(void)
{
    if (!s_app.account.user_id) return;
    net_req_t r = {.type = NET_LIKED_IDS, .id = s_app.account.user_id};
    net_request(&r);
}

static void request_playlists_user(void)
{
    if (!s_app.account_ok || !s_app.account.user_id) {
        toast("账号未同步，请检查 Cookie");
        s_pending = PEND_NONE;
        return;
    }
    s_playlists_waiting = true;
    s_app.loading = true;
    snprintf(s_app.loading_text, sizeof(s_app.loading_text), "加载歌单...");
    s_app.dirty = true;
    if (s_playlists_loading) return;
    s_app.load_seq = ++s_load_seq;
    net_req_t r = {.type = NET_PLAYLISTS, .seq = s_app.load_seq, .id = s_app.account.user_id};
    if (!net_request(&r)) {
        s_playlists_waiting = false;
        s_app.loading = false;
        toast("请求队列已满");
    } else {
        s_playlists_loading = true;
    }
}

static void request_tracks(int64_t id, const char *title, screen_t back)
{
    s_app.tracks_back = back;
    s_app.load_seq = ++s_load_seq;
    s_app.loading = true;
    snprintf(s_app.loading_text, sizeof(s_app.loading_text), "加载歌曲...");
    s_app.dirty = true;
    net_req_t r = {.type = NET_TRACKS, .seq = s_app.load_seq, .id = id};
    if (title) snprintf(r.title, sizeof(r.title), "%s", title);
    if (!net_request(&r)) {
        s_app.loading = false;
        toast("请求队列已满");
    }
}

static void request_daily(void)
{
    s_app.tracks_back = SCR_HOME;
    s_app.load_seq = ++s_load_seq;
    s_app.loading = true;
    snprintf(s_app.loading_text, sizeof(s_app.loading_text), "加载每日推荐...");
    s_app.dirty = true;
    net_req_t r = {.type = NET_DAILY, .seq = s_app.load_seq};
    if (!net_request(&r)) {
        s_app.loading = false;
        toast("请求队列已满");
    }
}

static void request_search(void)
{
    if (!s_app.query[0]) {
        toast("请输入关键词");
        return;
    }
    s_app.tracks_back = SCR_KEYBOARD;
    s_app.load_seq = ++s_load_seq;
    s_app.loading = true;
    snprintf(s_app.loading_text, sizeof(s_app.loading_text), "搜索中...");
    s_app.dirty = true;
    net_req_t r = {.type = NET_SEARCH, .seq = s_app.load_seq, .limit = 30};
    snprintf(r.keyword, sizeof(r.keyword), "%s", s_app.query);
    if (!net_request(&r)) {
        s_app.loading = false;
        toast("请求队列已满");
    }
}

static void start_web_qr(void)
{
    net_req_t req = {.type = NET_LOGIN_QR_START, .seq = ++s_web_qr_seq};
    s_app.web_qr_key[0] = '\0';
    s_web_poll_ms = 0;
    s_app.web_qr_status = net_request(&req) ? NE_QR_CREATING : NE_QR_FAILED;
    s_app.dirty = true;
}

static void poll_web_qr(int64_t now)
{
    if (s_app.screen != SCR_WEB || !s_web_poll_ms || now < s_web_poll_ms) return;
    net_req_t req = {.type = NET_LOGIN_QR_POLL, .seq = s_web_qr_seq};
    snprintf(req.login_key, sizeof(req.login_key), "%s", s_app.web_qr_key);
    s_web_poll_ms = net_request(&req) ? 0 : now + 500;
}

static void close_web_screen(const char *message)
{
    s_app.web_until_ms = 0;
    s_app.web_code[0] = '\0';
    s_app.web_qr_key[0] = '\0';
    s_web_poll_ms = 0;
    s_web_qr_seq++;
    web_server_stop();
    if (s_app.screen == SCR_WEB) s_app.screen = SCR_SETTINGS;
    if (message) toast("%s", message);
    s_app.dirty = true;
}

static void handle_back(void)
{
    if (s_app.loading) {
        s_app.load_seq = ++s_load_seq;
        s_app.loading = false;
        if (s_playlists_waiting) {
            s_playlists_waiting = false;
            s_pending = PEND_NONE;
        }
        toast("已取消");
        return;
    }
    if (s_app.screen == SCR_NOW && player_abort_blocked()) {
        s_metadata_seq++;
        s_app.meta_pending = false;
        s_app.meta_cover_pending = false;
        toast("已暂停");
    }
    switch (s_app.screen) {
        case SCR_PLAYLISTS: s_app.screen = SCR_HOME; break;
        case SCR_TRACKS: s_app.screen = s_app.tracks_back; break;
        case SCR_KEYBOARD: s_app.screen = SCR_HOME; break;
        case SCR_NOW: s_app.screen = s_app.back_screen; break;
        case SCR_SETTINGS: s_app.screen = SCR_HOME; break;
        case SCR_INFO: s_app.screen = SCR_SETTINGS; break;
        case SCR_WEB: close_web_screen("已关闭局域网管理"); break;
        case SCR_LOCAL: s_app.screen = SCR_HOME; break;
        case SCR_PORTAL: {
            wifi_manager_stop_portal();
            s_app.portal = false;
            s_app.portal_pass[0] = '\0';
            screen_t back = s_app.portal_back;
            if (back == SCR_PORTAL || (int)back < 0) back = SCR_HOME;
            s_app.screen = back;
            toast("已关闭配网热点");
            break;
        }
        default: break;
    }
    s_app.dirty = true;
}

static bool home_item_needs_network(int item)
{
    return item == HOME_LIKED || item == HOME_PLAYLISTS ||
           item == HOME_DAILY || item == HOME_SEARCH;
}

static void enter_portal_screen(screen_t back)
{
    if (s_app.web_until_ms) close_web_screen(NULL);
    if (!wifi_manager_portal_active()) {
        if (wifi_manager_start_portal() != ESP_OK) {
            toast("配网热点开启失败");
            return;
        }
    }
    s_app.portal = true;
    snprintf(s_app.portal_ssid, sizeof(s_app.portal_ssid), "%s",
             wifi_manager_ap_ssid());
    snprintf(s_app.portal_pass, sizeof(s_app.portal_pass), "%s",
             wifi_manager_ap_pass());
    s_app.portal_back = back;
    s_app.screen = SCR_PORTAL;
    s_app.dirty = true;
}

static void activate_home(void)
{
    if (!wifi_manager_connected() && home_item_needs_network(s_app.home_sel)) {
        enter_portal_screen(SCR_HOME);
        return;
    }
    switch (s_app.home_sel) {
        case HOME_LIKED: {
            for (int i = 0; i < s_app.n_playlists; i++) {
                if (s_app.playlists[i].special) {
                    request_tracks(s_app.playlists[i].id, "我喜欢的音乐", SCR_HOME);
                    return;
                }
            }
            if (!s_app.account_ok) {
                toast("请在设置中扫码登录或同步");
            } else if (s_app.n_playlists == 0) {
                s_pending = PEND_LIKED;
                request_playlists_user();
            } else {
                toast("未找到喜欢的歌单");
            }
            break;
        }
        case HOME_PLAYLISTS:
            if (s_app.n_playlists > 0) {
                s_app.screen = SCR_PLAYLISTS;
                s_app.pl_top = 0;
                s_app.dirty = true;
            } else if (!s_app.account_ok) {
                toast("请在设置中扫码登录或同步");
            } else {
                s_pending = PEND_PLAYLISTS;
                request_playlists_user();
            }
            break;
        case HOME_DAILY:
            if (!s_app.account_ok) toast("请在设置中扫码登录或同步");
            else request_daily();
            break;
        case HOME_SEARCH:
            s_app.screen = SCR_KEYBOARD;
            s_app.kb_row = 0;
            s_app.kb_col = 0;
            s_app.dirty = true;
            break;
        case HOME_LOCAL:
            open_local_library();
            break;
        case HOME_NOW:
            goto_now();
            break;
        case HOME_SETTINGS:
            s_app.screen = SCR_SETTINGS;
            s_app.set_sel = 0;
            s_app.set_top = 0;
            s_app.dirty = true;
            break;
    }
}

static void adjust_setting(int direction)
{
    switch (s_app.set_sel) {
        case SET_QUALITY: cycle_quality(direction); break;
        case SET_VOLUME: apply_volume(s_app.volume + direction * 5); break;
        case SET_BRIGHTNESS: apply_brightness(s_app.brightness + direction * 10); break;
        default: break;
    }
}

static void set_logout_dialog(bool open)
{
    s_app.logout_confirm = open;
    s_app.logout_selected = false;
    s_app.logout_hold_start = 0;
    s_app.logout_hold_pct = 0;
    s_app.dirty = true;
}

static void activate_setting(void)
{
    switch (s_app.set_sel) {
        case SET_QUALITY:
        case SET_VOLUME:
        case SET_BRIGHTNESS:
            adjust_setting(1);
            break;
        case SET_WIFI:
            enter_portal_screen(SCR_SETTINGS);
            break;
        case SET_WEB: {
            if (!wifi_manager_connected()) {
                toast("请先连接 Wi-Fi");
                break;
            }
            int64_t deadline = now_ms() + WEB_SESSION_MS;
            if (web_server_start(s_app.web_code, deadline, ++s_web_session) != ESP_OK) {
                s_app.web_code[0] = '\0';
                toast("管理服务开启失败");
                break;
            }
            s_app.web_until_ms = deadline;
            s_app.screen = SCR_WEB;
            start_web_qr();
            break;
        }
        case SET_ACCOUNT:
            post_account();
            break;
        case SET_DOWNLOAD:
            if (s_app.local_mode || s_app.n_queue == 0 || s_app.q_index < 0 ||
                s_app.q_index >= s_app.n_queue || s_app.queue[s_app.q_index].id <= 0) {
                toast("没有可下载的歌曲");
            } else if (!sd_card_is_mounted()) {
                toast("未检测到 SD 卡");
            } else if (download_busy()) {
                toast("已有下载任务进行中");
            } else if (download_start(&s_app.queue[s_app.q_index], s_app.quality)) {
                toast("开始下载当前歌曲");
            } else {
                toast("下载启动失败");
            }
            break;
        case SET_LOGOUT:
            set_logout_dialog(true);
            break;
        case SET_INFO:
            s_app.screen = SCR_INFO;
            s_app.dirty = true;
            break;
    }
}

static void reset_cloud_state(void)
{
    portENTER_CRITICAL(&s_account_lock);
    memset(&s_app.account, 0, sizeof(s_app.account));
    s_app.account_ok = false;
    portEXIT_CRITICAL(&s_account_lock);
    heap_caps_free(s_app.playlists);
    s_app.playlists = NULL;
    s_app.n_playlists = 0;
    heap_caps_free(s_app.liked);
    s_app.liked = NULL;
    s_app.n_liked = 0;
    if (!s_app.local_mode) {
        if (s_app.n_queue) player_stop();
        discard_next_metadata();
        heap_caps_free(s_app.queue);
        s_app.queue = NULL;
        s_app.n_queue = 0;
        s_app.q_index = 0;
        lyrics_clear();
        cover_cache_clear();
    }
    heap_caps_free(s_app.tracks);
    s_app.tracks = NULL;
    s_app.n_tracks = 0;
    s_app.track_total = 0;
    s_app.load_seq = ++s_load_seq;
    s_app.loading = false;
    s_pending = PEND_NONE;
    s_playlists_waiting = false;
    s_playlists_loading = false;
    s_like_pending = false;
    if (!s_app.local_mode) {
        s_app.meta_pending = false;
        s_app.meta_cover_pending = false;
        s_metadata_seq++;
    }
    if (s_app.screen == SCR_TRACKS || s_app.screen == SCR_PLAYLISTS) s_app.screen = SCR_HOME;
    s_app.dirty = true;
}

static void do_logout(void)
{
    if (s_app.web_until_ms) close_web_screen(NULL);
    set_logout_dialog(false);
    if (config_clear_cookie() != ESP_OK) {
        toast("退出失败，请重试");
        return;
    }
    s_cookie_generation = config_cookie_generation();
    reset_cloud_state();
    s_app.screen = SCR_HOME;
    toast("已退出登录");
}

static void list_follow(int sel, int *top, int count)
{
    if (!top) return;
    int t = *top;
    if (sel < t) t = sel;
    if (sel >= t + LIST_VISIBLE) t = sel - LIST_VISIBLE + 1;
    if (t > count - LIST_VISIBLE) t = count > LIST_VISIBLE ? count - LIST_VISIBLE : 0;
    if (t < 0) t = 0;
    *top = t;
}

static void handle_input_event(const input_event_t *ev)
{
    bool rep = ev->action == INPUT_REPEAT;

    if (s_app.otg_prompt) {
        if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
            s_app.otg_sel = s_app.otg_sel ? 0 : 1;
            s_app.dirty = true;
        } else if (ev->key == KEY_CENTER && ev->action != INPUT_RELEASE) {
            if (s_app.otg_sel == 1) {
                if (usb_otg_start() == ESP_OK) {
                    s_app.otg_prompt = false;
                    s_app.otg_active = true;
                    s_app.otg_dismissed = true;
                    toast("USB-OTG 已启动");
                } else {
                    toast("USB-OTG 启动失败，请检查 USB-OTG 接口");
                }
            } else {
                s_app.otg_prompt = false;
                s_app.otg_dismissed = true;
            }
            s_app.dirty = true;
        } else if (ev->key == KEY_BACK && ev->action != INPUT_RELEASE) {
            s_app.otg_prompt = false;
            s_app.otg_dismissed = true;
            s_app.dirty = true;
        }
        return;
    }
    if (s_app.otg_active) {
        if (ev->key == KEY_BACK && ev->action != INPUT_RELEASE) {
            usb_otg_stop();
            s_app.otg_active = false;
            s_app.otg_dismissed = true;
            toast("USB-OTG 已退出，SD 卡已重新挂载");
            s_app.dirty = true;
        }
        return;
    }

    if (s_app.logout_confirm) {
        int64_t event_time = ev->time_ms ? ev->time_ms : now_ms();
        if (s_app.logout_hold_start && event_time - s_app.logout_hold_start >= LOGOUT_HOLD_MS) return;
        if (ev->key == KEY_CENTER && ev->action == INPUT_RELEASE) {
            s_app.logout_hold_start = 0;
            s_app.logout_hold_pct = 0;
            s_app.dirty = true;
        } else if (ev->action == INPUT_PRESS) {
            if (ev->key == KEY_BACK || (ev->key == KEY_CENTER && !s_app.logout_selected)) {
                set_logout_dialog(false);
            } else if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
                bool selected = ev->key == KEY_RIGHT;
                if (s_app.logout_selected != selected) {
                    s_app.logout_selected = selected;
                    s_app.logout_hold_start = 0;
                    s_app.logout_hold_pct = 0;
                    s_app.dirty = true;
                }
            } else if (ev->key == KEY_CENTER) {
                s_app.logout_hold_start = event_time;
                s_app.dirty = true;
            }
        }
        return;
    }

    if (ev->action == INPUT_RELEASE) return;

    switch (ev->key) {
        case KEY_BACK: handle_back(); return;
        case KEY_PLAY: toggle_play(); return;
        case KEY_PREV: skip_track(-1); return;
        case KEY_NEXT: skip_track(1); return;
        case KEY_FAV:
            if (s_app.screen == SCR_NOW && !s_app.local_mode) toggle_like();
            return;
        default: break;
    }

    switch (s_app.screen) {
        case SCR_HOME:
            if (ev->key == KEY_UP) {
                if (s_app.home_sel >= 2) s_app.home_sel -= 2;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.home_sel < HOME_SETTINGS - 2) s_app.home_sel += 2;
                else s_app.home_sel = HOME_SETTINGS;
            } else if (ev->key == KEY_LEFT && s_app.home_sel % 2 == 1) {
                s_app.home_sel--;
            } else if (ev->key == KEY_RIGHT && s_app.home_sel < HOME_SETTINGS &&
                       s_app.home_sel % 2 == 0) {
                s_app.home_sel++;
            } else if (ev->key == KEY_CENTER) {
                activate_home();
            }
            break;
        case SCR_PLAYLISTS:
            if (ev->key == KEY_UP) {
                if (s_app.pl_sel > 0) s_app.pl_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.pl_sel + 1 < s_app.n_playlists) s_app.pl_sel++;
            } else if (ev->key == KEY_CENTER || ev->key == KEY_RIGHT) {
                if (s_app.n_playlists > 0) {
                    ne_playlist_t *p = &s_app.playlists[s_app.pl_sel];
                    request_tracks(p->id, p->name, SCR_PLAYLISTS);
                }
            } else if (ev->key == KEY_LEFT) {
                s_app.screen = SCR_HOME;
            }
            list_follow(s_app.pl_sel, &s_app.pl_top, s_app.n_playlists);
            break;
        case SCR_TRACKS:
            if (ev->key == KEY_UP) {
                if (s_app.tr_sel > 0) s_app.tr_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.tr_sel + 1 < s_app.n_tracks) s_app.tr_sel++;
            } else if (ev->key == KEY_CENTER || ev->key == KEY_RIGHT) {
                start_queue(s_app.tr_sel);
            } else if (ev->key == KEY_LEFT) {
                s_app.screen = s_app.tracks_back;
            }
            list_follow(s_app.tr_sel, &s_app.tr_top, s_app.n_tracks);
            break;
        case SCR_KEYBOARD:
            /* The LVGL keyboard owns navigation and candidate selection. */
            ui_keyboard_handle_key(ev->key, rep);
            break;
        case SCR_LOCAL:
            if (ev->key == KEY_UP) {
                if (s_app.local_sel > 0) s_app.local_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.local_sel + 1 < s_app.n_local) s_app.local_sel++;
            } else if (ev->key == KEY_CENTER || ev->key == KEY_RIGHT) {
                if (play_local_at(s_app.local_sel)) goto_now();
            } else if (ev->key == KEY_LEFT) {
                s_app.screen = SCR_HOME;
            }
            list_follow(s_app.local_sel, &s_app.local_top, s_app.n_local);
            break;
        case SCR_NOW:
            if (ev->key == KEY_UP) {
                apply_volume(s_app.volume + 5);
            } else if (ev->key == KEY_DOWN) {
                apply_volume(s_app.volume - 5);
            } else if (ev->key == KEY_LEFT && !rep) {
                skip_track(-1);
            } else if (ev->key == KEY_RIGHT && !rep) {
                skip_track(1);
            } else if (ev->key == KEY_CENTER && !rep) {
                toggle_play();
            }
            break;
        case SCR_SETTINGS:
            if (ev->key == KEY_UP) {
                if (s_app.set_sel > 0) s_app.set_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.set_sel < SET_COUNT - 1) s_app.set_sel++;
            } else if (ev->key == KEY_LEFT) {
                adjust_setting(-1);
            } else if (ev->key == KEY_RIGHT) {
                adjust_setting(1);
            } else if (ev->key == KEY_CENTER) {
                activate_setting();
            }
            list_follow(s_app.set_sel, &s_app.set_top, SET_COUNT);
            break;
        case SCR_WEB:
            if (ev->key == KEY_CENTER && !rep && s_app.web_qr_status != NE_QR_CREATING) {
                start_web_qr();
            }
            break;
        default:
            break;
    }
    s_app.dirty = true;
}

static void take_playlists(net_result_t *res)
{
    heap_caps_free(s_app.playlists);
    s_app.playlists = res->playlists;
    s_app.n_playlists = res->count;
    res->playlists = NULL;
    if (s_app.pl_sel >= s_app.n_playlists) s_app.pl_sel = 0;
    list_follow(s_app.pl_sel, &s_app.pl_top, s_app.n_playlists);
    s_playlists_loading = false;

    if (s_playlists_waiting) {
        s_playlists_waiting = false;
        s_app.loading = false;
        pending_t pending = s_pending;
        s_pending = PEND_NONE;
        if (pending == PEND_PLAYLISTS) {
            s_app.screen = SCR_PLAYLISTS;
        } else if (pending == PEND_LIKED) {
            bool found = false;
            for (int i = 0; i < s_app.n_playlists; i++) {
                if (s_app.playlists[i].special) {
                    request_tracks(s_app.playlists[i].id, "我喜欢的音乐", SCR_HOME);
                    found = true;
                    break;
                }
            }
            if (!found) toast("未找到喜欢的歌单");
        }
    }
    s_app.dirty = true;
}

static void take_account(const ne_account_t *account)
{
    portENTER_CRITICAL(&s_account_lock);
    s_app.account = *account;
    s_app.account_ok = true;
    portEXIT_CRITICAL(&s_account_lock);
    toast("账号已同步: %s", account->nickname);
    request_playlists_boot();
    request_liked_boot();
}

static esp_err_t save_login(const char *cookie)
{
    esp_err_t err = config_set_cookie(cookie);
    if (err != ESP_OK) return err;
    s_cookie_generation = config_cookie_generation();
    reset_cloud_state();
    s_web_qr_seq++;
    s_web_poll_ms = 0;
    s_app.web_qr_key[0] = '\0';
    s_app.web_qr_status = NE_QR_CONFIRMED;
    return ESP_OK;
}

static void handle_web_login_result(const net_result_t *res)
{
    if (s_app.screen != SCR_WEB || now_ms() >= s_app.web_until_ms || !wifi_manager_connected()) return;
    if (res->type == NET_LOGIN_COOKIE) {
        if (res->seq != s_web_session) return;
        if (res->err != ESP_OK) {
            web_server_cookie_result(WEB_COOKIE_INVALID);
        } else if (save_login(res->login_cookie) != ESP_OK) {
            web_server_cookie_result(WEB_COOKIE_SAVE_FAILED);
        } else {
            take_account(&res->account);
            web_server_cookie_result(WEB_COOKIE_SYNCED);
        }
        return;
    }
    if (res->seq != s_web_qr_seq) return;
    if (res->type == NET_LOGIN_QR_START) {
        if (res->err == ESP_OK) {
            snprintf(s_app.web_qr_key, sizeof(s_app.web_qr_key), "%s", res->login_key);
        }
        s_app.web_qr_status = res->err == ESP_OK ? NE_QR_WAITING : NE_QR_FAILED;
    } else {
        s_app.web_qr_status = res->login_code;
    }
    if (s_app.web_qr_status == NE_QR_WAITING || s_app.web_qr_status == NE_QR_SCANNED) {
        s_web_poll_ms = now_ms() + 2200;
    } else {
        s_app.web_qr_key[0] = '\0';
        if (s_app.web_qr_status == NE_QR_CONFIRMED) {
            if (save_login(res->login_cookie) == ESP_OK) post_account();
            else {
                s_app.web_qr_status = NE_QR_FAILED;
                toast("登录凭据保存失败");
            }
        }
    }
    s_app.dirty = true;
}

static void cache_next_metadata(net_result_t *res)
{
    if (res->err != ESP_OK || res->seq != s_next_metadata.seq ||
        s_next_metadata.request != player_get_request_id() || !next_metadata_valid()) return;
    if (res->lyrics) {
        lyrics_sheet_free(s_next_metadata.lyrics);
        s_next_metadata.lyrics = res->lyrics;
        res->lyrics = NULL;
    }
    if (res->cover.data) {
        heap_caps_free(s_next_metadata.cover.data);
        s_next_metadata.cover = res->cover;
        res->cover = (cover_image_t){0};
    }
    if (res->type == NET_LOCAL_METADATA) s_next_metadata.local_ready = res->local_ready;
    ESP_LOGI(TAG, "prepared next %s metadata (lyrics=%d, cover=%d)",
             s_next_metadata.path[0] ? "local" : "online",
             s_next_metadata.lyrics != NULL, s_next_metadata.cover.data != NULL);
}

static void handle_net_result(net_result_t *res)
{
    bool web_login = res->type == NET_LOGIN_QR_START || res->type == NET_LOGIN_QR_POLL ||
                     res->type == NET_LOGIN_COOKIE;
    if (!web_login && res->type != NET_LOCAL_METADATA && res->cookie_generation != s_cookie_generation) return;
    if (res->preload) {
        cache_next_metadata(res);
        return;
    }
    switch (res->type) {
        case NET_LOGIN_QR_START:
        case NET_LOGIN_QR_POLL:
        case NET_LOGIN_COOKIE:
            handle_web_login_result(res);
            break;
        case NET_ACCOUNT:
            if (res->err != ESP_OK) {
                portENTER_CRITICAL(&s_account_lock);
                s_app.account_ok = false;
                portEXIT_CRITICAL(&s_account_lock);
                if (s_app.screen == SCR_WEB && s_app.web_qr_status == NE_QR_CONFIRMED) {
                    s_app.web_qr_status = NE_QR_FAILED;
                }
                toast("账号同步失败，请重新扫码");
            } else {
                take_account(&res->account);
            }
            break;
        case NET_PLAYLISTS:
            if (res->err != ESP_OK) {
                s_playlists_loading = false;
                if (s_playlists_waiting) {
                    s_playlists_waiting = false;
                    s_app.loading = false;
                    s_pending = PEND_NONE;
                    toast("%s", res->error);
                }
                break;
            }
            take_playlists(res);
            break;
        case NET_TRACKS:
        case NET_DAILY:
        case NET_SEARCH:
            if (res->seq != s_app.load_seq) break;
            s_app.loading = false;
            if (res->err != ESP_OK) {
                toast("%s", res->error);
                break;
            }
            heap_caps_free(s_app.tracks);
            s_app.tracks = res->tracks;
            res->tracks = NULL;
            s_app.n_tracks = res->count;
            s_app.track_total = res->total ? res->total : res->count;
            snprintf(s_app.tracks_title, sizeof(s_app.tracks_title), "%s", res->title);
            s_app.tr_sel = 0;
            s_app.tr_top = 0;
            s_app.screen = SCR_TRACKS;
            s_app.dirty = true;
            break;
        case NET_LIKED_IDS:
            if (res->err == ESP_OK) {
                heap_caps_free(s_app.liked);
                s_app.liked = res->liked;
                s_app.n_liked = res->count;
                res->liked = NULL;
                s_app.dirty = true;
            }
            break;
        case NET_LIKE:
            s_like_pending = false;
            if (res->err == ESP_OK) {
                liked_set(res->id, res->like);
                toast(res->like ? "已收藏" : "已取消收藏");
            } else {
                toast("%s", res->error);
            }
            break;
        case NET_LYRICS:
            if (res->seq == s_metadata_seq && res->err == ESP_OK && res->lyrics) {
                lyrics_take(&res->lyrics);
                s_app.dirty = true;
            }
            break;
        case NET_COVER:
            if (res->seq == s_metadata_seq && res->err == ESP_OK &&
                cover_cache_take_image(&res->cover)) {
                s_app.dirty = true;
            }
            break;
        case NET_LOCAL_METADATA:
            if (res->seq == s_metadata_seq && s_app.local_mode && !s_app.otg_active &&
                sd_card_is_mounted() && res->card_generation == sd_card_mount_generation()) {
                if (res->lyrics) lyrics_take(&res->lyrics);
                cover_cache_take_image(&res->cover);
                s_app.dirty = true;
            }
            break;
        case NET_PRELOAD_SONG:
        case NET_PRELOAD_METADATA:
            break;  /* Only the individual metadata results return through this queue. */
    }
}

static void handle_player_event(player_event_t ev)
{
    if (ev.request != s_play_request || ev.request != player_get_request_id()) return;
    switch (ev.type) {
        case PLAYER_EVT_FINISHED:
            if (s_app.local_mode && s_app.n_local > 0) {
                play_local_at((s_app.local_index + 1) % s_app.n_local);
                break;
            }
            if (s_app.n_queue > 0 && s_app.q_index + 1 < s_app.n_queue) {
                play_online_at(s_app.q_index + 1);
                toast("下一首: %s", s_app.queue[s_app.q_index].name);
            } else {
                toast("播放结束");
            }
            break;
        case PLAYER_EVT_ERROR:
            /* Restricted tracks and unavailable levels are silent: the
             * requested quality is a preference, not a hard requirement. */
            ESP_LOGI(TAG, "player error (no popup): %s", player_get_error());
            break;
    }
    s_app.dirty = true;
}

static void debug_start_song(int64_t id, const char *cover)
{
    ne_track_t *track = psram_alloc(sizeof(*track));
    if (!track) {
        ESP_LOGE(TAG, "DBG no memory for test track");
        return;
    }
    heap_caps_free(s_app.queue);
    s_app.queue = track;
    memset(s_app.queue, 0, sizeof(ne_track_t));
    s_app.queue[0].id = id;
    snprintf(s_app.queue[0].name, sizeof(s_app.queue[0].name), "串口调试 %lld",
             (long long)id);
    snprintf(s_app.queue[0].artist, sizeof(s_app.queue[0].artist), "debug");
    if (cover) snprintf(s_app.queue[0].cover_url, sizeof(s_app.queue[0].cover_url),
                        "%.*s", (int)sizeof(s_app.queue[0].cover_url) - 1, cover);
    s_app.n_queue = 1;
    s_app.q_index = 0;
    s_app.local_mode = false;
    goto_now();
    play_online_at(0);
    ESP_LOGI(TAG, "DBG start song %lld cover=%s", (long long)id,
             cover && cover[0] ? cover : "(none)");
}

static void debug_select(int index)
{
    switch (s_app.screen) {
        case SCR_HOME:
            if (index < 0) index = 0;
            if (index >= HOME_COUNT) index = HOME_COUNT - 1;
            s_app.home_sel = index;
            break;
        case SCR_PLAYLISTS:
            if (index < 0) index = 0;
            if (index >= s_app.n_playlists) index = s_app.n_playlists ? s_app.n_playlists - 1 : 0;
            s_app.pl_sel = index;
            list_follow(s_app.pl_sel, &s_app.pl_top, s_app.n_playlists);
            break;
        case SCR_TRACKS:
            if (index < 0) index = 0;
            if (index >= s_app.n_tracks) index = s_app.n_tracks ? s_app.n_tracks - 1 : 0;
            s_app.tr_sel = index;
            list_follow(s_app.tr_sel, &s_app.tr_top, s_app.n_tracks);
            break;
        case SCR_SETTINGS:
            if (index < 0) index = 0;
            if (index >= SET_COUNT) index = SET_COUNT - 1;
            s_app.set_sel = index;
            list_follow(s_app.set_sel, &s_app.set_top, SET_COUNT);
            break;
        case SCR_LOCAL:
            if (index < 0) index = 0;
            if (index >= s_app.n_local) index = s_app.n_local ? s_app.n_local - 1 : 0;
            s_app.local_sel = index;
            list_follow(s_app.local_sel, &s_app.local_top, s_app.n_local);
            break;
        default:
            break;
    }
    s_app.dirty = true;
}

static void debug_print_status(void);

static void handle_debug_cmd(const app_debug_cmd_t *c)
{
    switch (c->type) {
        case APP_DBG_PLAY_INDEX:
            start_queue(c->index);
            break;
        case APP_DBG_PLAY_ID:
            debug_start_song(c->id, c->cover);
            break;
        case APP_DBG_SCREEN:
            if (c->index >= 0 && c->index <= SCR_LOCAL) {
                if (s_app.web_until_ms) close_web_screen(NULL);
                s_app.screen = (screen_t)c->index;
                s_app.dirty = true;
            }
            break;
        case APP_DBG_SELECT:
            debug_select(c->index);
            break;
        case APP_DBG_PORTAL_START:
            enter_portal_screen(s_app.screen);
            break;
        case APP_DBG_PORTAL_STOP:
            wifi_manager_stop_portal();
            s_app.portal = false;
            s_app.portal_pass[0] = '\0';
            s_app.screen = s_app.portal_back;
            if (s_app.screen == SCR_PORTAL) s_app.screen = SCR_HOME;
            s_app.dirty = true;
            break;
        case APP_DBG_LOGOUT_SHOW:
            set_logout_dialog(true);
            break;
        case APP_DBG_LOGOUT_CANCEL:
            set_logout_dialog(false);
            break;
        case APP_DBG_LOGOUT_CONFIRM:
            do_logout();
            break;
        case APP_DBG_COLOR_TEST:
            s_app.color_test = (c->arg != 0);
            s_app.color_idx = 0;
            s_app.color_next_ms = now_ms() + 2000;
            s_app.dirty = true;
            if (s_app.color_test)
                ESP_LOGI(TAG, "colortest: 0 %s #%06x",
                         s_color_names[0], (unsigned)s_color_hex[0]);
            else
                ESP_LOGI(TAG, "colortest: stop");
            break;
        case APP_DBG_LYRICS: {
            net_req_t r = {.type = NET_LYRICS, .id = c->id, .seq = s_metadata_seq};
            ESP_LOGI(TAG, "DBG lyrics queued id=%lld ok=%d",
                     (long long)c->id, net_request(&r) ? 1 : 0);
            break;
        }
        case APP_DBG_COVER: {
            net_req_t r;
            memset(&r, 0, sizeof(r));
            r.type = NET_COVER;
            r.seq = s_metadata_seq;
            snprintf(r.cover, sizeof(r.cover), "%.*s",
                     (int)sizeof(r.cover) - 1, c->cover);
            ESP_LOGI(TAG, "DBG cover queued ok=%d", net_request(&r) ? 1 : 0);
            break;
        }
        case APP_DBG_QUALITY:
            if (c->index >= 0 && c->index < QUALITY_COUNT) {
                s_app.quality = c->index;
                config_set_quality(c->index);
                s_app.dirty = true;
                ESP_LOGI(TAG, "DBG quality=%d", c->index);
            }
            break;
        case APP_DBG_OTG_PROMPT:
            s_app.otg_prompt = true;
            s_app.otg_sel = 0;
            s_app.dirty = true;
            break;
        case APP_DBG_OTG_START:
            if (usb_otg_start() == ESP_OK) {
                s_app.otg_prompt = false;
                s_app.otg_active = true;
                s_app.otg_dismissed = true;
                toast("USB-OTG 已启动");
            } else {
                toast("USB-OTG 启动失败");
            }
            s_app.dirty = true;
            break;
        case APP_DBG_OTG_STOP:
            usb_otg_stop();
            s_app.otg_active = false;
            s_app.otg_dismissed = true;
            s_app.dirty = true;
            break;
        case APP_DBG_STATUS:
            debug_print_status();
            break;
        default:
            break;
    }
}

bool app_debug_send(const app_debug_cmd_t *cmd)
{
    if (!s_debug_q || !cmd) return false;
    return xQueueSend(s_debug_q, cmd, 0) == pdPASS;
}

void app_debug_print_status(void)
{
    const app_debug_cmd_t command = {.type = APP_DBG_STATUS};
    app_debug_send(&command);
}

static void debug_print_status(void)
{
    player_state_t st = player_get_state();
    const cover_image_t *cover = cover_cache_image();
    ESP_LOGI(TAG, "DBG screen=%d home=%d pl=%d/%d tr=%d/%d local=%d/%d set=%d",
             (int)s_app.screen, s_app.home_sel, s_app.pl_sel, s_app.n_playlists,
             s_app.tr_sel, s_app.n_tracks, s_app.local_sel, s_app.n_local,
             s_app.set_sel);
    ESP_LOGI(TAG, "DBG player state=%d pos=%u dur=%u rate=%u bits=%d err=%s",
             (int)st, (unsigned)player_get_position_ms(),
             (unsigned)player_get_duration_ms(), (unsigned)player_get_sample_rate(),
             player_get_bits_per_sample(), player_get_error());
    ESP_LOGI(TAG, "DBG queue=%d idx=%d local=%d name=%s",
             s_app.n_queue, s_app.q_index, s_app.local_mode ? 1 : 0,
             (s_app.n_queue > 0 && s_app.q_index >= 0 &&
              s_app.q_index < s_app.n_queue) ? s_app.queue[s_app.q_index].name : "");
    ESP_LOGI(TAG, "DBG wifi connected=%d portal=%d ip=%s ssid=%s rssi=%d",
             wifi_manager_connected() ? 1 : 0,
             wifi_manager_portal_active() ? 1 : 0, wifi_manager_ip(),
             wifi_manager_ssid(), wifi_manager_rssi());
    ESP_LOGI(TAG, "DBG sd=%d heap=%u heap_min=%u psram=%u app_stack=%u",
             sd_card_is_mounted() ? 1 : 0,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    uint32_t lyric_ms = player_get_audible_position_ms();
    char lyric_now[LYRIC_LINE_MAX];
    lyric_highlight_t highlight;
    lyrics_current(lyric_ms, lyric_now, sizeof(lyric_now), &highlight);
    ESP_LOGI(TAG, "DBG cover=%u bytes lyrics=%d tick=%u dirty=%d toast=%s logout=%d/%d otg=%d/%d vol=%d/%d",
             cover ? (unsigned)cover->len : 0, lyrics_count(), (unsigned)s_app.tick,
             s_app.dirty ? 1 : 0, s_app.toast,
             s_app.logout_confirm ? 1 : 0, s_app.logout_hold_pct,
             s_app.otg_prompt ? 1 : 0, s_app.otg_active ? 1 : 0,
             s_app.volume, s_app.vol_overlay ? 1 : 0);
    ESP_LOGI(TAG, "DBG lyric=%s", lyric_now);
    ESP_LOGI(TAG, "DBG lyric time=%u word=%u+%u", (unsigned)lyric_ms,
             (unsigned)highlight.offset, (unsigned)highlight.length);
    if (s_app.screen == SCR_WEB) ESP_LOGI(TAG, "DBG login_qr=%d", s_app.web_qr_status);
}

void app_run(void)
{
    memset(&s_app, 0, sizeof(s_app));
    s_app.screen = SCR_HOME;
    s_app.back_screen = SCR_HOME;
    s_app.tracks_back = SCR_HOME;
    s_app.q_index = 0;
    s_app.quality = config_get_quality();
    s_app.volume = config_get_volume();
    s_app.brightness = config_get_brightness();
    s_app.portal = wifi_manager_portal_active();
    s_cookie_generation = config_cookie_generation();
    lyrics_clear();

    s_player_events = xQueueCreate(8, sizeof(player_event_t));
    s_debug_q = xQueueCreate(8, sizeof(app_debug_cmd_t));
    s_net_results = net_result_queue();
    debug_shell_start();
    player_init(s_player_events);
    player_set_volume(s_app.volume);
    net_task_start();
    s_net_results = net_result_queue();
    if (s_app.portal) {
        enter_portal_screen(SCR_HOME);
    } else if (wifi_manager_connected()) {
        if (config_has_cookie()) post_account();
    } else {
        toast("网络未连接");
    }

    uint32_t last_tick = 0;
    int64_t last_render = 0;
    bool last_online = wifi_manager_connected();
    player_state_t last_player_state = player_get_state();
    bool downloading = false;
    int64_t last_second = -1;
    int64_t logout_confirmed_at = 0;
    input_event_t iev;
    net_result_t nres;
    player_event_t pev;

    for (;;) {
        uint32_t generation = config_cookie_generation();
        if (generation != s_cookie_generation) {
            s_cookie_generation = generation;
            reset_cloud_state();
            if (wifi_manager_connected() && config_has_cookie()) post_account();
        }
        if (xQueueReceive(input_get_queue(), &iev, pdMS_TO_TICKS(20)) == pdPASS) {
            do {
                handle_input_event(&iev);
            } while (xQueueReceive(input_get_queue(), &iev, 0) == pdPASS);
        }
        while (s_net_results && xQueueReceive(s_net_results, &nres, 0) == pdPASS) {
            handle_net_result(&nres);
            net_result_free(&nres);
        }
        if (s_player_events) {
            while (xQueueReceive(s_player_events, &pev, 0) == pdPASS) {
                handle_player_event(pev);
            }
        }
        if (s_debug_q) {
            app_debug_cmd_t dcmd;
            while (xQueueReceive(s_debug_q, &dcmd, 0) == pdPASS) {
                handle_debug_cmd(&dcmd);
            }
        }

        int64_t now = now_ms();
        preload_next_track();
        if ((s_app.meta_pending || s_app.meta_cover_pending) && now >= s_app.meta_due_ms) {
            player_state_t mst = player_get_state();
            if (mst == PLAYER_ERROR || mst == PLAYER_IDLE || s_app.otg_active ||
                s_play_request != player_get_request_id()) {
                s_app.meta_pending = false;
                s_app.meta_cover_pending = false;
            } else if ((mst == PLAYER_PLAYING || mst == PLAYER_PAUSED) && s_app.n_queue > 0 &&
                       s_app.q_index >= 0 && s_app.q_index < s_app.n_queue) {
                const ne_track_t *track = &s_app.queue[s_app.q_index];
                if (s_app.meta_pending && s_app.local_mode) {
                    net_req_t meta = {
                        .type = NET_LOCAL_METADATA, .seq = s_metadata_seq,
                        .player_request = s_play_request, .card_generation = sd_card_mount_generation(),
                        .duration_ms = track->duration_ms,
                        .local_path = strdup(s_app.local_files[s_app.local_index].path),
                    };
                    if (meta.local_path && net_request(&meta)) s_app.meta_pending = false;
                    else heap_caps_free(meta.local_path);
                } else if (s_app.meta_pending) {
                    net_req_t lr = {
                        .type = NET_LYRICS, .id = track->id, .seq = s_metadata_seq, .player_request = s_play_request,
                    };
                    if (net_request(&lr)) s_app.meta_pending = false;
                }
                if (s_app.meta_cover_pending && !s_app.local_mode) {
                    net_req_t cr = {
                        .type = NET_COVER, .seq = s_metadata_seq, .player_request = s_play_request,
                    };
                    snprintf(cr.cover, sizeof(cr.cover), "%s", track->cover_url);
                    if (!cr.cover[0] || net_request(&cr)) s_app.meta_cover_pending = false;
                }
            }
            s_app.meta_due_ms = now + 500;
        }
        uint32_t tick = (uint32_t)(now / 100);
        if (tick != last_tick) {
            last_tick = tick;
            s_app.tick++;
        }
        bool online = wifi_manager_connected();
        if (online != last_online) {
            last_online = online;
            s_app.dirty = true;
            if (online && !s_app.account_ok && config_has_cookie()) post_account();
        }
        if (s_app.web_until_ms && (now >= s_app.web_until_ms || !online)) {
            close_web_screen(online ? "管理时间已结束" : "网络已断开");
        }
        poll_web_qr(now);
        if (now / 1000 != last_second) {
            last_second = now / 1000;
            if (s_app.screen == SCR_WEB) s_app.dirty = true;
        }
        player_state_t state = player_get_state();
        if (state != last_player_state) {
            last_player_state = state;
            s_app.dirty = true;
        }
        bool busy = download_busy();
        if (downloading && !busy) {
            char status[80];
            download_status(status, sizeof(status));
            toast("%s", status);
        }
        downloading = busy;
        static int64_t last_minute = -1;
        if (now / 60000 != last_minute) {
            last_minute = now / 60000;
            s_app.dirty = true;
        }
        if (s_app.toast[0] && now >= s_app.toast_until_ms) {
            s_app.toast[0] = 0;
            s_app.dirty = true;
        }
        if (s_app.vol_overlay && now >= s_app.vol_until_ms) {
            s_app.vol_overlay = false;
            s_app.dirty = true;
        }
        if (s_app.logout_confirm && s_app.logout_hold_start) {
            int64_t held = now - s_app.logout_hold_start;
            int pct = held >= LOGOUT_HOLD_MS ? 100 : (int)(held * 100 / LOGOUT_HOLD_MS);
            if (pct != s_app.logout_hold_pct) {
                s_app.logout_hold_pct = pct;
                s_app.dirty = true;
            }
            if (pct == 100) {
                if (!logout_confirmed_at) logout_confirmed_at = now;
                else if (now - logout_confirmed_at >= 100) do_logout();
            }
        } else {
            logout_confirmed_at = 0;
        }
        if (s_app.color_test && now >= s_app.color_next_ms) {
            s_app.color_idx = (s_app.color_idx + 1) % COLOR_TEST_COUNT;
            s_app.color_next_ms = now + 2000;
            s_app.dirty = true;
            ESP_LOGI(TAG, "colortest: %d %s #%06x", s_app.color_idx,
                     s_color_names[s_app.color_idx],
                     (unsigned)s_color_hex[s_app.color_idx]);
        }

        bool animate = s_app.screen == SCR_NOW || busy;
        int render_interval = s_app.logout_hold_start ? 40 : 100;
        if ((s_app.dirty || animate) && now - last_render >= render_interval) {
            ui_draw(&s_app);
            last_render = now;
            s_app.dirty = false;
        }
    }
}

void app_ui_search(const char *text)
{
    if (!text) text = "";
    snprintf(s_app.query, sizeof(s_app.query), "%s", text);
    request_search();
    s_app.dirty = true;
}

void app_ui_back(void)
{
    s_app.screen = SCR_HOME;
    s_app.dirty = true;
}

bool app_get_account_info(char *nickname, size_t nickname_len, int64_t *uid, int *vip_type)
{
    bool ok;
    portENTER_CRITICAL(&s_account_lock);
    ok = s_app.account_ok;
    if (nickname && nickname_len) snprintf(nickname, nickname_len, "%s", ok ? s_app.account.nickname : "");
    if (uid) *uid = ok ? s_app.account.user_id : 0;
    if (vip_type) *vip_type = ok ? s_app.account.vip_type : 0;
    portEXIT_CRITICAL(&s_account_lock);
    return ok;
}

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
    local_media_free(s_app.local_files);
    s_app.local_files = NULL;
    s_app.n_local = local_media_scan(&s_app.local_files);
    s_app.local_sel = 0;
    s_app.local_top = 0;
    if (s_app.n_local <= 0) {
        s_app.local_files = NULL;
        toast("SD 卡中没有 MP3/FLAC 文件");
        return;
    }
    s_app.screen = SCR_LOCAL;
    s_app.dirty = true;
}

static void play_local_at(int index)
{
    if (!s_app.local_files || index < 0 || index >= s_app.n_local) return;
    local_file_t *f = &s_app.local_files[index];
    heap_caps_free(s_app.queue);
    s_app.queue = psram_alloc(sizeof(ne_track_t));
    if (!s_app.queue) return;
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
    lyrics_clear();
    cover_cache_clear();
    ESP_LOGI(TAG, "local play %s", f->path);
    ESP_LOGI(TAG, "local tags: title=%s artist=%s album=%s dur=%u rate=%u bits=%u ch=%u",
             f->name, f->artist, f->album, (unsigned)f->duration_ms,
             (unsigned)f->sample_rate, f->bits, f->channels);
    player_play_file(f->path, f->duration_ms, f->sample_rate, f->bits, f->channels);

    /* Switch the screen before parsing a potentially huge embedded cover;
     * otherwise the old song stays visible for several seconds.  The music
     * icon fills the artwork while the cover is being prepared. */
    goto_now();
    ui_draw(&s_app);

    /* Embedded metadata is parsed both for MP3 (ID3v2) and FLAC (Vorbis
     * comments / PICTURE).  A sidecar .lrc remains the last fallback. */
    char *embedded_lyrics = NULL;
    if (local_media_load_lyrics(f->path, &embedded_lyrics, NULL)) {
        lyrics_load_text(embedded_lyrics, f->duration_ms);
        heap_caps_free(embedded_lyrics);
    } else {
        char lrc[640];
        local_media_make_lrc_path(f->path, lrc, sizeof(lrc));
        lyrics_load_file(lrc);
    }

    char embedded_cover[128];
    if (local_media_extract_cover(f->path, embedded_cover, sizeof(embedded_cover))) {
        cover_cache_set_file(embedded_cover);
    }
    s_app.dirty = true;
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

static void cycle_quality(int dir)
{
    int q = (s_app.quality + dir + 5) % 5;
    s_app.quality = q;
    config_set_quality(q);
    toast("音质: %s (下一首)", config_quality_name(q));
    s_app.dirty = true;
}

static void schedule_current_lyrics(void)
{
    if (s_app.local_mode) return;   /* local files are loaded synchronously */
    /* Never show the previous track's artwork/lyrics under a new title
     * while the network fetch is in flight.  The music-note placeholder is
     * shown until the new cover arrives. */
    lyrics_clear();
    cover_cache_clear();
    s_app.dirty = true;
    s_app.meta_pending = true;
    s_app.meta_due_ms = now_ms() + 4000;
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
    s_app.q_index = index;
    s_app.local_mode = false;
    goto_now();
    player_play(s_app.queue[index].id, s_app.queue[index].duration_ms, s_app.quality);
    schedule_current_lyrics();
    ESP_LOGI(TAG, "play %s", s_app.queue[index].name);
}

static void skip_track(int dir)
{
    if (s_app.local_mode && s_app.n_local > 0) {
        s_app.local_index = (s_app.local_index + dir + s_app.n_local) % s_app.n_local;
        play_local_at(s_app.local_index);
        return;
    }
    if (s_app.n_queue == 0) {
        toast("播放队列为空");
        return;
    }
    s_app.q_index = (s_app.q_index + dir + s_app.n_queue) % s_app.n_queue;
    player_play(s_app.queue[s_app.q_index].id, s_app.queue[s_app.q_index].duration_ms,
                s_app.quality);
    schedule_current_lyrics();
    s_app.tick = 0;
    goto_now();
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
            player_play(s_app.queue[s_app.q_index].id, s_app.queue[s_app.q_index].duration_ms,
                        s_app.quality);
        }
    } else {
        player_toggle_pause();
    }
    goto_now();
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
    switch (s_app.screen) {
        case SCR_PLAYLISTS: s_app.screen = SCR_HOME; break;
        case SCR_TRACKS: s_app.screen = s_app.tracks_back; break;
        case SCR_KEYBOARD: s_app.screen = SCR_HOME; break;
        case SCR_NOW: s_app.screen = s_app.back_screen; break;
        case SCR_SETTINGS: s_app.screen = SCR_HOME; break;
        case SCR_INFO: s_app.screen = SCR_SETTINGS; break;
        case SCR_LOCAL: s_app.screen = SCR_HOME; break;
        case SCR_PORTAL: {
            wifi_manager_stop_portal();
            s_app.portal = false;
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
                toast("账号同步中，请稍候");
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
                toast("账号同步中，请稍候");
            } else {
                s_pending = PEND_PLAYLISTS;
                request_playlists_user();
            }
            break;
        case HOME_DAILY:
            if (!s_app.account_ok) toast("Cookie 失效，请配网更新");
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
            if (s_app.n_queue > 0) goto_now();
            else toast("还没有播放歌曲");
            break;
        case HOME_SETTINGS:
            s_app.screen = SCR_SETTINGS;
            s_app.set_sel = 0;
            s_app.set_top = 0;
            s_app.dirty = true;
            break;
    }
}

static void activate_setting(void)
{
    switch (s_app.set_sel) {
        case 0: cycle_quality(1); break;
        case 1: apply_volume(s_app.volume + 5); break;
        case 2:
            enter_portal_screen(SCR_SETTINGS);
            break;
        case 3:
            post_account();
            break;
        case 4:
            if (s_app.n_queue == 0 || s_app.q_index >= s_app.n_queue) {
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
        case 5:
            s_app.logout_confirm = true;
            s_app.logout_hold_start = 0;
            s_app.logout_hold_pct = 0;
            s_app.dirty = true;
            break;
        case 6:
            s_app.screen = SCR_INFO;
            s_app.back_screen = SCR_SETTINGS;
            s_app.dirty = true;
            break;
    }
}

static void do_logout(void)
{
    config_clear_cookie();
    player_stop();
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
    heap_caps_free(s_app.queue);
    s_app.queue = NULL;
    s_app.n_queue = 0;
    s_app.q_index = 0;
    local_media_free(s_app.local_files);
    s_app.local_files = NULL;
    s_app.n_local = 0;
    s_app.local_index = 0;
    s_app.local_mode = false;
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
    s_app.logout_confirm = false;
    s_app.meta_pending = false;
    s_app.logout_hold_start = 0;
    s_app.logout_hold_pct = 0;
    s_app.screen = SCR_HOME;
    s_app.dirty = true;
    toast("已退出登录，Cookie 已永久清除");
}

#define LIST_VISIBLE 6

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
        if (ev->key == KEY_CENTER) {
            if (ev->action == INPUT_PRESS) {
                s_app.logout_hold_start = now_ms();
                s_app.logout_hold_pct = 0;
                s_app.dirty = true;
            } else if (ev->action == INPUT_RELEASE) {
                if (s_app.logout_hold_pct >= 100) {
                    do_logout();
                } else {
                    s_app.logout_hold_start = 0;
                    s_app.logout_hold_pct = 0;
                    s_app.dirty = true;
                }
            }
        } else if (ev->key == KEY_BACK && ev->action != INPUT_RELEASE) {
            s_app.logout_confirm = false;
            s_app.logout_hold_start = 0;
            s_app.logout_hold_pct = 0;
            s_app.dirty = true;
        }
        return;
    }

    if (ev->action == INPUT_RELEASE) return;

    switch (ev->key) {
        case KEY_BACK: handle_back(); return;
        case KEY_PLAY: toggle_play(); return;
        case KEY_PREV: skip_track(-1); return;
        case KEY_NEXT: skip_track(1); return;
        case KEY_FAV: toggle_like(); return;
        default: break;
    }

    switch (s_app.screen) {
        case SCR_HOME:
            if (ev->key == KEY_UP) {
                if (s_app.home_sel > 0) s_app.home_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.home_sel < HOME_COUNT - 1) s_app.home_sel++;
            } else if (ev->key == KEY_CENTER || ev->key == KEY_RIGHT) {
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
                s_app.local_index = s_app.local_sel;
                play_local_at(s_app.local_sel);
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
                player_toggle_pause();
                s_app.dirty = true;
            }
            break;
        case SCR_SETTINGS:
            if (ev->key == KEY_UP) {
                if (s_app.set_sel > 0) s_app.set_sel--;
            } else if (ev->key == KEY_DOWN) {
                if (s_app.set_sel < 6) s_app.set_sel++;
            } else if (ev->key == KEY_LEFT) {
                if (s_app.set_sel == 0) cycle_quality(-1);
                else if (s_app.set_sel == 1) apply_volume(s_app.volume - 5);
            } else if (ev->key == KEY_RIGHT) {
                if (s_app.set_sel == 0) cycle_quality(1);
                else if (s_app.set_sel == 1) apply_volume(s_app.volume + 5);
            } else if (ev->key == KEY_CENTER) {
                activate_setting();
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
    if (s_app.pl_sel >= s_app.n_playlists) s_app.pl_sel = s_app.n_playlists ? 0 : 0;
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

static void handle_net_result(net_result_t *res)
{
    bool authed = config_get_cookie()[0] != 0;
    if (!authed && (res->type == NET_ACCOUNT || res->type == NET_PLAYLISTS ||
                    res->type == NET_LIKED_IDS || res->type == NET_LIKE ||
                    res->type == NET_TRACKS || res->type == NET_DAILY)) {
        if (res->type == NET_ACCOUNT) {
            portENTER_CRITICAL(&s_account_lock);
            s_app.account_ok = false;
            portEXIT_CRITICAL(&s_account_lock);
        }
        return;
    }
    switch (res->type) {
        case NET_ACCOUNT:
            if (res->err != ESP_OK) {
                portENTER_CRITICAL(&s_account_lock);
                s_app.account_ok = false;
                portEXIT_CRITICAL(&s_account_lock);
                toast("Cookie 失效，请配网更新");
            } else {
                portENTER_CRITICAL(&s_account_lock);
                s_app.account = res->account;
                s_app.account_ok = true;
                portEXIT_CRITICAL(&s_account_lock);
                toast("账号已同步: %s", s_app.account.nickname);
                request_playlists_boot();
                request_liked_boot();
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
            ESP_LOGI(TAG, "metadata lyrics lines=%d", res->count);
            s_app.dirty = true;
            break;
        case NET_COVER:
            s_app.dirty = true;
            break;
    }
}

static void handle_player_event(player_event_t ev)
{
    switch (ev) {
        case PLAYER_EVT_FINISHED:
            if (s_app.local_mode && s_app.n_local > 0) {
                s_app.local_index = (s_app.local_index + 1) % s_app.n_local;
                play_local_at(s_app.local_index);
                break;
            }
            if (s_app.n_queue > 0 && s_app.q_index + 1 < s_app.n_queue) {
                s_app.q_index++;
                player_play(s_app.queue[s_app.q_index].id,
                            s_app.queue[s_app.q_index].duration_ms, s_app.quality);
                schedule_current_lyrics();
                s_app.tick = 0;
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
        case PLAYER_EVT_STOPPED:
            break;
    }
    s_app.dirty = true;
}

static void debug_start_song(int64_t id, const char *cover)
{
    heap_caps_free(s_app.queue);
    s_app.queue = psram_alloc(sizeof(ne_track_t));
    if (!s_app.queue) {
        ESP_LOGE(TAG, "DBG no memory for test track");
        return;
    }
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
    player_play(id, 0, s_app.quality);
    schedule_current_lyrics();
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
            if (index > 6) index = 6;
            s_app.set_sel = index;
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
            s_app.screen = s_app.portal_back;
            if (s_app.screen == SCR_PORTAL) s_app.screen = SCR_HOME;
            s_app.dirty = true;
            break;
        case APP_DBG_LOGOUT_SHOW:
            s_app.logout_confirm = true;
            s_app.logout_hold_start = 0;
            s_app.logout_hold_pct = 0;
            s_app.dirty = true;
            break;
        case APP_DBG_LOGOUT_CANCEL:
            s_app.logout_confirm = false;
            s_app.logout_hold_start = 0;
            s_app.logout_hold_pct = 0;
            s_app.dirty = true;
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
            net_req_t r = {.type = NET_LYRICS, .id = c->id};
            ESP_LOGI(TAG, "DBG lyrics queued id=%lld ok=%d",
                     (long long)c->id, net_request(&r) ? 1 : 0);
            break;
        }
        case APP_DBG_COVER: {
            net_req_t r;
            memset(&r, 0, sizeof(r));
            r.type = NET_COVER;
            snprintf(r.cover, sizeof(r.cover), "%.*s",
                     (int)sizeof(r.cover) - 1, c->cover);
            ESP_LOGI(TAG, "DBG cover queued ok=%d", net_request(&r) ? 1 : 0);
            break;
        }
        case APP_DBG_QUALITY:
            if (c->index >= 0 && c->index <= 4) {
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
    player_state_t st = player_get_state();
    const char *cover = cover_cache_path();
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
    ESP_LOGI(TAG, "DBG sd=%d free=%llu heap=%u heap_min=%u psram=%u app_stack=%u",
             sd_card_is_mounted() ? 1 : 0,
             (unsigned long long)sd_card_free_bytes(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    char lyric_now[192] = "";
    lyrics_current(player_get_position_ms(), lyric_now, sizeof(lyric_now), NULL, 0);
    ESP_LOGI(TAG, "DBG cover=%s lyrics=%d tick=%u dirty=%d toast=%s logout=%d/%d otg=%d/%d vol=%d/%d",
             cover ? cover : "(none)", lyrics_count(), (unsigned)s_app.tick,
             s_app.dirty ? 1 : 0, s_app.toast,
             s_app.logout_confirm ? 1 : 0, s_app.logout_hold_pct,
             s_app.otg_prompt ? 1 : 0, s_app.otg_active ? 1 : 0,
             s_app.volume, s_app.vol_overlay ? 1 : 0);
    ESP_LOGI(TAG, "DBG lyric=%s", lyric_now);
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
    s_app.portal = wifi_manager_portal_active();
    snprintf(s_app.portal_ssid, sizeof(s_app.portal_ssid), "%s", wifi_manager_ap_ssid());
    snprintf(s_app.portal_pass, sizeof(s_app.portal_pass), "%s", wifi_manager_ap_pass());

    s_player_events = xQueueCreate(8, sizeof(player_event_t));
    s_debug_q = xQueueCreate(8, sizeof(app_debug_cmd_t));
    s_net_results = net_result_queue();
    debug_shell_start();
    player_init(s_player_events);
    player_set_volume(s_app.volume);
    net_task_start();
    s_net_results = net_result_queue();
    if (!s_app.portal && wifi_manager_connected()) {
        ESP_LOGI(TAG, "heap before web: internal=%u psram=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        web_server_start();
    }

    if (!s_app.portal && wifi_manager_connected()) {
        post_account();
    } else if (s_app.portal) {
        toast("未连接网络，在线功能不可用");
    } else {
        toast("网络未连接");
    }

    uint32_t last_tick = 0;
    int64_t last_render = 0;
    bool last_online = wifi_manager_connected();
    input_event_t iev;
    net_result_t nres;
    player_event_t pev;

    for (;;) {
        if (xQueueReceive(input_get_queue(), &iev, pdMS_TO_TICKS(20)) == pdPASS) {
            handle_input_event(&iev);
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
        if (s_app.meta_pending && now >= s_app.meta_due_ms) {
            player_state_t mst = player_get_state();
            if (mst == PLAYER_PLAYING || mst == PLAYER_PAUSED) {
                bool ok = true;
                if (s_app.n_queue > 0 && s_app.q_index >= 0 &&
                    s_app.q_index < s_app.n_queue) {
                    net_req_t cr;
                    memset(&cr, 0, sizeof(cr));
                    cr.type = NET_COVER;
                    snprintf(cr.cover, sizeof(cr.cover), "%.*s",
                             (int)sizeof(cr.cover) - 1,
                             s_app.queue[s_app.q_index].cover_url);
                    if (cr.cover[0]) ok = net_request(&cr);
                    net_req_t lr = {.type = NET_LYRICS,
                                    .id = s_app.queue[s_app.q_index].id};
                    if (ok) ok = net_request(&lr);
                }
                if (ok) s_app.meta_pending = false;
                else s_app.meta_due_ms = now + 500;
            } else if (mst == PLAYER_ERROR || mst == PLAYER_IDLE) {
                s_app.meta_pending = false;
            } else {
                s_app.meta_due_ms = now + 400;
            }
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
        }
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
        if (s_app.logout_confirm) {
            int pct = 0;
            if (s_app.logout_hold_start > 0) {
                int64_t held = now - s_app.logout_hold_start;
                pct = held >= 1500 ? 100 : (int)(held * 100 / 1500);
            }
            if (pct != s_app.logout_hold_pct) {
                s_app.logout_hold_pct = pct;
                s_app.dirty = true;
            }
        }
        if (s_app.color_test && now >= s_app.color_next_ms) {
            s_app.color_idx = (s_app.color_idx + 1) % COLOR_TEST_COUNT;
            s_app.color_next_ms = now + 2000;
            s_app.dirty = true;
            ESP_LOGI(TAG, "colortest: %d %s #%06x", s_app.color_idx,
                     s_color_names[s_app.color_idx],
                     (unsigned)s_color_hex[s_app.color_idx]);
        }

        bool animate = (s_app.screen == SCR_NOW) || s_app.loading ||
                       s_app.toast[0] || s_app.vol_overlay ||
                       s_app.logout_confirm;
        if ((s_app.dirty || animate) && now - last_render >= 100) {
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
    if (nickname && nickname_len) {
        snprintf(nickname, nickname_len, "%s", s_app.account.nickname);
    }
    if (uid) *uid = s_app.account.user_id;
    if (vip_type) *vip_type = s_app.account.vip_type;
    portEXIT_CRITICAL(&s_account_lock);
    return ok;
}

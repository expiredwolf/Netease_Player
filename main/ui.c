#include "ui.h"
#include "app.h"
#include "ssd1306.h"
#include "fonts.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "audio_player.h"
#include "esp_timer.h"

#define UI_PREVIEW 0
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* small icons                                                        */
/* ------------------------------------------------------------------ */
static const uint8_t heart_fill[6] = {
    0b0110110,
    0b1111111,
    0b1111111,
    0b0111110,
    0b0011100,
    0b0001000,
};
static const uint8_t heart_line[6] = {
    0b0110110,
    0b1001001,
    0b1000001,
    0b0100010,
    0b0010100,
    0b0001000,
};

static void draw_heart(int x, int y, bool filled, int color)
{
    const uint8_t *h = filled ? heart_fill : heart_line;
    for (int row = 0; row < 6; row++) {
        for (int col = 0; col < 7; col++) {
            if (h[row] & (0x40 >> col)) ssd1306_draw_pixel(x + col, y + row, (uint8_t)color);
        }
    }
}

static void draw_play_icon(int x, int y, bool playing, int color)
{
    if (playing) {
        for (int row = 0; row < 8; row++) {
            for (int col = 2; col < 4; col++) ssd1306_draw_pixel(x + col, y + row, (uint8_t)color);
            for (int col = 5; col < 7; col++) ssd1306_draw_pixel(x + col, y + row, (uint8_t)color);
        }
    } else {
        for (int row = 0; row < 8; row++) {
            int w = (row < 4) ? row + 2 : 8 - row + 1;
            for (int col = 0; col < w; col++) ssd1306_draw_pixel(x + 1 + col, y + row, (uint8_t)color);
        }
    }
}

static void draw_wifi(int x, int y, int rssi, bool connected)
{
    if (!connected) {
        for (int i = 0; i < 4; i++) ssd1306_draw_pixel(x + i * 3, y + 8, 1);
        ssd1306_draw_pixel(x + 3, y + 2, 1);
        ssd1306_draw_pixel(x + 4, y + 3, 1);
        ssd1306_draw_pixel(x + 5, y + 4, 1);
        return;
    }
    int level = rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -78 ? 2 : 1;
    for (int i = 0; i < 4; i++) {
        int h = 3 + i * 2;
        if (i < level) ssd1306_fill_rect(x + i * 3, y + 9 - h, 2, h, 1);
    }
}

static void draw_spinner(int cx, int cy, uint32_t tick)
{
    static const int8_t p[8][2] = {
        {0, -4}, {3, -3}, {4, 0}, {3, 3}, {0, 4}, {-3, 3}, {-4, 0}, {-3, -3},
    };
    for (int i = 0; i < 8; i++) {
        if (((i + (int)(tick / 2)) & 7) < 5) {
            ssd1306_fill_rect(cx + p[i][0], cy + p[i][1], 2, 2, 1);
        }
    }
}

/* ------------------------------------------------------------------ */
/* text helpers                                                       */
/* ------------------------------------------------------------------ */
static void text_center(int y, const char *text, font_size_t size, int color)
{
    int w = font_text_width(text, size);
    font_draw_text((128 - w) / 2, y, text, size, (uint8_t)color, 128, 0);
}

static void marquee(int x, int y, const char *text, font_size_t size, int color,
                    int max_w, uint32_t tick)
{
    if (!text) return;
    int w = font_text_width(text, size);
    int off = 0;
    if (w > max_w) {
        int period = w + 24;
        off = (int)((tick / 2) % (uint32_t)period);
    }
    font_draw_text(x, y, text, size, (uint8_t)color, max_w, off);
}

static void draw_header(const char *title)
{
    char tm[8] = "--:--";
    wifi_manager_time(tm, sizeof(tm));
    font_draw_text(2, 0, title, FONT_12, 1, 82, 0);
    font_draw_text(86, 0, tm, FONT_12, 1, 32, 0);
    draw_wifi(118, 1, wifi_manager_rssi(), wifi_manager_connected());
    ssd1306_draw_hline(0, 12, 128, 1);
}

static void draw_row_bg(int y, bool selected)
{
    if (selected) ssd1306_fill_rect(0, y, 128, 12, 1);
}

static void draw_toast(const app_state_t *a, int64_t now_ms)
{
    if (!a->toast[0] || now_ms >= a->toast_until_ms) return;
    ssd1306_fill_rect(0, 50, 128, 14, 0);
    ssd1306_draw_rect(1, 50, 126, 13, 1);
    font_draw_text(4, 51, a->toast, FONT_12, 1, 120, 0);
}

static void draw_volume(const app_state_t *a, int64_t now_ms)
{
    if (!a->vol_overlay || now_ms >= a->vol_until_ms) return;
    ssd1306_fill_rect(18, 34, 92, 26, 0);
    ssd1306_draw_rect(18, 34, 92, 26, 1);
    char buf[24];
    snprintf(buf, sizeof(buf), "音量 %d%%", a->volume);
    text_center(37, buf, FONT_12, 1);
    ssd1306_draw_rect(26, 52, 76, 5, 1);
    int fill = a->volume * 72 / 100;
    if (fill > 0) ssd1306_fill_rect(28, 54, fill, 1, 1);
}

static void draw_loading(const app_state_t *a, int64_t now_ms)
{
    (void)now_ms;
    if (!a->loading) return;
    ssd1306_fill_rect(10, 22, 108, 30, 0);
    ssd1306_draw_rect(10, 22, 108, 30, 1);
    draw_spinner(25, 37, a->tick);
    font_draw_text(38, 31, a->loading_text[0] ? a->loading_text : "加载中...",
                   FONT_12, 1, 86, 0);
}

static void ensure_visible(int sel, int *top, int count, int rows)
{
    if (sel < *top) *top = sel;
    if (sel >= *top + rows) *top = sel - rows + 1;
    if (*top < 0) *top = 0;
    if (*top > count - rows) *top = count > rows ? count - rows : 0;
    if (*top < 0) *top = 0;
}

/* ------------------------------------------------------------------ */
/* screens                                                            */
/* ------------------------------------------------------------------ */
static void screen_home(const app_state_t *a)
{
    static const char *labels[HOME_COUNT] = {
        "我喜欢的音乐", "我的歌单", "每日推荐", "搜索", "正在播放", "设置",
    };
    draw_header("网易云音乐");
    int top = a->home_top;
    ensure_visible(a->home_sel, &top, HOME_COUNT, 4);
    for (int i = 0; i < 4 && top + i < HOME_COUNT; i++) {
        int idx = top + i;
        int y = 13 + i * 12;
        bool sel = idx == a->home_sel;
        draw_row_bg(y, sel);
        int x = 3;
        if (idx == HOME_LIKED) {
            draw_heart(x, y + 3, true, sel ? 0 : 1);
            x += 9;
        } else if (idx == HOME_PLAYLISTS) {
            /* small list icon */
            for (int k = 0; k < 3; k++) ssd1306_draw_hline(x, y + 3 + k * 3, 7, sel ? 0 : 1);
            x += 9;
        } else if (idx == HOME_DAILY) {
            ssd1306_draw_rect(x, y + 2, 8, 8, sel ? 0 : 1);
            ssd1306_draw_hline(x + 2, y + 4, 4, sel ? 0 : 1);
            x += 10;
        } else if (idx == HOME_SEARCH) {
            ssd1306_draw_rect(x, y + 3, 6, 6, sel ? 0 : 1);
            ssd1306_draw_hline(x + 6, y + 9, 3, sel ? 0 : 1);
            x += 10;
        } else if (idx == HOME_NOW) {
            draw_play_icon(x, y + 2, player_get_state() == PLAYER_PLAYING, sel ? 0 : 1);
            x += 9;
        } else {
            for (int k = 0; k < 3; k++) ssd1306_draw_pixel(x + 3, y + 2 + k * 3, sel ? 0 : 1);
            x += 9;
        }
        font_draw_text(x, y, labels[idx], FONT_12, sel ? 0 : 1, 118 - x, 0);
        if (idx == HOME_LIKED && a->n_liked > 0) {
            char n[12];
            snprintf(n, sizeof(n), "%d", a->n_liked);
            int w = font_text_width(n, FONT_12);
            font_draw_text(124 - w, y, n, FONT_12, sel ? 0 : 1, w, 0);
        }
    }
    if (a->home_sel > a->home_top && a->home_top > 0) {
        ssd1306_draw_pixel(125, 15, 1);
    }
    if (a->home_top + 4 < HOME_COUNT) {
        ssd1306_draw_pixel(125, 59, 1);
    }
}

static void screen_playlists(const app_state_t *a)
{
    char hdr[48];
    snprintf(hdr, sizeof(hdr), "我的歌单 %d", a->n_playlists);
    draw_header(hdr);
    if (a->n_playlists == 0) {
        text_center(30, "暂无歌单", FONT_16, 1);
        return;
    }
    int top = a->pl_top;
    ensure_visible(a->pl_sel, &top, a->n_playlists, 4);
    for (int i = 0; i < 4 && top + i < a->n_playlists; i++) {
        int idx = top + i;
        int y = 13 + i * 12;
        bool sel = idx == a->pl_sel;
        draw_row_bg(y, sel);
        const ne_playlist_t *p = &a->playlists[idx];
        int x = 3;
        if (p->special) {
            draw_heart(x, y + 3, true, sel ? 0 : 1);
            x += 9;
        } else if (p->subscribed) {
            ssd1306_draw_hline(x, y + 3, 6, sel ? 0 : 1);
            ssd1306_draw_hline(x, y + 6, 6, sel ? 0 : 1);
            ssd1306_draw_hline(x, y + 9, 6, sel ? 0 : 1);
            x += 9;
        }
        char cnt[12];
        snprintf(cnt, sizeof(cnt), "%d", p->track_count);
        int cw = font_text_width(cnt, FONT_12);
        font_draw_text(x, y, p->name, FONT_12, sel ? 0 : 1, 118 - x - cw, 0);
        font_draw_text(124 - cw, y, cnt, FONT_12, sel ? 0 : 1, cw, 0);
    }
}

static void screen_tracks(const app_state_t *a)
{
    char hdr[80];
    snprintf(hdr, sizeof(hdr), "%s", a->tracks_title[0] ? a->tracks_title : "歌曲");
    draw_header(hdr);
    if (a->n_tracks == 0) {
        text_center(30, "暂无歌曲", FONT_16, 1);
        return;
    }
    int top = a->tr_top;
    ensure_visible(a->tr_sel, &top, a->n_tracks, 4);
    int64_t cur = player_get_song_id();
    for (int i = 0; i < 4 && top + i < a->n_tracks; i++) {
        int idx = top + i;
        int y = 13 + i * 12;
        bool sel = idx == a->tr_sel;
        draw_row_bg(y, sel);
        char idxbuf[16];
        snprintf(idxbuf, sizeof(idxbuf), "%d", idx + 1);
        font_draw_text(3, y, idxbuf, FONT_12, sel ? 0 : 1, 24, 0);
        const ne_track_t *t = &a->tracks[idx];
        font_draw_text(26, y, t->name, FONT_12, sel ? 0 : 1, 92, 0);
        if (t->id == cur) draw_play_icon(120, y + 2, true, sel ? 0 : 1);
    }
}

static const char *kb_keys[40] = {
    "a","b","c","d","e","f","g","h","i","j",
    "k","l","m","n","o","p","q","r","s","t",
    "u","v","w","x","y","z","0","1","2","3",
    "4","5","6","7","8","9","SP","DL","CL","OK",
};

static void screen_keyboard(const app_state_t *a)
{
    /* query line */
    ssd1306_fill_rect(0, 0, 128, 12, 0);
    font_draw_text(2, 0, "搜索", FONT_12, 1, 26, 0);
    ssd1306_draw_vline(28, 1, 10, 1);
    int qw = font_text_width(a->query, FONT_12);
    font_draw_text(31, 0, a->query, FONT_12, 1, 94, 0);
    if ((a->tick / 5) % 2 == 0 && qw < 94) {
        ssd1306_draw_vline(31 + qw, 1, 10, 1);
    }
    if (!a->query[0]) {
        font_draw_text(31, 0, "拼音或英文", FONT_12, 1, 94, 0);
    }
    ssd1306_draw_hline(0, 12, 128, 1);

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10; c++) {
            int x = 4 + c * 12;
            int y = 14 + r * 12;
            bool sel = (r == a->kb_row && c == a->kb_col);
            if (sel) ssd1306_fill_rect(x, y, 12, 12, 1);
            const char *k = kb_keys[r * 10 + c];
            int w = font_text_width(k, FONT_12);
            font_draw_text(x + (12 - w) / 2, y, k, FONT_12, sel ? 0 : 1, 12, 0);
        }
    }
}

static void fmt_time(uint32_t ms, char *buf, size_t n)
{
    if (ms == 0) {
        snprintf(buf, n, "--:--");
    } else {
        snprintf(buf, n, "%u:%02u", (unsigned)(ms / 60000u), (unsigned)((ms / 1000u) % 60u));
    }
}

static void screen_now(const app_state_t *a, int64_t now_ms)
{
    (void)now_ms;
    bool liked = false;
    int64_t cur_id = player_get_song_id();
    for (int i = 0; i < a->n_liked; i++) if (a->liked[i] == cur_id) liked = true;
    draw_heart(2, 3, liked, 1);
    font_draw_text(12, 0, "正在播放", FONT_12, 1, 52, 0);
    font_draw_text(64, 0, config_quality_name(a->quality), FONT_12, 1, 52, 0);
    draw_wifi(118, 1, wifi_manager_rssi(), wifi_manager_connected());
    ssd1306_draw_hline(0, 12, 128, 1);

    player_state_t st = player_get_state();
    const ne_track_t *tr = (a->q_index >= 0 && a->q_index < a->n_queue)
                               ? &a->queue[a->q_index] : NULL;
    if (st == PLAYER_ERROR) {
        ssd1306_fill_rect(2, 16, 124, 46, 0);
        ssd1306_draw_rect(2, 16, 124, 46, 1);
        text_center(20, "播放失败", FONT_16, 1);
        font_draw_text(6, 38, player_get_error(), FONT_12, 1, 116, 0);
        font_draw_text(6, 51, "PLAY 重试   BACK 返回", FONT_12, 1, 116, 0);
        return;
    }

    bool playing = st == PLAYER_PLAYING;
    draw_play_icon(1, 15, playing, 1);
    if (st == PLAYER_LOADING || st == PLAYER_BUFFERING) {
        draw_spinner(10, 22, a->tick);
        font_draw_text(22, 15, st == PLAYER_LOADING ? "加载中..." : "缓冲中...",
                       FONT_16, 1, 104, 0);
        font_draw_text(2, 34, tr ? tr->artist : "", FONT_12, 1, 124, 0);
    } else {
        marquee(12, 14, tr ? tr->name : "暂无播放", FONT_16, 1, 114, a->tick);
        marquee(2, 31, tr ? tr->artist : "", FONT_12, 1, 124, a->tick);
    }

    uint32_t pos = player_get_position_ms();
    uint32_t dur = player_get_duration_ms();
    if (dur == 0 && tr) dur = tr->duration_ms;
    int pct = dur ? (int)((uint64_t)pos * 100 / dur) : 0;
    if (pct > 100) pct = 100;
    ssd1306_draw_rect(4, 45, 120, 5, 1);
    if (pct > 0) ssd1306_fill_rect(6, 47, (116 * pct) / 100, 1, 1);

    char t1[12], t2[12];
    fmt_time(pos, t1, sizeof(t1));
    fmt_time(dur, t2, sizeof(t2));
    font_draw_text(4, 52, t1, FONT_12, 1, 36, 0);
    int w2 = font_text_width(t2, FONT_12);
    font_draw_text(124 - w2, 52, t2, FONT_12, 1, w2, 0);
    if (st == PLAYER_PAUSED) {
        text_center(52, "暂停", FONT_12, 1);
    } else if (st == PLAYER_BUFFERING) {
        text_center(52, "缓冲", FONT_12, 1);
    }
}

static void screen_settings(const app_state_t *a)
{
    static const char *labels[] = {"音质", "音量", "配网", "刷新资料", "退出登录", "关于", "返回"};
    draw_header("设置");
    int count = 7;
    int top = a->set_top;
    ensure_visible(a->set_sel, &top, count, 4);
    for (int i = 0; i < 4 && top + i < count; i++) {
        int idx = top + i;
        int y = 13 + i * 12;
        bool sel = idx == a->set_sel;
        draw_row_bg(y, sel);
        font_draw_text(4, y, labels[idx], FONT_12, sel ? 0 : 1, 70, 0);
        char val[24] = "";
        if (idx == 0) snprintf(val, sizeof(val), "%s", config_quality_name(a->quality));
        else if (idx == 1) snprintf(val, sizeof(val), "%d%%", a->volume);
        else if (idx == 2) snprintf(val, sizeof(val), "手机设置");
        else if (idx == 3) snprintf(val, sizeof(val), "同步");
        else if (idx == 4) snprintf(val, sizeof(val), "清除");
        int w = font_text_width(val, FONT_12);
        font_draw_text(124 - w, y, val, FONT_12, sel ? 0 : 1, w, 0);
    }
}

static void screen_info(const app_state_t *a)
{
    draw_header("关于");
    font_draw_text(4, 15, "网易云音乐", FONT_16, 1, 120, 0);
    font_draw_text(4, 33, "ESP32-S3 + PCM5102A", FONT_12, 1, 120, 0);
    char line[64];
    snprintf(line, sizeof(line), "IP: %s", wifi_manager_ip());
    font_draw_text(4, 45, line, FONT_12, 1, 120, 0);
    if (a->account_ok) {
        snprintf(line, sizeof(line), "账号: %s", a->account.nickname);
    } else {
        snprintf(line, sizeof(line), "账号: 未登录");
    }
    font_draw_text(4, 57, line, FONT_12, 1, 120, 0);
}

static void screen_portal(const app_state_t *a)
{
    draw_header("配网模式");
    font_draw_text(2, 14, a->portal_ssid, FONT_12, 1, 124, 0);
    char line[64];
    snprintf(line, sizeof(line), "密码 %s", a->portal_pass);
    font_draw_text(2, 28, line, FONT_12, 1, 124, 0);
    font_draw_text(2, 42, "打开 192.168.4.1", FONT_12, 1, 124, 0);
    font_draw_text(2, 55, "手机连热点后配网", FONT_12, 1, 124, 0);
}

/* ------------------------------------------------------------------ */
void ui_draw(const app_state_t *a)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    ssd1306_clear();

    if (a->portal) {
        screen_portal(a);
    } else {
        switch (a->screen) {
            case SCR_HOME: screen_home(a); break;
            case SCR_PLAYLISTS: screen_playlists(a); break;
            case SCR_TRACKS: screen_tracks(a); break;
            case SCR_KEYBOARD: screen_keyboard(a); break;
            case SCR_NOW: screen_now(a, now_ms); break;
            case SCR_SETTINGS: screen_settings(a); break;
            case SCR_INFO: screen_info(a); break;
            case SCR_PORTAL: screen_portal(a); break;
            default: screen_home(a); break;
        }
    }
    if (a->logout_confirm) {
        ssd1306_fill_rect(4, 10, 120, 50, 0);
        ssd1306_draw_rect(4, 10, 120, 50, 1);
        font_draw_text(8, 13, "确认退出登录？", FONT_12, 1, 110, 0);
        font_draw_text(8, 25, "Cookie 永久清除", FONT_12, 1, 110, 0);
        font_draw_text(8, 37, "确认 CENTER", FONT_12, 1, 110, 0);
        font_draw_text(8, 48, "取消 BACK", FONT_12, 1, 110, 0);
    }
    draw_loading(a, now_ms);
    draw_toast(a, now_ms);
    draw_volume(a, now_ms);
    ssd1306_flush();
}

#if UI_PREVIEW
void ui_debug_preview(void)
{
    static ne_playlist_t pls[3] = {
        {.id = 1, .name = "我喜欢的音乐", .track_count = 259, .special = true},
        {.id = 2, .name = "华语流行精选", .track_count = 68},
        {.id = 3, .name = "For Download", .track_count = 4, .subscribed = true},
    };
    static ne_track_t trs[4] = {
        {.id = 1986743401, .name = "夜に駆ける", .artist = "YOASOBI", .duration_ms = 261000},
        {.id = 2, .name = "稻香", .artist = "周杰伦", .duration_ms = 223000},
        {.id = 3, .name = "A Very Long Song Title For Marquee Test", .artist = "Test Artist", .duration_ms = 300000},
        {.id = 4, .name = "晴天", .artist = "周杰伦", .duration_ms = 269000},
    };
    static int64_t liked[2] = {1986743401, 2};
    app_state_t a;
    memset(&a, 0, sizeof(a));
    a.quality = 2;
    a.volume = 60;
    a.playlists = pls;
    a.n_playlists = 3;
    a.tracks = trs;
    a.n_tracks = 4;
    a.track_total = 259;
    a.queue = trs;
    a.n_queue = 4;
    a.q_index = 0;
    a.liked = liked;
    a.n_liked = 2;
    a.account_ok = true;
    snprintf(a.account.nickname, sizeof(a.account.nickname), "Expired_Wolf");
    snprintf(a.portal_ssid, sizeof(a.portal_ssid), "NeteasePlayer-6030");
    snprintf(a.portal_pass, sizeof(a.portal_pass), "netease123");
    a.tick = 6;

    a.screen = SCR_HOME; snprintf(a.tracks_title, sizeof(a.tracks_title), "我喜欢的音乐"); a.dirty = true; ui_draw(&a);
    printf("=== HOME ===\n"); ssd1306_debug_dump();
    a.screen = SCR_PLAYLISTS; ui_draw(&a);
    printf("=== PLAYLISTS ===\n"); ssd1306_debug_dump();
    a.screen = SCR_TRACKS; ui_draw(&a);
    printf("=== TRACKS ===\n"); ssd1306_debug_dump();
    a.screen = SCR_KEYBOARD; snprintf(a.query, sizeof(a.query), "daoxiang"); a.kb_row = 2; a.kb_col = 3; ui_draw(&a);
    printf("=== KEYBOARD ===\n"); ssd1306_debug_dump();
    a.screen = SCR_NOW; ui_draw(&a);
    printf("=== NOW ===\n"); ssd1306_debug_dump();
    a.screen = SCR_SETTINGS; ui_draw(&a);
    printf("=== SETTINGS ===\n"); ssd1306_debug_dump();
    a.screen = SCR_INFO; ui_draw(&a);
    printf("=== INFO ===\n"); ssd1306_debug_dump();
    a.portal = true; ui_draw(&a);
    printf("=== PORTAL ===\n"); ssd1306_debug_dump();
}
#endif

#include "ui.h"
#include "app.h"
#include "board.h"
#include "display.h"
#include "input.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "http_util.h"
#include "audio_player.h"
#include "sd_card.h"
#include "lyrics.h"
#include "download.h"
#include "cover_cache.h"
#include "ime.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "draw/lv_image_decoder_private.h"
#include "misc/cache/instance/lv_image_header_cache.h"
#include "misc/lv_text_private.h"
#include "lvgl.h"
#include "qrcodegen.h"
#include <stdio.h>
#include <string.h>

LV_FONT_DECLARE(lv_font_common_16);
LV_FONT_DECLARE(lv_font_ext_16);
LV_FONT_DECLARE(lv_font_montserrat_16);
LV_FONT_DECLARE(lv_font_montserrat_24);
extern const lv_image_dsc_t music_icon;

static const char *TAG = "ui";

#define C_BG        lv_color_hex(0x151321)
#define C_PANEL     lv_color_hex(0x242035)
#define C_PANEL2    lv_color_hex(0x30283e)
#define C_LINE      lv_color_hex(0x54465f)
#define C_FOCUS     lv_color_hex(0x482b42)
#define C_ACCENT    lv_color_hex(0xff91a5)
#define C_ACCENT2   lv_color_hex(0x86eadb)
#define C_TEXT      lv_color_hex(0xfff5f2)
#define C_MUTED     lv_color_hex(0xc4b8d0)
#define C_WARN      lv_color_hex(0xffcc87)
#define C_DANGER    lv_color_hex(0xff7e89)

#define HEADER_HEIGHT 42
#define BODY_HEIGHT   (LCD_V_RES - HEADER_HEIGHT)
#define FOOTER_Y      (BODY_HEIGHT - 19)
#define IME_PAGE_SIZE 4
#define IME_MAX_CANDIDATES 24

static lv_obj_t *s_scr;
static lv_obj_t *s_header;
static lv_obj_t *s_body;
static lv_obj_t *s_title;
static lv_obj_t *s_wifi;
static lv_obj_t *s_clock;
static lv_obj_t *s_toast;
static lv_obj_t *s_toast_text;
static lv_obj_t *s_loading;
static lv_obj_t *s_loading_text;
static lv_obj_t *s_dl;
static lv_obj_t *s_dl_text;
static lv_obj_t *s_dl_bar;
static lv_obj_t *s_logout;
static lv_obj_t *s_logout_options[2];
static lv_obj_t *s_logout_tint;
static int s_logout_focus;
static int s_logout_progress;
static lv_obj_t *s_otg;
static int s_otg_view;
static lv_obj_t *s_vol;
static lv_obj_t *s_vol_bar;
static lv_obj_t *s_vol_label;
static lv_obj_t *s_color_layer;
static screen_t s_last_screen = (screen_t)-1;
static bool s_kb_open;
static bool s_high_rate_refresh;
static lv_font_t s_common_font;

static lv_obj_t *s_web_qr;
static lv_obj_t *s_web_status;
static lv_obj_t *s_web_timer;
static lv_image_dsc_t s_web_qr_image;
static uint16_t *s_web_qr_pixels;
static char s_web_qr_key[NE_QR_KEY_SIZE];

/* Now-playing widgets and their RGB565 artwork. */
static lv_obj_t *s_now_title;
static lv_obj_t *s_now_artist;
static lv_obj_t *s_now_quality;
static lv_obj_t *s_now_state;
static lv_obj_t *s_now_lyric;
static lv_timer_t *s_now_lyric_timer;
static uint32_t s_now_lyric_request;
static bool s_now_lyric_timed;
static bool s_now_lyric_follow;
static lv_obj_t *s_now_transport;
static lv_obj_t *s_now_bar;
static lv_obj_t *s_now_pos;
static lv_obj_t *s_now_dur;
static lv_image_dsc_t s_now_bg_dsc;
static lv_image_dsc_t s_now_art_dsc;
static uint16_t *s_now_cover_pixels;
static lv_color_t s_now_accent;
static int s_now_play_state;
static char s_now_key[1024];

static lv_obj_t *s_ime_root;
static lv_obj_t *s_ime_cand_btn[IME_PAGE_SIZE];
static lv_obj_t *s_ime_key_btn[4][10];

static const lv_font_t *cjk_font(void)
{
    return &s_common_font;
}

static void set_font(lv_obj_t *o)
{
    lv_obj_set_style_text_font(o, cjk_font(), 0);
}

static void style_panel(lv_obj_t *o, lv_color_t color, int radius)
{
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static void style_label(lv_obj_t *o, lv_color_t color)
{
    set_font(o);
    lv_obj_set_style_text_color(o, color, 0);
    lv_obj_set_style_text_letter_space(o, 0, 0);
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, lv_color_t color,
                            int x, int y, int w)
{
    lv_obj_t *l = lv_label_create(parent);
    style_label(l, color);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_pos(l, x, y);
    if (w > 0) {
        lv_obj_set_width(l, w);
        lv_obj_set_height(l, lv_font_get_line_height(cjk_font()));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }
    return l;
}

static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

static lv_obj_t *make_panel(lv_obj_t *parent, lv_color_t color, int radius,
                            int x, int y, int w, int h)
{
    lv_obj_t *panel = lv_obj_create(parent);
    style_panel(panel, color, radius);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_pos(panel, x, y);
    return panel;
}

static lv_obj_t *make_ascii(lv_obj_t *parent, const char *text, lv_color_t color,
                            const lv_font_t *font, int x, int y, int w)
{
    lv_obj_t *label = make_label(parent, text, color, x, y, w);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_height(label, lv_font_get_line_height(font));
    return label;
}

/* Long list text is truncated with "..." while unselected.  Once the cursor
 * rests on the row, LVGL scrolls the full text through the label. */
static void label_follow(lv_obj_t *l, bool selected)
{
    if (!l) return;
    lv_label_set_long_mode(l, selected ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                       : LV_LABEL_LONG_DOT);
}

static void make_header(void)
{
    s_header = make_panel(s_scr, C_BG, 0, 0, 0, LCD_H_RES, HEADER_HEIGHT);
    lv_obj_t *overline = make_ascii(s_header, "NETEASE / PLAYER", C_ACCENT, &lv_font_montserrat_10,
                                    10, 4, 160);
    lv_obj_set_style_text_letter_space(overline, 1, 0);
    /* The widest HH:MM needs 48 px in Montserrat 16. Keep that space clear
     * and let the right-aligned clock size itself to the full timestamp. */
    s_title = make_label(s_header, "", C_TEXT, 10, 18, 147);
    s_wifi = make_ascii(s_header, LV_SYMBOL_WIFI, C_MUTED, &lv_font_montserrat_12, 161, 20, 15);
    s_clock = make_ascii(s_header, "--:--", C_MUTED, &lv_font_montserrat_16, 0, 0, 0);
    lv_obj_align(s_clock, LV_ALIGN_TOP_RIGHT, -10, 17);
    make_panel(s_header, C_LINE, 0, 10, HEADER_HEIGHT - 1, 220, 1);
}

static void clear_body(void)
{
    if (s_now_lyric_timer) {
        lv_timer_delete(s_now_lyric_timer);
        s_now_lyric_timer = NULL;
    }
    if (s_body) {
        lv_obj_delete(s_body);
        s_body = NULL;
    }
    s_web_qr = NULL;
    s_web_status = NULL;
    s_web_timer = NULL;
    s_web_qr_key[0] = '\0';
    if (s_web_qr_pixels) {
        lv_image_cache_drop(&s_web_qr_image);
        heap_caps_free(s_web_qr_pixels);
        s_web_qr_pixels = NULL;
    }
    s_now_title = NULL;
    s_now_artist = NULL;
    s_now_quality = NULL;
    s_now_state = NULL;
    s_now_lyric = NULL;
    s_now_lyric_timed = false;
    s_now_lyric_follow = false;
    s_now_transport = NULL;
    s_now_bar = NULL;
    s_now_pos = NULL;
    s_now_dur = NULL;
    s_now_key[0] = 0;
    s_now_play_state = -1;
    if (s_now_cover_pixels) {
        lv_image_cache_drop(&s_now_bg_dsc);
        lv_image_cache_drop(&s_now_art_dsc);
        heap_caps_free(s_now_cover_pixels);
        s_now_cover_pixels = NULL;
    }
    memset(&s_now_bg_dsc, 0, sizeof(s_now_bg_dsc));
    memset(&s_now_art_dsc, 0, sizeof(s_now_art_dsc));
    if (s_ime_root) {
        lv_obj_delete(s_ime_root);
        s_ime_root = NULL;
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 10; c++) s_ime_key_btn[r][c] = NULL;
    for (int i = 0; i < IME_PAGE_SIZE; i++) s_ime_cand_btn[i] = NULL;
    s_kb_open = false;
}

static void outline(lv_obj_t *obj, lv_color_t color)
{
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, color, 0);
    lv_obj_set_style_border_post(obj, true, 0);
}

static void make_row(int row_index, const char *icon, const char *title, const char *value,
                     int value_width, bool selected, lv_color_t accent)
{
    const int w = 220;
    lv_obj_t *row = make_panel(s_body, selected ? C_FOCUS : C_PANEL, 7,
                               10, 4 + row_index * 29, w, 26);
    if (selected) outline(row, accent);
    make_ascii(row, icon, selected ? accent : C_MUTED, &lv_font_montserrat_12, 8, 6, 27);
    lv_obj_t *name = make_label(row, title, C_TEXT, 38, 4, w - 53 - value_width);
    label_follow(name, selected);
    if (value_width > 0) {
        lv_obj_t *label = make_label(row, value, selected ? accent : C_MUTED,
                                     w - 7 - value_width, 4, value_width);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    }
}

static void list_footer(int selected, int count, int total)
{
    make_label(s_body, "BACK 返回", C_MUTED, 10, FOOTER_Y, 100);
    char page[48];
    if (total > count) snprintf(page, sizeof(page), "%d / %d  (共 %d)", selected + 1, count, total);
    else if (count > 0) snprintf(page, sizeof(page), "%d / %d", selected + 1, count);
    else snprintf(page, sizeof(page), "0 / 0");
    lv_obj_t *label = make_label(s_body, page, C_MUTED, 106, FOOTER_Y, 124);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
}

static void empty_view(const char *icon, const char *title, const char *detail)
{
    lv_obj_t *card = make_panel(s_body, C_PANEL, 13, 10, 20, 220, 132);
    make_ascii(card, icon, C_ACCENT2, &lv_font_montserrat_24, 16, 16, 28);
    make_label(card, title, C_TEXT, 16, 54, 188);
    make_label(card, detail, C_MUTED, 16, 85, 188);
}

static void render_home(const app_state_t *a)
{
    static const struct { const char *title, *icon, *tag; } tiles[] = {
        {"我喜欢", LV_SYMBOL_OK, "LIKED"}, {"我的歌单", LV_SYMBOL_LIST, "LISTS"},
        {"每日推荐", LV_SYMBOL_REFRESH, "DAILY"}, {"搜索音乐", LV_SYMBOL_KEYBOARD, "FIND"},
        {"本地音乐", LV_SYMBOL_SD_CARD, "SD"}, {"正在播放", LV_SYMBOL_PLAY, "NOW"},
    };
    bool online = wifi_manager_connected();
    player_state_t state = player_get_state();
    for (int i = 0; i < HOME_SETTINGS; i++) {
        bool selected = a->home_sel == i;
        lv_color_t accent = i >= HOME_LOCAL ? C_ACCENT2 : C_ACCENT;
        lv_color_t icon_color = !online && i < HOME_LOCAL ? C_MUTED : accent;
        lv_obj_t *tile = make_panel(s_body, selected ? C_FOCUS : C_PANEL, 9,
                                    10 + (i % 2) * 114, 4 + (i / 2) * 48, 106, 44);
        if (selected) outline(tile, accent);
        const char *icon = tiles[i].icon;
        char tag[18];
        snprintf(tag, sizeof(tag), "%s", tiles[i].tag);
        if (i == HOME_LIKED && a->n_liked > 0) snprintf(tag, sizeof(tag), "%d", a->n_liked);
        if (i == HOME_PLAYLISTS && a->n_playlists > 0) snprintf(tag, sizeof(tag), "%d", a->n_playlists);
        if (i == HOME_NOW && state == PLAYER_PLAYING) snprintf(tag, sizeof(tag), "PLAYING");
        if (i == HOME_NOW && state == PLAYER_PAUSED) {
            icon = LV_SYMBOL_PAUSE;
            snprintf(tag, sizeof(tag), "PAUSED");
        }
        make_ascii(tile, icon, icon_color, &lv_font_montserrat_16, 8, 4, 22);
        lv_obj_t *caption = make_ascii(tile, tag, C_MUTED, &lv_font_montserrat_10, 30, 8, 68);
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_RIGHT, 0);
        make_label(tile, tiles[i].title, C_TEXT, 8, 22, 90);
    }

    bool selected = a->home_sel == HOME_SETTINGS;
    lv_obj_t *settings = make_panel(s_body, selected ? C_FOCUS : C_PANEL, 8, 10, 150, 220, 26);
    if (selected) outline(settings, C_ACCENT);
    make_ascii(settings, LV_SYMBOL_SETTINGS, C_ACCENT, &lv_font_montserrat_16, 8, 4, 21);
    make_label(settings, "设备设置", C_TEXT, 38, 4, 95);
    make_ascii(settings, LV_SYMBOL_RIGHT, C_MUTED, &lv_font_montserrat_12, 198, 7, 15);

    const char *status = "已连接";
    if (!online) status = "离线";
    else if (!a->account_ok && !config_has_cookie()) status = "未登录";
    make_label(s_body, status, online ? C_ACCENT2 : C_WARN, 10, FOOTER_Y, 80);
    lv_obj_t *hint = make_label(s_body, "中键确认", C_MUTED, 119, FOOTER_Y, 111);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_RIGHT, 0);
}

static void render_playlists(const app_state_t *a)
{
    int first = a->pl_top;
    for (int i = first; i < a->n_playlists && i - first < LIST_VISIBLE; i++) {
        const ne_playlist_t *p = &a->playlists[i];
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d", p->track_count);
        make_row(i - first, p->special ? LV_SYMBOL_OK : LV_SYMBOL_LIST,
                 p->name, cnt, 43, a->pl_sel == i, p->special ? C_ACCENT : C_ACCENT2);
    }
    if (a->n_playlists == 0) empty_view(LV_SYMBOL_LIST, "暂无歌单", "同步账号后重试");
    list_footer(a->pl_sel, a->n_playlists, a->n_playlists);
}

static void render_tracks(const app_state_t *a)
{
    int first = a->tr_top;
    for (int i = first; i < a->n_tracks && i - first < LIST_VISIBLE; i++) {
        const ne_track_t *t = &a->tracks[i];
        char idx[16], dur[16];
        snprintf(idx, sizeof(idx), "%02d", i + 1);
        unsigned sec = t->duration_ms / 1000;
        snprintf(dur, sizeof(dur), "%u:%02u", sec / 60, sec % 60);

        make_row(i - first, idx, t->name, dur, 45, a->tr_sel == i, C_ACCENT);
    }
    if (a->n_tracks == 0) empty_view(LV_SYMBOL_AUDIO, "暂无歌曲", "试试其他搜索词");
    list_footer(a->tr_sel, a->n_tracks, a->track_total);
}

static void render_portal(const app_state_t *a)
{
    lv_obj_t *card = make_panel(s_body, C_PANEL, 12, 10, 7, 220, 140);
    make_label(card, "先连接播放器热点", C_MUTED, 12, 10, 196);
    make_ascii(card, a->portal_ssid, C_TEXT, &lv_font_montserrat_16, 12, 33, 196);
    make_label(card, "热点密码", C_MUTED, 12, 57, 196);
    make_ascii(card, a->portal_pass, C_ACCENT2, &lv_font_montserrat_24, 12, 78, 196);
    make_ascii(card, "http://192.168.4.1", C_TEXT, &lv_font_montserrat_16, 12, 111, 196);
    make_label(s_body, "用浏览器打开上方网址", C_MUTED, 10, 154, 220);
    make_label(s_body, "BACK 关闭热点", C_WARN, 10, FOOTER_Y, 220);
}

#define WEB_QR_EDGE 140

static bool draw_web_qr(const char *key)
{
    char url[sizeof("https://music.163.com/login?codekey=") + 3 * NE_QR_KEY_SIZE] =
        "https://music.163.com/login?codekey=";
    size_t prefix = strlen(url);
    http_url_encode(key, url + prefix, sizeof(url) - prefix);
    const int version_max = 20;
    const size_t work_size = qrcodegen_BUFFER_LEN_FOR_VERSION(version_max);
    uint8_t *work = heap_caps_malloc(2 * work_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!work) return false;
    uint8_t *qr = work + work_size;
    if (!qrcodegen_encodeText(url, work, qr, qrcodegen_Ecc_MEDIUM,
                              qrcodegen_VERSION_MIN, version_max, qrcodegen_Mask_AUTO, true)) {
        heap_caps_free(work);
        return false;
    }
    size_t bytes = WEB_QR_EDGE * WEB_QR_EDGE * sizeof(*s_web_qr_pixels);
    if (!s_web_qr_pixels) s_web_qr_pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_web_qr_pixels) {
        heap_caps_free(work);
        return false;
    }
    lv_image_cache_drop(&s_web_qr_image);
    memset(s_web_qr_pixels, 0xff, bytes);
    int size = qrcodegen_getSize(qr);
    /* Keep four white modules on each side and draw at an integer scale. */
    int scale = WEB_QR_EDGE / (size + 8);
    int margin = (WEB_QR_EDGE - size * scale) / 2;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (!qrcodegen_getModule(qr, x, y)) continue;
            for (int row = 0; row < scale; row++) {
                uint16_t *pixel = s_web_qr_pixels + (margin + y * scale + row) * WEB_QR_EDGE
                                  + margin + x * scale;
                memset(pixel, 0, scale * sizeof(*pixel));
            }
        }
    }
    heap_caps_free(work);
    s_web_qr_image = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = WEB_QR_EDGE, .h = WEB_QR_EDGE, .stride = WEB_QR_EDGE * 2},
        .data_size = bytes,
        .data = (const uint8_t *)s_web_qr_pixels,
    };
    lv_image_set_src(s_web_qr, &s_web_qr_image);
    return true;
}

static void update_web(const app_state_t *a)
{
    if (strcmp(a->web_qr_key, s_web_qr_key) != 0) {
        snprintf(s_web_qr_key, sizeof(s_web_qr_key), "%s", a->web_qr_key);
        if (s_web_qr_key[0] && draw_web_qr(s_web_qr_key)) lv_obj_remove_flag(s_web_qr, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_web_qr, LV_OBJ_FLAG_HIDDEN);
    }
    const char *status;
    switch (a->web_qr_status) {
        case NE_QR_CREATING: status = "正在生成\n二维码"; break;
        case NE_QR_WAITING: status = "网易云\nApp 扫码"; break;
        case NE_QR_SCANNED: status = "已扫码\n请在手机\n确认"; break;
        case NE_QR_EXPIRED: status = "二维码\n已过期"; break;
        case NE_QR_CONFIRMED: status = a->account_ok ? "账号\n已同步" : "正在\n同步账号"; break;
        default: status = "取码失败"; break;
    }
    if (s_web_qr_key[0] && lv_obj_has_flag(s_web_qr, LV_OBJ_FLAG_HIDDEN)) status = "二维码\n显示失败";
    set_text(s_web_status, status);
    int remaining = (int)((a->web_until_ms - esp_timer_get_time() / 1000 + 999) / 1000);
    if (remaining < 0) remaining = 0;
    char time[16];
    snprintf(time, sizeof(time), "%d:%02d", remaining / 60, remaining % 60);
    set_text(s_web_timer, time);
}

static void render_web(const app_state_t *a)
{
    make_panel(s_body, C_PANEL, 8, 10, 3, WEB_QR_EDGE, WEB_QR_EDGE);
    s_web_qr = lv_image_create(s_body);
    lv_obj_set_pos(s_web_qr, 10, 3);
    lv_obj_add_flag(s_web_qr, LV_OBJ_FLAG_HIDDEN);
    s_web_status = make_label(s_body, "", C_TEXT, 154, 13, 0);
    lv_obj_set_width(s_web_status, 80);
    lv_obj_set_style_text_align(s_web_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *hint = make_label(s_body, "中键刷新\nBACK 退出", C_MUTED, 154, 77, 0);
    lv_obj_set_width(hint, 80);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    s_web_timer = make_ascii(s_body, "", C_ACCENT, &lv_font_montserrat_14, 154, 125, 80);
    lv_obj_set_style_text_align(s_web_timer, LV_TEXT_ALIGN_CENTER, 0);
    char url[32], credentials[sizeof("player / ") + WEB_CODE_SIZE];
    snprintf(url, sizeof(url), "http://%s/login", wifi_manager_ip());
    snprintf(credentials, sizeof(credentials), "player / %s", a->web_code);
    make_ascii(s_body, url, C_TEXT, &lv_font_montserrat_14, 10, 151, 220);
    make_ascii(s_body, credentials, C_ACCENT2, &lv_font_montserrat_16, 10, 172, 220);
    update_web(a);
}

static void render_info(const app_state_t *a)
{
    lv_obj_t *card = make_panel(s_body, C_PANEL, 10, 10, 5, 220, 160);
    make_ascii(card, "ESP32-S3 / PCM5102A", C_ACCENT2, &lv_font_montserrat_16, 10, 12, 200);
    make_ascii(card, "ST7789 / 240 x 240 / LVGL 9.3", C_MUTED, &lv_font_montserrat_12, 10, 37, 200);
    char line[100];
    snprintf(line, sizeof(line), "固件: v%s", PLAYER_VERSION);
    make_label(card, line, C_TEXT, 10, 58, 200);
    snprintf(line, sizeof(line), "Wi-Fi: %s", wifi_manager_connected() ? wifi_manager_ip() : "离线");
    make_label(card, line, C_TEXT, 10, 81, 200);
    snprintf(line, sizeof(line), "SD 卡: %s", sd_card_is_mounted() ? "已挂载" : "未挂载");
    make_label(card, line, C_TEXT, 10, 104, 200);
    snprintf(line, sizeof(line), "账号: %s", a->account_ok ? a->account.nickname : "未登录");
    make_label(card, line, C_MUTED, 10, 127, 200);
    make_label(s_body, "BACK 返回", C_MUTED, 10, FOOTER_Y, 200);
}

static void render_settings(const app_state_t *a)
{
    static const char *const names[SET_COUNT] = {
        "最高音质", "音量", "屏幕亮度", "Wi-Fi 配网", "扫码登录",
        "同步账号", "下载当前歌曲", "退出登录", "系统信息",
    };
    static const char *const icons[SET_COUNT] = {
        LV_SYMBOL_AUDIO, LV_SYMBOL_VOLUME_MID, LV_SYMBOL_EYE_OPEN, LV_SYMBOL_WIFI, LV_SYMBOL_GPS,
        LV_SYMBOL_REFRESH, LV_SYMBOL_DOWNLOAD, LV_SYMBOL_POWER, LV_SYMBOL_SETTINGS,
    };
    int first = a->set_top;
    for (int i = first; i < SET_COUNT && i - first < LIST_VISIBLE; i++) {
        char value[72] = "";
        switch (i) {
            case SET_QUALITY: snprintf(value, sizeof(value), "%s", config_quality_name(a->quality)); break;
            case SET_VOLUME: snprintf(value, sizeof(value), "%d%%", a->volume); break;
            case SET_BRIGHTNESS: snprintf(value, sizeof(value), "%d%%", a->brightness); break;
            case SET_WIFI: snprintf(value, sizeof(value), "%s", wifi_manager_connected() ? "已连接" : "离线"); break;
            case SET_WEB: snprintf(value, sizeof(value), "局域网"); break;
            case SET_ACCOUNT: snprintf(value, sizeof(value), "%s", a->account_ok ? a->account.nickname : "未同步"); break;
            case SET_INFO: snprintf(value, sizeof(value), "v%s", PLAYER_VERSION); break;
        }
        make_row(i - first, icons[i], names[i], value, value[0] ? 72 : 0,
                 a->set_sel == i, i == SET_LOGOUT ? C_DANGER : C_ACCENT);
    }
    list_footer(a->set_sel, SET_COUNT, SET_COUNT);
}

static void render_local(const app_state_t *a)
{
    int first = a->local_top;
    for (int i = first; i < a->n_local && i - first < LIST_VISIBLE; i++) {
        char idx[16];
        snprintf(idx, sizeof(idx), "%02d", i + 1);
        make_row(i - first, idx, a->local_files[i].name, NULL, 0, a->local_sel == i, C_ACCENT2);
    }
    if (a->n_local == 0) empty_view(LV_SYMBOL_SD_CARD, "SD 卡中暂无歌曲", "支持 MP3 / FLAC");
    list_footer(a->local_sel, a->n_local, a->n_local);
}

/* ------------------------------------------------------------------ */
/* Now playing: static cover backdrop, lyrics and transport            */
/* ------------------------------------------------------------------ */
#define NOW_BG_SIZE   LCD_H_RES
#define NOW_BG_SMALL  20
#define NOW_ART_SIZE  84
#define NOW_BG_PIXELS (NOW_BG_SIZE * NOW_BG_SIZE)
#define NOW_COVER_BYTES ((NOW_BG_PIXELS + NOW_ART_SIZE * NOW_ART_SIZE) * sizeof(uint16_t))
#define NOW_LYRIC_WIDTH 198
#define NOW_LYRIC_HEIGHT 65
#define NOW_LYRIC_PAD_Y 2
#define NOW_LYRIC_REFRESH_MS 20
static uint8_t s_bg_small[NOW_BG_SMALL * NOW_BG_SMALL * 3];
static uint8_t s_bg_tmp[NOW_BG_SMALL * NOW_BG_SMALL * 3];
static char s_now_new_key[1024];

static void now_make_key(const app_state_t *a, char *buf, size_t cap)
{
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];
    snprintf(buf, cap, "%d:%d:%d:%lld|%s|%s|%s|%u",
             a->local_mode ? 1 : 0, a->local_index, a->q_index,
             t ? (long long)t->id : 0LL,
             t ? t->name : "", t ? t->artist : "",
              t ? t->album : "", cover_cache_generation());
}

static void rgb565_row_to_rgb888(const uint8_t *src, uint8_t *dst, int w)
{
    const uint16_t *s = (const uint16_t *)src;
    for (int x = 0; x < w; x++) {
        uint16_t v = s[x];
        dst[x * 3] = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
        dst[x * 3 + 1] = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
        dst[x * 3 + 2] = (uint8_t)((v & 0x1F) * 255 / 31);
    }
}

static bool decode_png_rgb(const uint8_t *data, size_t len, uint8_t **out, int *out_w, int *out_h)
{
    if (len < 24 || data[16] || data[17] || data[20] || data[21]) return false;

    lv_image_dsc_t image = {
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW},
        .data = data, .data_size = len,
    };
    lv_image_header_t header;
    if (lv_image_decoder_get_info(&image, &header) != LV_RESULT_OK ||
        !header.w || !header.h || header.w > 1024 || header.h > 1024 ||
        (uint32_t)header.w * header.h > 1024u * 768u) {
        lv_image_header_cache_drop(&image);
        return false;
    }
    lv_image_decoder_dsc_t dsc;
    lv_image_decoder_args_t args = {.no_cache = true};
    lv_result_t err = lv_image_decoder_open(&dsc, &image, &args);
    lv_image_header_cache_drop(&image);
    if (err != LV_RESULT_OK) return false;
    int w = header.w;
    int h = header.h;
    if (!dsc.decoded || !dsc.decoded->data ||
        dsc.decoded->header.w != w || dsc.decoded->header.h != h) {
        lv_image_decoder_close(&dsc);
        return false;
    }
    uint8_t *rgb = heap_caps_malloc((size_t)w * h * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rgb) {
        lv_image_decoder_close(&dsc);
        return false;
    }

    bool ok = false;
    const lv_draw_buf_t *decoded = dsc.decoded;
    size_t pixel_size = lv_color_format_get_size(decoded->header.cf);
    if (decoded->header.stride >= (size_t)w * pixel_size) {
        for (int y = 0; y < h; y++) {
            const uint8_t *src = decoded->data + (size_t)y * decoded->header.stride;
            uint8_t *dst = rgb + (size_t)y * w * 3;
            if (decoded->header.cf == LV_COLOR_FORMAT_RGB565) {
                rgb565_row_to_rgb888(src, dst, w);
            } else if (decoded->header.cf == LV_COLOR_FORMAT_RGB888 ||
                       decoded->header.cf == LV_COLOR_FORMAT_ARGB8888 ||
                       decoded->header.cf == LV_COLOR_FORMAT_XRGB8888) {
                for (int x = 0; x < w; x++, src += pixel_size, dst += 3) {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                }
            } else {
                break;
            }
            ok = true;
        }
    }
    ESP_LOGI(TAG, "cover decode %dx%d cf=%d ok=%d", w, h,
             dsc.decoded ? (int)dsc.decoded->header.cf : -1, ok ? 1 : 0);
    lv_image_decoder_close(&dsc);
    if (!ok) {
        heap_caps_free(rgb);
        return false;
    }
    *out = rgb;
    *out_w = w;
    *out_h = h;
    return true;
}

static uint8_t clamp_u8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void blur_small(uint8_t *img, uint8_t *tmp)
{
    const int w = NOW_BG_SMALL, h = NOW_BG_SMALL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int xm = x > 0 ? x - 1 : x;
            int xp = x + 1 < w ? x + 1 : x;
            for (int c = 0; c < 3; c++) {
                int v = img[(y * w + xm) * 3 + c] +
                        2 * img[(y * w + x) * 3 + c] +
                        img[(y * w + xp) * 3 + c];
                tmp[(y * w + x) * 3 + c] = (uint8_t)((v + 2) >> 2);
            }
        }
    }
    for (int y = 0; y < h; y++) {
        int ym = y > 0 ? y - 1 : y;
        int yp = y + 1 < h ? y + 1 : y;
        for (int x = 0; x < w; x++) {
            for (int c = 0; c < 3; c++) {
                int v = tmp[(ym * w + x) * 3 + c] +
                        2 * tmp[(y * w + x) * 3 + c] +
                        tmp[(yp * w + x) * 3 + c];
                img[(y * w + x) * 3 + c] = (uint8_t)((v + 2) >> 2);
            }
        }
    }
}

static void render_cover_thumbnail(const uint8_t *rgb, int w, int h, uint16_t *art)
{
    /* Center-crop and area-average to preserve the cover's aspect ratio. */
    int side = w < h ? w : h;
    int ox = (w - side) / 2;
    int oy = (h - side) / 2;
    for (int y = 0; y < NOW_ART_SIZE; y++) {
        int sy0 = oy + y * side / NOW_ART_SIZE;
        int sy1 = LV_MAX(sy0 + 1, oy + (y + 1) * side / NOW_ART_SIZE);
        for (int x = 0; x < NOW_ART_SIZE; x++) {
            int sx0 = ox + x * side / NOW_ART_SIZE;
            int sx1 = LV_MAX(sx0 + 1, ox + (x + 1) * side / NOW_ART_SIZE);
            uint32_t sr = 0, sg = 0, sb = 0;
            for (int yy = sy0; yy < sy1; yy++) {
                const uint8_t *row = rgb + (size_t)yy * w * 3;
                for (int xx = sx0; xx < sx1; xx++) {
                    sr += row[xx * 3];
                    sg += row[xx * 3 + 1];
                    sb += row[xx * 3 + 2];
                }
            }
            int n = (sy1 - sy0) * (sx1 - sx0);
            art[(size_t)y * NOW_ART_SIZE + x] = lv_color_to_u16(lv_color_make(sr / n, sg / n, sb / n));
        }
    }
}

/* Called by the metadata worker. Prepare both images before the UI needs them. */
bool ui_prepare_cover(cover_image_t *cover, http_cancel_cb_t cancel, void *cancel_user)
{
    if (!cover->data || (cancel && cancel(cancel_user))) return false;
    uint8_t *png_rgb = NULL;
    const uint8_t *rgb = cover->data;
    int w = cover->width, h = cover->height;
    if (!w) {
        if (!display_lvgl_lock(100)) return false;
        bool decoded = decode_png_rgb(cover->data, cover->len, &png_rgb, &w, &h);
        display_lvgl_unlock();
        if (!decoded) return false;
        rgb = png_rgb;
    }
    uint16_t *out = heap_caps_malloc(NOW_COVER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        heap_caps_free(png_rgb);
        return false;
    }

    uint8_t *small = s_bg_small;
    int best_score = -1;
    int br = 54, bg = 211, bb = 153;
    for (int by = 0; by < NOW_BG_SMALL; by++) {
        int y0 = by * h / NOW_BG_SMALL;
        int y1 = (by + 1) * h / NOW_BG_SMALL;
        if (y1 <= y0) y1 = y0 + 1;
        for (int bx = 0; bx < NOW_BG_SMALL; bx++) {
            int x0 = bx * w / NOW_BG_SMALL;
            int x1 = (bx + 1) * w / NOW_BG_SMALL;
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t sr = 0, sg = 0, sb = 0;
            uint32_t n = 0;
            for (int y = y0; y < y1; y++) {
                const uint8_t *row = rgb + (size_t)y * w * 3;
                for (int x = x0; x < x1; x++) {
                    sr += row[x * 3];
                    sg += row[x * 3 + 1];
                    sb += row[x * 3 + 2];
                    n++;
                }
            }
            if (!n) n = 1;
            int r = (int)(sr / n), g = (int)(sg / n), b = (int)(sb / n);
            uint8_t *p = &small[(by * NOW_BG_SMALL + bx) * 3];
            p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b;
            int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            int score = (mx - mn) * 3 + mx;
            if (score > best_score && mx > 60) {
                best_score = score;
                br = r; bg = g; bb = b;
            }
        }
    }
    render_cover_thumbnail(rgb, w, h, out + NOW_BG_PIXELS);
    heap_caps_free(png_rgb);

    blur_small(small, s_bg_tmp);
    blur_small(small, s_bg_tmp);

    int mx = br > bg ? (br > bb ? br : bb) : (bg > bb ? bg : bb);
    if (mx < 90 && mx > 0) {
        br = br * 150 / mx; bg = bg * 150 / mx; bb = bb * 150 / mx;
    } else if (mx > 220) {
        br = br * 210 / mx; bg = bg * 210 / mx; bb = bb * 210 / mx;
    }
    br = clamp_u8(br); bg = clamp_u8(bg); bb = clamp_u8(bb);

    for (int y = 0; y < NOW_BG_SIZE; y++) {
        if (y % 16 == 0 && cancel && cancel(cancel_user)) {
            heap_caps_free(out);
            return false;
        }
        int sy = y * (NOW_BG_SMALL - 1) / (NOW_BG_SIZE - 1);
        int sy2 = sy + 1 < NOW_BG_SMALL ? sy + 1 : sy;
        int fy = (y * (NOW_BG_SMALL - 1) * 256 / (NOW_BG_SIZE - 1)) & 255;
        for (int x = 0; x < NOW_BG_SIZE; x++) {
            int sx = x * (NOW_BG_SMALL - 1) / (NOW_BG_SIZE - 1);
            int sx2 = sx + 1 < NOW_BG_SMALL ? sx + 1 : sx;
            int fx = (x * (NOW_BG_SMALL - 1) * 256 / (NOW_BG_SIZE - 1)) & 255;
            const uint8_t *p00 = &small[(sy * NOW_BG_SMALL + sx) * 3];
            const uint8_t *p10 = &small[(sy * NOW_BG_SMALL + sx2) * 3];
            const uint8_t *p01 = &small[(sy2 * NOW_BG_SMALL + sx) * 3];
            const uint8_t *p11 = &small[(sy2 * NOW_BG_SMALL + sx2) * 3];
            int r = ((p00[0] * (256 - fx) + p10[0] * fx) * (256 - fy) +
                     (p01[0] * (256 - fx) + p11[0] * fx) * fy) >> 16;
            int g = ((p00[1] * (256 - fx) + p10[1] * fx) * (256 - fy) +
                     (p01[1] * (256 - fx) + p11[1] * fx) * fy) >> 16;
            int b = ((p00[2] * (256 - fx) + p10[2] * fx) * (256 - fy) +
                     (p01[2] * (256 - fx) + p11[2] * fx) * fy) >> 16;
            /* keep the backdrop dark enough for white lyrics */
            r = r * 46 / 100 + 6;
            g = g * 46 / 100 + 8;
            b = b * 46 / 100 + 12;
            out[(size_t)y * NOW_BG_SIZE + x] =
                lv_color_to_u16(lv_color_make(clamp_u8(r), clamp_u8(g), clamp_u8(b)));
        }
    }

    heap_caps_free(cover->data);
    *cover = (cover_image_t){
        .data = (uint8_t *)out, .len = NOW_COVER_BYTES, .prepared = true,
        .accent = ((uint32_t)br << 16) | ((uint32_t)bg << 8) | (uint32_t)bb,
    };
    ESP_LOGI(TAG, "cover backdrop %dx%d accent #%02x%02x%02x", w, h,
             br, bg, bb);
    return true;
}

static lv_image_dsc_t cover_sprite(const uint16_t *pixels, uint32_t size)
{
    return (lv_image_dsc_t){
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
            .w = size, .h = size, .stride = size * sizeof(*pixels),
        },
        .data_size = size * size * sizeof(*pixels), .data = (const uint8_t *)pixels,
    };
}

static bool attach_now_cover(const cover_image_t *cover)
{
    if (!cover || !cover->prepared || cover->len != NOW_COVER_BYTES) return false;
    /* LVGL owns this copy until the view closes, independently of cache swaps. */
    s_now_cover_pixels = heap_caps_malloc(cover->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_now_cover_pixels) return false;
    memcpy(s_now_cover_pixels, cover->data, cover->len);
    s_now_bg_dsc = cover_sprite(s_now_cover_pixels, NOW_BG_SIZE);
    s_now_art_dsc = cover_sprite(s_now_cover_pixels + NOW_BG_PIXELS, NOW_ART_SIZE);
    s_now_accent = lv_color_mix(lv_color_hex(cover->accent), C_ACCENT2, 128);
    return true;
}

/* The now-playing badge always shows the actual stream format, e.g.
 * 44.1kHz/16bit or 96kHz/24bit, instead of the requested quality name. */
static void format_play_quality(char *buf, size_t cap)
{
    uint32_t rate = player_get_sample_rate();
    int bits = player_get_bits_per_sample();
    if (rate >= 1000 && bits > 0) {
        uint32_t khz10 = (rate + 50) / 100;
        if (khz10 % 10 == 0) {
            snprintf(buf, cap, "%ukHz/%dbit", (unsigned)(khz10 / 10), bits);
        } else {
            snprintf(buf, cap, "%u.%ukHz/%dbit", (unsigned)(khz10 / 10),
                     (unsigned)(khz10 % 10), bits);
        }
    } else {
        snprintf(buf, cap, "--kHz/--bit");
    }
}

static bool now_update_lyric(const char *text, lyric_highlight_t word)
{
    const lv_font_t *font = lv_obj_get_style_text_font(s_now_lyric, LV_PART_MAIN);
    int32_t line_height = lv_font_get_line_height(font);
    bool text_changed = word.timed != s_now_lyric_timed || strcmp(lv_label_get_text(s_now_lyric), text) != 0;
    if (text_changed) {
        s_now_lyric_timed = word.timed;
        int32_t letter_space = lv_obj_get_style_text_letter_space(s_now_lyric, LV_PART_MAIN);
        int32_t line_space = lv_obj_get_style_text_line_space(s_now_lyric, LV_PART_MAIN);
        lv_point_t wrapped;
        lv_text_get_size(&wrapped, text, font, letter_space, line_space,
                         NOW_LYRIC_WIDTH, LV_TEXT_FLAG_NONE);

        int32_t available = NOW_LYRIC_HEIGHT - 2 * NOW_LYRIC_PAD_Y;
        s_now_lyric_follow = word.timed && wrapped.y > available;
        bool marquee = !s_now_lyric_follow && (wrapped.x > NOW_LYRIC_WIDTH || wrapped.y > available);
        lv_label_long_mode_t mode = marquee ? LV_LABEL_LONG_MODE_SCROLL_CIRCULAR : LV_LABEL_LONG_MODE_WRAP;
        if (lv_label_get_long_mode(s_now_lyric) != mode) lv_label_set_long_mode(s_now_lyric, mode);
        int32_t height = marquee || !text[0] ? line_height : wrapped.y;
        if (s_now_lyric_follow) height = (available / line_height) * line_height;
        lv_obj_set_height(s_now_lyric, height);
        if (lv_obj_get_scroll_y(s_now_lyric) != 0) lv_obj_scroll_to_y(s_now_lyric, 0, LV_ANIM_OFF);
        set_text(s_now_lyric, text);
    }

    /* Selection colors glyphs without rewriting the text, so line breaks
     * and scrolling stay independent of the current word. */
    uint32_t start = LV_LABEL_TEXT_SELECTION_OFF;
    uint32_t end = LV_LABEL_TEXT_SELECTION_OFF;
    if (word.length) {
        start = lv_text_encoded_get_char_id(text, word.offset);
        end = lv_text_encoded_get_char_id(text, word.offset + word.length);
    }
    bool selection_changed = lv_label_get_text_selection_start(s_now_lyric) != start ||
                             lv_label_get_text_selection_end(s_now_lyric) != end;
    if (selection_changed) {
        lv_label_set_text_selection_start(s_now_lyric, start);
        lv_label_set_text_selection_end(s_now_lyric, end);
    }
    if (s_now_lyric_follow && word.length && (text_changed || selection_changed)) {
        if (text_changed) lv_obj_update_layout(s_now_lyric);
        lv_point_t first, last;
        lv_label_get_letter_pos(s_now_lyric, start, &first);
        lv_label_get_letter_pos(s_now_lyric, end - 1, &last);
        int32_t top = lv_obj_get_scroll_y(s_now_lyric);
        int32_t height = lv_obj_get_content_height(s_now_lyric);
        int32_t target = top;
        if (first.y < top) target = first.y;
        else if (last.y + line_height > top + height)
            target = LV_MIN(first.y, last.y + line_height - height);
        if (target != top) lv_obj_scroll_to_y(s_now_lyric, target, LV_ANIM_OFF);
    }
    return text_changed || selection_changed;
}

static void now_lyric_tick(lv_timer_t *timer)
{
    (void)timer;
    uint32_t request = s_now_lyric_request;
    if (request != player_get_request_id()) return;
    char text[LYRIC_LINE_MAX];
    lyric_highlight_t word;
    lyrics_current(player_get_audible_position_ms(), text, sizeof(text), &word);
    if (request == player_get_request_id() && now_update_lyric(text, word))
        lv_timer_ready(lv_display_get_refr_timer(display_get_lvgl()));
}

static void now_update(const app_state_t *a)
{
    static const char *const states[] = {"待机", "加载中", "缓冲中", "播放中", "已暂停", "播放错误"};
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];

    player_state_t ps = player_get_state();
    char quality[32];
    format_play_quality(quality, sizeof(quality));
    set_text(s_now_quality, quality);
    if (s_now_play_state != (int)ps) {
        s_now_play_state = ps;
        set_text(s_now_state, (unsigned)ps < sizeof(states) / sizeof(states[0]) ? states[ps] : "未知");
        lv_obj_set_style_text_color(s_now_state, ps == PLAYER_ERROR ? C_DANGER : C_ACCENT2, 0);
        set_text(s_now_transport, ps == PLAYER_PLAYING ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }

    uint32_t pos = t ? player_get_audible_position_ms() : 0;
    uint32_t dur = t ? player_get_duration_ms() : 0;
    if (dur == 0 && t) dur = t->duration_ms;
    int pct = dur ? (int)((uint64_t)pos * 100 / dur) : 0;
    if (pct > 100) pct = 100;
    if (lv_bar_get_value(s_now_bar) != pct) lv_bar_set_value(s_now_bar, pct, LV_ANIM_OFF);
    char t1[16], t2[16];
    snprintf(t1, sizeof(t1), "%u:%02u", (unsigned)(pos / 60000),
             (unsigned)((pos / 1000) % 60));
    snprintf(t2, sizeof(t2), "%u:%02u", (unsigned)(dur / 60000),
             (unsigned)((dur / 1000) % 60));
    set_text(s_now_pos, t1);
    set_text(s_now_dur, t2);

    if (t) {
        s_now_lyric_request = player_get_request_id();
        if (!s_now_lyric_timer) now_lyric_tick(NULL);
    }
}

static void render_now(const app_state_t *a)
{
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];

    s_now_accent = C_ACCENT2;
    const cover_image_t *cover = t ? cover_cache_image() : NULL;
    if (attach_now_cover(cover)) {
        lv_obj_t *img = lv_image_create(s_body);
        lv_image_set_src(img, &s_now_bg_dsc);
        lv_obj_t *shade = make_panel(s_body, C_BG, 0, 0, 0, LCD_H_RES, LCD_V_RES);
        lv_obj_set_style_bg_opa(shade, LV_OPA_60, 0);
    }
    lv_obj_t *kicker = make_ascii(s_body, "NOW PLAYING", s_now_accent, &lv_font_montserrat_12,
                                  10, 8, 130);
    lv_obj_set_style_text_letter_space(kicker, 1, 0);
    lv_obj_t *source = make_ascii(s_body, t ? (a->local_mode ? "SD CARD" : "NETEASE") : "—",
                                   C_MUTED, &lv_font_montserrat_10, 157, 10, 73);
    lv_obj_set_style_text_align(source, LV_TEXT_ALIGN_RIGHT, 0);
    make_panel(s_body, C_LINE, 0, 10, 26, 220, 1);
    lv_obj_t *art = make_panel(s_body, C_PANEL2, 11, 10, 33, NOW_ART_SIZE, NOW_ART_SIZE);
    lv_obj_set_style_clip_corner(art, true, 0);
    if (s_now_cover_pixels) {
        lv_obj_t *img = lv_image_create(art);
        lv_image_set_src(img, &s_now_art_dsc);
        lv_image_set_antialias(img, false);
        lv_obj_center(img);
    } else {
        /* No cover yet / cover load failed: show the ri-fill music icon
         * (rasterized from music.svg) instead of an empty square. */
        lv_obj_t *ic = lv_image_create(art);
        lv_image_set_src(ic, &music_icon);
        lv_obj_center(ic);
    }

    s_now_title = make_label(s_body, t ? t->name : "未播放", C_TEXT, 104, 33, 126);
    char artist[TRACK_ARTIST_LEN + TRACK_ALBUM_LEN + 8];
    const char *name = t && t->artist[0] ? t->artist : "未知艺术家";
    if (!t) snprintf(artist, sizeof(artist), "从曲库选歌");
    else if (t->album[0]) snprintf(artist, sizeof(artist), "%s · %s", name, t->album);
    else snprintf(artist, sizeof(artist), "%s", name);
    s_now_artist = make_label(s_body, artist, C_MUTED, 104, 56, 126);
    label_follow(s_now_title, true);
    label_follow(s_now_artist, true);
    s_now_quality = make_ascii(s_body, "", C_MUTED, &lv_font_montserrat_12, 104, 81, 126);
    s_now_state = make_label(s_body, "", C_ACCENT2, 104, 99, 126);

    lv_obj_t *lyr = make_panel(s_body, C_PANEL, 11, 10, 123, 220, NOW_LYRIC_HEIGHT);
    make_panel(lyr, s_now_accent, 2, 0, 14, 3, 37);
    s_now_lyric = make_label(lyr, t ? "" : "选择一首歌曲开始播放", C_TEXT, 0, 0, NOW_LYRIC_WIDTH);
    lv_obj_center(s_now_lyric);
    lv_label_set_long_mode(s_now_lyric, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(s_now_lyric, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(s_now_lyric, 0, 0);
    lv_obj_set_style_text_color(s_now_lyric, C_ACCENT2, LV_PART_SELECTED);
    lv_obj_set_style_bg_color(s_now_lyric, C_PANEL, LV_PART_SELECTED);
    lv_obj_set_scrollbar_mode(s_now_lyric, LV_SCROLLBAR_MODE_OFF);

    s_now_bar = lv_bar_create(s_body);
    lv_obj_set_size(s_now_bar, 220, 5);
    lv_obj_set_pos(s_now_bar, 10, 195);
    lv_bar_set_range(s_now_bar, 0, 100);
    lv_bar_set_value(s_now_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_now_bar, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_now_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_now_bar, s_now_accent, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_now_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_now_bar, 3, LV_PART_INDICATOR);

    s_now_pos = make_ascii(s_body, "0:00", C_MUTED, &lv_font_montserrat_12, 10, 208, 54);
    s_now_dur = make_ascii(s_body, "0:00", C_MUTED, &lv_font_montserrat_12, 176, 208, 54);
    lv_obj_set_style_text_align(s_now_dur, LV_TEXT_ALIGN_RIGHT, 0);
    make_ascii(s_body, LV_SYMBOL_PREV, C_MUTED, &lv_font_montserrat_12, 76, 208, 18);
    s_now_transport = make_ascii(s_body, LV_SYMBOL_PLAY, C_TEXT, &lv_font_montserrat_16, 107, 205, 26);
    lv_obj_set_style_text_align(s_now_transport, LV_TEXT_ALIGN_CENTER, 0);
    make_ascii(s_body, LV_SYMBOL_NEXT, C_MUTED, &lv_font_montserrat_12, 151, 208, 18);
    if (t) s_now_lyric_timer = lv_timer_create(now_lyric_tick, NOW_LYRIC_REFRESH_MS, NULL);
    now_update(a);
    if (s_now_lyric_timer) now_lyric_tick(s_now_lyric_timer);
}

static void render_body(const app_state_t *a)
{
    bool now = a->screen == SCR_NOW;
    if (s_header) {
        if (now) lv_obj_add_flag(s_header, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_header, LV_OBJ_FLAG_HIDDEN);
    }
    s_body = make_panel(s_scr, C_BG, 0, 0, now ? 0 : HEADER_HEIGHT, LCD_H_RES,
                        now ? LCD_V_RES : BODY_HEIGHT);

    switch (a->screen) {
        case SCR_HOME: render_home(a); break;
        case SCR_PLAYLISTS: render_playlists(a); break;
        case SCR_TRACKS: render_tracks(a); break;
        case SCR_NOW: render_now(a); break;
        case SCR_SETTINGS: render_settings(a); break;
        case SCR_INFO: render_info(a); break;
        case SCR_PORTAL: render_portal(a); break;
        case SCR_LOCAL: render_local(a); break;
        case SCR_WEB: render_web(a); break;
        default: break;
    }
}

static void update_logout_dialog(const app_state_t *a)
{
    if (!a->logout_confirm) {
        if (s_logout) lv_obj_delete(s_logout);
        s_logout = NULL;
        return;
    }
    if (!s_logout) {
        s_logout = make_panel(s_scr, C_BG, 0, 0, 0, LCD_H_RES, LCD_V_RES);
        lv_obj_set_style_bg_opa(s_logout, LV_OPA_80, 0);
        lv_obj_t *card = make_panel(s_logout, C_PANEL, 12, 14, 56, 212, 128);
        outline(card, C_DANGER);
        lv_obj_t *title = make_label(card, "退出登录？", C_DANGER, 0, 14, 212);
        lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_t *detail = make_label(card, "将清除本机登录信息", C_TEXT, 0, 41, 212);
        lv_obj_set_style_text_align(detail, LV_TEXT_ALIGN_CENTER, 0);
        for (int i = 0; i < 2; i++) {
            s_logout_options[i] = make_panel(card, C_PANEL2, 7, 12 + i * 98, 78, 90, 34);
            lv_obj_t *label = make_label(s_logout_options[i], i == 0 ? "取消" : "确认",
                                        C_TEXT, 0, 8, 90);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        }
        s_logout_tint = make_panel(s_logout, lv_color_hex(0xff0000), 0, 0, 0, LCD_H_RES, LCD_V_RES);
        s_logout_focus = -1;
        s_logout_progress = -1;
    }
    if (s_logout_focus != (int)a->logout_selected) {
        s_logout_focus = a->logout_selected;
        for (int i = 0; i < 2; i++) {
            bool selected = i == s_logout_focus;
            lv_color_t color = i == 0 ? C_ACCENT2 : C_DANGER;
            lv_obj_t *btn = s_logout_options[i];
            lv_obj_set_style_bg_color(btn, selected ? color : C_PANEL2, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(btn, 0), selected ? C_BG : C_TEXT, 0);
        }
    }
    if (s_logout_progress != a->logout_hold_pct) {
        s_logout_progress = a->logout_hold_pct;
        if (s_logout_progress > 0) {
            lv_opa_t opacity = (LV_OPA_COVER * s_logout_progress + 50) / 100;
            lv_obj_set_style_bg_opa(s_logout_tint, opacity, 0);
            lv_obj_remove_flag(s_logout_tint, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_logout_tint, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_move_foreground(s_logout);
}

#define LOADING_RING_DOTS 8

static void animate_loading_ring(void *obj, int32_t phase)
{
    static const lv_opa_t trail[LOADING_RING_DOTS] = {
        LV_OPA_COVER, LV_OPA_80, LV_OPA_60, LV_OPA_40,
        LV_OPA_30, LV_OPA_20, LV_OPA_20, LV_OPA_20,
    };
    lv_obj_t *ring = obj;
    for (int i = 0; i < LOADING_RING_DOTS; i++) {
        lv_obj_t *dot = lv_obj_get_child(ring, i);
        int distance = (phase + LOADING_RING_DOTS - i) % LOADING_RING_DOTS;
        lv_obj_set_style_bg_opa(dot, trail[distance], 0);
    }
}

static void make_loading_ring(lv_obj_t *parent)
{
    static const int8_t positions[LOADING_RING_DOTS][2] = {
        {9, 0}, {15, 3}, {18, 9}, {15, 15}, {9, 18}, {3, 15}, {0, 9}, {3, 3},
    };
    lv_obj_t *ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ring, 22, 22);
    lv_obj_set_pos(ring, 11, 20);
    for (int i = 0; i < LOADING_RING_DOTS; i++) {
        make_panel(ring, C_ACCENT, LV_RADIUS_CIRCLE, positions[i][0], positions[i][1], 4, 4);
    }

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, ring);
    lv_anim_set_exec_cb(&anim, animate_loading_ring);
    lv_anim_set_values(&anim, 0, LOADING_RING_DOTS);
    lv_anim_set_duration(&anim, 800);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&anim);
}

static void apply_common(const app_state_t *a)
{
    const char *title = "网易云音乐";
    switch (a->screen) {
        case SCR_PLAYLISTS: title = "我的歌单"; break;
        case SCR_TRACKS: title = a->tracks_title[0] ? a->tracks_title : "歌曲"; break;
        case SCR_KEYBOARD: title = "搜索音乐"; break;
        case SCR_SETTINGS: title = "设备设置"; break;
        case SCR_INFO: title = "系统信息"; break;
        case SCR_PORTAL: title = "Wi-Fi 配网"; break;
        case SCR_LOCAL: title = "本地音乐"; break;
        case SCR_WEB: title = "网易云登录"; break;
        default: break;
    }
    if (a->screen != SCR_NOW) {
        set_text(s_title, title);
        bool online = wifi_manager_connected();
        char time[8] = "--:--";
        if (online) wifi_manager_time(time, sizeof(time));
        set_text(s_clock, time);
        lv_color_t color = online ? C_ACCENT2 : C_MUTED;
        if (!lv_color_eq(lv_obj_get_style_text_color(s_wifi, 0), color)) {
            lv_obj_set_style_text_color(s_wifi, color, 0);
        }
    }

    if (s_toast && !a->toast[0]) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }
    if (a->toast[0]) {
        if (!s_toast) {
            s_toast = make_panel(s_scr, C_PANEL2, 8, 10, 202, 220, 31);
            outline(s_toast, C_ACCENT2);
            s_toast_text = make_label(s_toast, "", C_TEXT, 8, 6, 204);
        }
        set_text(s_toast_text, a->toast);
        lv_obj_move_foreground(s_toast);
    }

    if (s_loading && !a->loading) {
        lv_obj_delete(s_loading);
        s_loading = NULL;
    }
    if (a->loading) {
        if (!s_loading) {
            s_loading = make_panel(s_scr, C_PANEL2, 11, 16, 89, 208, 62);
            outline(s_loading, C_ACCENT);
            s_loading_text = make_label(s_loading, "", C_TEXT, 43, 8, 156);
            make_label(s_loading, "BACK 取消", C_MUTED, 43, 34, 156);
            make_loading_ring(s_loading);
        }
        set_text(s_loading_text, a->loading_text[0] ? a->loading_text : "加载中…");
        lv_obj_move_foreground(s_loading);
    }

    bool downloading = download_busy();
    if (s_dl && !downloading) {
        lv_obj_delete(s_dl);
        s_dl = NULL;
    }
    if (downloading) {
        if (!s_dl) {
            s_dl = make_panel(s_scr, C_PANEL2, 7, 142, 2, 88, 30);
            make_ascii(s_dl, LV_SYMBOL_DOWNLOAD, C_ACCENT2, &lv_font_montserrat_12, 7, 3, 18);
            s_dl_text = make_ascii(s_dl, "", C_TEXT, &lv_font_montserrat_12, 28, 3, 52);
            lv_obj_set_style_text_align(s_dl_text, LV_TEXT_ALIGN_RIGHT, 0);
            s_dl_bar = lv_bar_create(s_dl);
            lv_obj_set_size(s_dl_bar, 72, 4);
            lv_obj_set_pos(s_dl_bar, 8, 21);
            lv_obj_set_style_bg_color(s_dl_bar, C_LINE, LV_PART_MAIN);
            lv_obj_set_style_bg_color(s_dl_bar, C_ACCENT2, LV_PART_INDICATOR);
        }
        int progress = download_progress();
        char text[12];
        snprintf(text, sizeof(text), "%d%%", progress);
        set_text(s_dl_text, text);
        if (lv_bar_get_value(s_dl_bar) != progress) lv_bar_set_value(s_dl_bar, progress, LV_ANIM_OFF);
        lv_obj_move_foreground(s_dl);
    }

    update_logout_dialog(a);

    int otg_view = a->otg_active ? 3 : (a->otg_prompt ? 1 + a->otg_sel : 0);
    if (s_otg && s_otg_view != otg_view) {
        lv_obj_delete(s_otg);
        s_otg = NULL;
    }
    s_otg_view = otg_view;
    if (otg_view && !s_otg) {
        s_otg = make_panel(s_scr, C_BG, 0, 0, 0, LCD_H_RES, LCD_V_RES);
        lv_obj_t *ttl = make_ascii(s_otg, "USB-OTG", C_ACCENT2, &lv_font_montserrat_24,
                                    12, 24, 216);
        lv_obj_set_style_text_align(ttl, LV_TEXT_ALIGN_CENTER, 0);
        if (a->otg_prompt) {
            make_label(s_otg, "检测到 USB 连接", C_ACCENT2, 16, 68, 208);
            make_label(s_otg, "将 Micro SD 卡作为 U 盘", C_TEXT, 16, 98, 208);
            make_label(s_otg, "连接到电脑？", C_TEXT, 16, 124, 208);

            lv_obj_t *cancel = lv_obj_create(s_otg);
            style_panel(cancel, C_TEXT, 8);
            lv_obj_set_size(cancel, 98, 34);
            lv_obj_set_pos(cancel, 14, 188);
            lv_obj_t *cl = make_label(cancel, "取消  BACK", lv_color_hex(0x111111),
                                      0, 8, 98);
            lv_obj_set_style_text_align(cl, LV_TEXT_ALIGN_CENTER, 0);

            lv_obj_t *confirm = lv_obj_create(s_otg);
            style_panel(confirm, C_ACCENT, 8);
            lv_obj_set_size(confirm, 102, 34);
            lv_obj_set_pos(confirm, 124, 188);
            lv_obj_t *cfl2 = make_label(confirm, "确认", lv_color_hex(0x062018),
                                        0, 8, 102);
            lv_obj_set_style_text_align(cfl2, LV_TEXT_ALIGN_CENTER, 0);

            if (a->otg_sel == 0) {
                lv_obj_set_style_border_width(cancel, 2, 0);
                lv_obj_set_style_border_color(cancel, C_ACCENT2, 0);
            } else {
                lv_obj_set_style_border_width(confirm, 2, 0);
                lv_obj_set_style_border_color(confirm, C_TEXT, 0);
            }
            make_label(s_otg, "←/→ 选择   CENTER 确认", C_MUTED, 12, 168, 216);
        } else {
            make_label(s_otg, "SD 卡已连接到电脑", C_ACCENT, 16, 80, 208);
            make_label(s_otg, "请先在电脑弹出磁盘", C_TEXT, 16, 112, 208);
            make_label(s_otg, "再按 BACK 退出", C_WARN, 16, 144, 208);
            make_label(s_otg, "设备播放与 SD 访问已暂停", C_MUTED, 12, 190, 216);
        }
    }
    if (s_otg) lv_obj_move_foreground(s_otg);
}

/* Compact volume feedback, shown briefly after adjustment. */
static void update_vol_overlay(const app_state_t *a)
{
    if (!a->vol_overlay) {
        if (s_vol) {
            lv_obj_delete(s_vol);
            s_vol = NULL;
            s_vol_bar = NULL;
            s_vol_label = NULL;
        }
        return;
    }
    if (!s_vol) {
        s_vol = make_panel(s_scr, C_PANEL2, 8, 138, 43, 92, 34);
        outline(s_vol, C_ACCENT2);
        make_ascii(s_vol, LV_SYMBOL_VOLUME_MID, C_ACCENT2, &lv_font_montserrat_12, 7, 4, 18);
        s_vol_bar = lv_bar_create(s_vol);
        lv_obj_set_size(s_vol_bar, 76, 4);
        lv_obj_set_pos(s_vol_bar, 8, 24);
        lv_bar_set_range(s_vol_bar, 0, 100);
        lv_obj_set_style_bg_color(s_vol_bar, C_LINE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_vol_bar, C_ACCENT2, LV_PART_INDICATOR);
        s_vol_label = make_ascii(s_vol, "", C_TEXT, &lv_font_montserrat_12, 29, 4, 54);
        lv_obj_set_style_text_align(s_vol_label, LV_TEXT_ALIGN_RIGHT, 0);
    }
    if (lv_bar_get_value(s_vol_bar) != a->volume) {
        lv_bar_set_value(s_vol_bar, a->volume, LV_ANIM_OFF);
    }
    char v[8];
    snprintf(v, sizeof(v), "%d%%", a->volume);
    set_text(s_vol_label, v);
    if (!s_logout && !s_otg) lv_obj_move_foreground(s_vol);
}

/* Full-screen RGB calibration colors, exactly matching app.c's order. */
static void update_color_test(const app_state_t *a)
{
    static const uint32_t colors[COLOR_TEST_COUNT] = {
        0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF,
        0x000000, 0xFFFF00, 0x00FFFF, 0xFF00FF
    };
    if (!a->color_test) {
        if (s_color_layer) {
            lv_obj_delete(s_color_layer);
            s_color_layer = NULL;
        }
        return;
    }
    int idx = a->color_idx;
    if (idx < 0 || idx >= COLOR_TEST_COUNT) idx = 0;
    if (!s_color_layer) {
        s_color_layer = lv_obj_create(s_scr);
        style_panel(s_color_layer, C_BG, 0);
        lv_obj_set_size(s_color_layer, 240, 240);
        lv_obj_set_pos(s_color_layer, 0, 0);
    }
    lv_obj_set_style_bg_color(s_color_layer, lv_color_hex(colors[idx]), 0);
    lv_obj_set_style_bg_opa(s_color_layer, LV_OPA_COVER, 0);
    lv_obj_move_foreground(s_color_layer);
}

/* ------------------------------------------------------------------ */
/* Chinese IME: 26-key / 9-key / full pinyin / Xiaohe shuangpin        */
/* ------------------------------------------------------------------ */
static lv_obj_t *s_ime_query_label;
static lv_obj_t *s_ime_comp_label;
static lv_obj_t *s_ime_page_label;
static ime_candidate_t s_ime_cands[IME_MAX_CANDIDATES];
static int s_ime_cand_count;
static int s_ime_cand_sel;
static int s_ime_row;
static int s_ime_col;
static ime_mode_t s_ime_mode = IME_MODE_PINYIN;
static uint32_t s_ime_mount_generation;
static bool s_ime_mounted;
static bool s_ime_english;
static bool s_ime_cand_focus;
static char s_ime_query[64];
static char s_ime_comp[64];

static const char *keys26[4][10] = {
    {"q","w","e","r","t","y","u","i","o","p"},
    {"a","s","d","f","g","h","j","k","l",""},
    {"z","x","c","v","b","n","m","DEL","CLR",""},
    {"SP","OK","中","拼","K9","","","","",""},
};

static const char *keys9[4][10] = {
    {"2","3","4","","","","","","",""},
    {"5","6","7","","","","","","",""},
    {"8","9","0","","","","","","",""},
    {"DEL","SP","OK","中","AB","","","","",""},
};

static const char *key_text(int row, int col)
{
    const char *k = (s_ime_mode == IME_MODE_K9) ? keys9[row][col] : keys26[row][col];
    return k ? k : "";
}

static int key_count(int row)
{
    int count = 0;
    while (count < 10 && key_text(row, count)[0]) count++;
    return count;
}

static void ime_update_candidates(void)
{
    s_ime_mounted = sd_card_is_mounted();
    s_ime_mount_generation = sd_card_mount_generation();
    s_ime_cand_sel = 0;
    s_ime_cand_count = ime_lookup(s_ime_comp, s_ime_mode, s_ime_english,
                                  s_ime_cands, IME_MAX_CANDIDATES);
    if (!s_ime_cand_count) s_ime_cand_focus = false;
}

static void ime_render(void)
{
    if (!s_ime_root) return;
    if (s_ime_mounted != sd_card_is_mounted() ||
        s_ime_mount_generation != sd_card_mount_generation()) ime_update_candidates();
    char query[sizeof(s_ime_query) + sizeof(s_ime_comp)];
    snprintf(query, sizeof(query), "%s%s", s_ime_query, s_ime_english ? s_ime_comp : "");
    set_text(s_ime_query_label, query[0] ? query : "拼音 / English");
    char comp[96];
    const char *mode = "拼音";
    if (s_ime_english) mode = "英文";
    else if (s_ime_mode == IME_MODE_SHUANGPIN) mode = "小鹤双拼";
    else if (s_ime_mode == IME_MODE_K9) mode = "9键";
    snprintf(comp, sizeof(comp), "%s  %s", s_ime_comp[0] ? s_ime_comp : "…", mode);
    set_text(s_ime_comp_label, comp);
    int first = s_ime_cand_sel / IME_PAGE_SIZE * IME_PAGE_SIZE;
    char page[24] = "";
    if (s_ime_cand_count > IME_PAGE_SIZE) {
        snprintf(page, sizeof(page), "%d/%d", first / IME_PAGE_SIZE + 1,
                 (s_ime_cand_count + IME_PAGE_SIZE - 1) / IME_PAGE_SIZE);
    }
    set_text(s_ime_page_label, page);
    for (int i = 0; i < IME_PAGE_SIZE; i++) {
        lv_obj_t *btn = s_ime_cand_btn[i];
        int index = first + i;
        if (index >= s_ime_cand_count) {
            lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_t *label = lv_obj_get_child(btn, 0);
        set_text(label, s_ime_cands[index].text);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_HIDDEN);
        bool selected = s_ime_cand_focus && index == s_ime_cand_sel;
        label_follow(label, selected);
        lv_obj_set_style_bg_color(btn, selected ? C_ACCENT : C_PANEL2, 0);
        lv_obj_set_style_text_color(label, selected ? C_BG : C_TEXT, 0);
    }
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10; c++) {
            lv_obj_t *b = s_ime_key_btn[r][c];
            if (!b) continue;
            const char *txt = key_text(r, c);
            if (!txt[0]) {
                lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
            const char *disp = txt;
            if (strcmp(txt, "中") == 0 && s_ime_english) disp = "EN";
            else if (strcmp(txt, "拼") == 0 && s_ime_mode == IME_MODE_SHUANGPIN) disp = "双";
            lv_obj_t *label = lv_obj_get_child(b, 0);
            set_text(label, disp);
            bool sel = (!s_ime_cand_focus && r == s_ime_row && c == s_ime_col);
            lv_obj_set_style_bg_color(b, sel ? C_ACCENT : C_PANEL2, 0);
            lv_obj_set_style_text_color(label, sel ? C_BG : C_TEXT, 0);
            lv_obj_set_style_border_width(b, sel ? 1 : 0, 0);
            lv_obj_set_style_border_color(b, C_ACCENT2, 0);
        }
    }
}

static void utf8_pop(char *s)
{
    size_t n = strlen(s);
    if (!n) return;
    size_t i = n - 1;
    while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) i--;
    s[i] = 0;
}

static bool ime_commit(const char *text)
{
    if (!text[0]) return true;
    size_t l = strlen(s_ime_query);
    if (l + strlen(text) >= sizeof(s_ime_query)) return false;
    strcat(s_ime_query, text);
    s_ime_comp[0] = 0;
    return true;
}

static void ime_key_press(const char *k)
{
    if (!k || !k[0]) return;
    const char *pending = !s_ime_english && s_ime_cand_count > 0
                          ? s_ime_cands[0].text : s_ime_comp;
    if (strcmp(k, "DEL") == 0) {
        if (s_ime_comp[0]) utf8_pop(s_ime_comp);
        else utf8_pop(s_ime_query);
    } else if (strcmp(k, "CLR") == 0) {
        s_ime_comp[0] = 0;
        s_ime_query[0] = 0;
    } else if (strcmp(k, "SP") == 0) {
        if (ime_commit(pending)) ime_commit(" ");
    } else if (strcmp(k, "OK") == 0) {
        if (ime_commit(pending)) app_ui_search(s_ime_query);
    } else if (strcmp(k, "中") == 0) {
        if (ime_commit(pending)) s_ime_english = !s_ime_english;
    } else if (strcmp(k, "拼") == 0) {
        if (ime_commit(pending)) {
            s_ime_mode = s_ime_mode == IME_MODE_PINYIN ? IME_MODE_SHUANGPIN : IME_MODE_PINYIN;
        }
    } else if (strcmp(k, "K9") == 0) {
        if (ime_commit(pending)) s_ime_mode = IME_MODE_K9;
    } else if (strcmp(k, "AB") == 0) {
        if (ime_commit(pending)) s_ime_mode = IME_MODE_PINYIN;
    } else {
        size_t l = strlen(s_ime_comp);
        if (l + strlen(s_ime_query) + 1 < sizeof(s_ime_query)) {
            s_ime_comp[l] = k[0];
            s_ime_comp[l + 1] = 0;
        }
    }
    ime_update_candidates();
}

static void build_keyboard(const app_state_t *a)
{
    s_kb_open = true;
    ime_init();
    snprintf(s_ime_query, sizeof(s_ime_query), "%s", a->query);
    s_ime_comp[0] = 0;
    s_ime_mode = IME_MODE_PINYIN;
    s_ime_english = false;
    s_ime_row = 0;
    s_ime_col = 0;
    s_ime_cand_sel = 0;
    s_ime_cand_focus = false;

    s_ime_root = make_panel(s_scr, C_BG, 0, 0, HEADER_HEIGHT, LCD_H_RES, BODY_HEIGHT);

    lv_obj_t *qp = lv_obj_create(s_ime_root);
    style_panel(qp, C_PANEL, 8);
    lv_obj_set_size(qp, 224, 30);
    lv_obj_set_pos(qp, 8, 4);
    s_ime_query_label = make_label(qp, s_ime_query[0] ? s_ime_query : "拼音 / English",
                                   C_TEXT, 8, 5, 208);
    lv_label_set_long_mode(s_ime_query_label, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_ime_comp_label = make_label(s_ime_root, "", C_ACCENT2, 10, 36, 176);
    s_ime_page_label = make_ascii(s_ime_root, "", C_MUTED, &lv_font_montserrat_12, 188, 40, 42);
    lv_obj_set_style_text_align(s_ime_page_label, LV_TEXT_ALIGN_RIGHT, 0);

    /* Four wider candidate cells: 50 px labels hold common 3-character
     * phrases without the old 30 px clipping/ellipsis. */
    for (int i = 0; i < IME_PAGE_SIZE; i++) {
        s_ime_cand_btn[i] = lv_obj_create(s_ime_root);
        style_panel(s_ime_cand_btn[i], C_PANEL2, 6);
        lv_obj_set_size(s_ime_cand_btn[i], 54, 24);
        lv_obj_set_pos(s_ime_cand_btn[i], 8 + i * 56, 58);
        lv_obj_t *cl = make_label(s_ime_cand_btn[i], "", C_TEXT, 2, 3, 50);
        lv_obj_set_style_text_align(cl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_flag(s_ime_cand_btn[i], LV_OBJ_FLAG_HIDDEN);
    }

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10; c++) {
            lv_obj_t *b = lv_obj_create(s_ime_root);
            style_panel(b, C_PANEL2, 5);
            lv_obj_set_size(b, 22, 25);
            lv_obj_set_pos(b, 4 + c * 23, 90 + r * 27);
            lv_obj_t *kl = make_label(b, key_text(r, c), C_TEXT, 0, 5, 22);
            lv_obj_set_style_text_align(kl, LV_TEXT_ALIGN_CENTER, 0);
            const char *kt = key_text(r, c);
            if (strcmp(kt, "中") == 0 || strcmp(kt, "拼") == 0) {
                lv_obj_set_style_text_font(kl, cjk_font(), 0);
            } else if (strcmp(kt, "DEL") == 0 || strcmp(kt, "CLR") == 0 ||
                       strcmp(kt, "SP") == 0 || strcmp(kt, "OK") == 0 ||
                       strcmp(kt, "K9") == 0 || strcmp(kt, "AB") == 0) {
                lv_obj_set_style_text_font(kl, &lv_font_montserrat_10, 0);
            } else {
                lv_obj_set_style_text_font(kl, &lv_font_montserrat_12, 0);
            }
            s_ime_key_btn[r][c] = b;
        }
    }
    ime_update_candidates();
    ime_render();
}

void ui_lvgl_init(void)
{
    if (s_scr) return;
    if (!display_lvgl_lock(1000)) {
        ESP_LOGE(TAG, "LVGL lock failed during init");
        return;
    }
    s_common_font = lv_font_common_16;
    s_common_font.fallback = &lv_font_ext_16;

    s_scr = lv_screen_active();
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_scr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_text_font(s_scr, cjk_font(), 0);

    make_header();
    display_lvgl_unlock();
}

static lv_obj_t *s_boot;
static lv_obj_t *s_boot_message;

void ui_boot_status(const char *text)
{
    if (!s_scr) return;
    if (!display_lvgl_lock(100)) return;
    if (!s_boot) {
        s_boot = make_panel(s_scr, C_BG, 0, 0, 0, LCD_H_RES, LCD_V_RES);
        lv_obj_t *card = make_panel(s_boot, C_PANEL, 14, 12, 39, 216, 153);
        make_ascii(card, LV_SYMBOL_AUDIO, C_ACCENT, &lv_font_montserrat_24, 15, 16, 30);
        make_ascii(card, "NETEASE PLAYER", C_TEXT, &lv_font_montserrat_16, 15, 51, 186);
        make_ascii(card, "ESP32-S3  /  v" PLAYER_VERSION, C_ACCENT2, &lv_font_montserrat_12,
                   15, 77, 186);
        make_panel(card, C_LINE, 0, 15, 101, 186, 1);
        s_boot_message = make_label(card, "", C_MUTED, 15, 113, 186);
    }
    set_text(s_boot_message, text);
    display_lvgl_unlock();
}

void ui_boot_done(void)
{
    if (!s_scr || !s_boot) return;
    if (!display_lvgl_lock(100)) return;
    lv_obj_delete(s_boot);
    s_boot = NULL;
    display_lvgl_unlock();
}

/* Rebuilding the widget tree is not always enough: LVGL may keep stale
 * pixels from the previous song in areas the new label does not invalidate.
 * Force one full-screen refresh so track switches cannot overlap old text. */
static void force_full_refresh(void)
{
    lv_obj_invalidate(s_scr);
    lv_refr_now(NULL);
}

void ui_draw(const app_state_t *a)
{
    if (!s_scr) return;
    if (!display_lvgl_lock(100)) return;
    if (s_boot) {
        lv_obj_delete(s_boot);
        s_boot = NULL;
    }

    /* Scrolling labels otherwise redraw and byte-swap the entire PSRAM
     * framebuffer every tick, competing with 192 kHz PCM for bandwidth. */
    bool high_rate = a->screen == SCR_NOW && player_get_sample_rate() >= 176400;
    if (high_rate != s_high_rate_refresh) {
        lv_display_t *disp = display_get_lvgl();
        lv_display_set_render_mode(disp, high_rate ? LV_DISPLAY_RENDER_MODE_PARTIAL
                                                   : LV_DISPLAY_RENDER_MODE_FULL);
        lv_timer_set_period(lv_display_get_refr_timer(disp), high_rate ? 67 : LV_DEF_REFR_PERIOD);
        s_high_rate_refresh = high_rate;
    }

    bool screen_changed = s_last_screen != a->screen;
    bool refresh = screen_changed;
    s_last_screen = a->screen;
    if (a->screen == SCR_KEYBOARD) {
        if (!s_kb_open) {
            clear_body();
            lv_obj_remove_flag(s_header, LV_OBJ_FLAG_HIDDEN);
            build_keyboard(a);
        } else if (s_ime_mounted != sd_card_is_mounted() ||
                   s_ime_mount_generation != sd_card_mount_generation()) {
            ime_render();
        }
    } else if (a->screen == SCR_NOW) {
        now_make_key(a, s_now_new_key, sizeof(s_now_new_key));
        if (screen_changed || !s_now_title || strcmp(s_now_new_key, s_now_key) != 0) {
            clear_body();
            render_body(a);
            snprintf(s_now_key, sizeof(s_now_key), "%s", s_now_new_key);
            refresh = true;
        } else {
            now_update(a);
        }
    } else if (a->screen == SCR_WEB) {
        if (screen_changed || !s_web_status) {
            clear_body();
            render_body(a);
        } else {
            update_web(a);
        }
    } else if (screen_changed || !s_body || (a->dirty && (!a->logout_confirm || !s_logout))) {
        clear_body();
        render_body(a);
    }
    apply_common(a);
    update_vol_overlay(a);
    update_color_test(a);
    if (refresh) force_full_refresh();
    display_lvgl_unlock();
}

void ui_keyboard_handle_key(input_key_t key, bool repeat)
{
    (void)repeat;
    if (!s_kb_open || !s_ime_root) return;
    if (!display_lvgl_lock(100)) return;
    if (s_ime_mounted != sd_card_is_mounted() ||
        s_ime_mount_generation != sd_card_mount_generation()) ime_update_candidates();
    if (s_ime_cand_focus) {
        if (key == KEY_LEFT) {
            if (s_ime_cand_sel > 0) s_ime_cand_sel--;
        } else if (key == KEY_RIGHT) {
            if (s_ime_cand_sel + 1 < s_ime_cand_count) s_ime_cand_sel++;
        } else if (key == KEY_UP || key == KEY_DOWN) {
            s_ime_cand_focus = false;
        } else if (key == KEY_CENTER) {
            if (ime_commit(s_ime_cands[s_ime_cand_sel].text)) {
                s_ime_cand_focus = false;
                ime_update_candidates();
            }
        }
    } else {
        if (key == KEY_UP) {
            if (s_ime_row == 0 && s_ime_cand_count > 0) {
                s_ime_cand_focus = true;
                s_ime_cand_sel = 0;
            } else if (s_ime_row > 0) {
                s_ime_row--;
            }
        } else if (key == KEY_DOWN) {
            if (s_ime_row < 3) s_ime_row++;
        } else if (key == KEY_LEFT) {
            s_ime_col = s_ime_col > 0 ? s_ime_col - 1 : key_count(s_ime_row) - 1;
        } else if (key == KEY_RIGHT) {
            s_ime_col = (s_ime_col + 1) % key_count(s_ime_row);
        } else if (key == KEY_CENTER) {
            const char *txt = key_text(s_ime_row, s_ime_col);
            if (txt[0]) ime_key_press(txt);
        }
    }
    int count = key_count(s_ime_row);
    if (s_ime_col >= count) s_ime_col = count - 1;
    ime_render();
    display_lvgl_unlock();
}

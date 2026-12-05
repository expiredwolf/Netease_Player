#include "ui.h"
#include "app.h"
#include "board.h"
#include "display.h"
#include "input.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "audio_player.h"
#include "sd_card.h"
#include "lyrics.h"
#include "download.h"
#include "cover_cache.h"
#include "ime.h"
#include <ctype.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "draw/lv_image_decoder_private.h"
#include "libs/tjpgd/tjpgd.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

LV_FONT_DECLARE(lv_font_common_16);
LV_FONT_DECLARE(lv_font_ext_16);
LV_FONT_DECLARE(lv_font_montserrat_16);
LV_FONT_DECLARE(lv_font_montserrat_20);
LV_FONT_DECLARE(lv_font_montserrat_24);
extern const lv_image_dsc_t music_icon;

static const char *TAG = "ui";

#define C_BG        lv_color_hex(0x08111f)
#define C_PANEL     lv_color_hex(0x121d31)
#define C_PANEL2    lv_color_hex(0x18263d)
#define C_ACCENT    lv_color_hex(0x36d399)
#define C_ACCENT2   lv_color_hex(0x4cc9f0)
#define C_TEXT      lv_color_hex(0xe8f0ff)
#define C_MUTED     lv_color_hex(0x8aa0bd)
#define C_WARN      lv_color_hex(0xffb020)
#define C_DANGER    lv_color_hex(0xf04f5f)

static lv_obj_t *s_scr;
static lv_obj_t *s_header;
static lv_obj_t *s_body;
static lv_obj_t *s_title;
static lv_obj_t *s_clock;
static lv_obj_t *s_toast;
static lv_obj_t *s_loading;
static lv_obj_t *s_dl;
static lv_obj_t *s_logout;
static lv_obj_t *s_otg;
static lv_obj_t *s_vol;
static lv_obj_t *s_vol_bar;
static lv_obj_t *s_vol_label;
static lv_obj_t *s_color_layer;
static screen_t s_last_screen = (screen_t)-1;
static bool s_kb_open;
static lv_font_t *s_cjk;
static lv_font_t *s_full_font;
static lv_font_t s_common_font;

/* now-playing widgets and the generated blurred backdrop */
static lv_obj_t *s_now_bg_img;
static lv_obj_t *s_now_title;
static lv_obj_t *s_now_artist;
static lv_obj_t *s_now_quality;
static lv_obj_t *s_now_state;
static lv_obj_t *s_now_lyric;
static lv_obj_t *s_now_bar;
static lv_obj_t *s_now_pos;
static lv_obj_t *s_now_dur;
static lv_image_dsc_t s_now_bg_dsc;
static uint8_t *s_now_bg_data;
static lv_image_dsc_t s_now_art_dsc;
static uint8_t *s_now_art_data;
static lv_color_t s_now_accent;
static uint8_t s_now_accent_r, s_now_accent_g, s_now_accent_b;
static int s_now_last_angle = -1;
static char s_now_key[1024];
static char s_now_lyric_text[512];
static char s_now_last_title[TRACK_NAME_LEN];
static char s_now_last_artist[TRACK_ARTIST_LEN + TRACK_ALBUM_LEN + 8];
static char s_now_last_quality[32];
static char s_now_last_state[16];

static lv_obj_t *s_ime_root;
static lv_obj_t *s_ime_cand_btn[6];
static lv_obj_t *s_ime_key_btn[4][10];

static const lv_font_t *cjk_font(void)
{
    return s_full_font ? s_full_font : s_cjk;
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
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }
    return l;
}

/* Long list text is truncated with "..." while unselected.  Once the cursor
 * rests on the row, LVGL scrolls the full text through the label. */
static void label_follow(lv_obj_t *l, bool selected)
{
    if (!l) return;
    lv_label_set_long_mode(l, selected ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                       : LV_LABEL_LONG_DOT);
}

static void make_header(const char *title)
{
    if (!s_header) {
        s_header = lv_obj_create(s_scr);
        style_panel(s_header, C_PANEL, 0);
        lv_obj_set_size(s_header, 240, 34);
        lv_obj_set_pos(s_header, 0, 0);

        s_title = make_label(s_header, title, C_TEXT, 10, 7, 142);
        lv_obj_set_style_text_font(s_title, cjk_font(), 0);

        s_clock = make_label(s_header, "--:--", C_ACCENT2, 186, 7, 46);
        lv_obj_set_style_text_font(s_clock, &lv_font_montserrat_16, 0);
    }
}

static void clear_body(void)
{
    if (s_body) {
        lv_obj_delete(s_body);
        s_body = NULL;
    }
    s_now_bg_img = NULL;
    s_now_title = NULL;
    s_now_artist = NULL;
    s_now_quality = NULL;
    s_now_state = NULL;
    s_now_lyric = NULL;
    s_now_bar = NULL;
    s_now_pos = NULL;
    s_now_dur = NULL;
    s_now_key[0] = 0;
    s_now_lyric_text[0] = 0;
    s_now_last_title[0] = 0;
    s_now_last_artist[0] = 0;
    s_now_last_quality[0] = 0;
    s_now_last_state[0] = 0;
    s_now_last_angle = -1;
    if (s_now_bg_data) {
        heap_caps_free(s_now_bg_data);
        s_now_bg_data = NULL;
    }
    if (s_now_art_data) {
        heap_caps_free(s_now_art_data);
        s_now_art_data = NULL;
    }
    memset(&s_now_bg_dsc, 0, sizeof(s_now_bg_dsc));
    memset(&s_now_art_dsc, 0, sizeof(s_now_art_dsc));
    s_toast = NULL;
    s_loading = NULL;
    if (s_dl) { lv_obj_delete(s_dl); s_dl = NULL; }
    if (s_logout) { lv_obj_delete(s_logout); s_logout = NULL; }
    if (s_ime_root) {
        lv_obj_delete(s_ime_root);
        s_ime_root = NULL;
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 10; c++) s_ime_key_btn[r][c] = NULL;
    for (int i = 0; i < 6; i++) s_ime_cand_btn[i] = NULL;
    s_kb_open = false;
}

static void make_row(int index, int y, const char *left, const char *right,
                     bool selected, bool enabled, lv_color_t icon_color)
{
    lv_obj_t *row = lv_obj_create(s_body);
    style_panel(row, selected ? (enabled ? C_ACCENT : lv_color_hex(0x2a3444))
                              : C_PANEL, 8);
    lv_obj_set_size(row, 224, 25);
    lv_obj_set_pos(row, 8, y);
    if (selected && enabled) {
        lv_obj_set_style_shadow_width(row, 8, 0);
        lv_obj_set_style_shadow_opa(row, LV_OPA_20, 0);
        lv_obj_set_style_shadow_color(row, C_ACCENT, 0);
    }

    lv_obj_t *dot = lv_obj_create(row);
    style_panel(dot, enabled ? (selected ? lv_color_hex(0x0b3d2e) : icon_color)
                             : lv_color_hex(0x3a4353), 5);
    lv_obj_set_size(dot, 8, 8);
    lv_obj_set_pos(dot, 9, 8);

    lv_color_t lc = selected ? (enabled ? lv_color_hex(0x062018) : C_MUTED)
                             : (enabled ? C_TEXT : lv_color_hex(0x5b6678));
    lv_obj_t *n = make_label(row, left, lc, 26, 3, 152);
    label_follow(n, selected && enabled);
    if (right && right[0]) {
        lv_color_t rc = selected ? (enabled ? lv_color_hex(0x062018)
                                            : lv_color_hex(0x738096))
                                 : (enabled ? C_MUTED : lv_color_hex(0x4e596a));
        lv_obj_t *r = make_label(row, right, rc, 174, 3, 42);
        lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_RIGHT, 0);
    }
    (void)index;
}

/* Settings rows give the left label all the room it needs; the value on the
 * right is only drawn in full when it still fits after that. */
static void make_setting_row(int index, int y, const char *left, const char *right,
                             bool selected, lv_color_t icon_color)
{
    const int content_x = 26;
    const int content_w = 190;
    const int gap = 8;
    int lw = lv_text_get_width(left, strlen(left), cjk_font(), 0);
    int rw = right ? lv_text_get_width(right, strlen(right), cjk_font(), 0) : 0;
    bool left_fits = lw <= content_w;
    if (lw > content_w) lw = content_w;
    else if (left_fits) lw += 2;   /* avoid clipping the final glyph */
    if (lw < 1) lw = 1;
    int right_x = content_x + lw + gap;
    int right_space = 224 - 8 - right_x;   /* row ends at x=216 */
    if (right_space < 0) right_space = 0;

    lv_obj_t *row = lv_obj_create(s_body);
    style_panel(row, selected ? C_ACCENT : C_PANEL, 8);
    lv_obj_set_size(row, 224, 25);
    lv_obj_set_pos(row, 8, y);
    if (selected) {
        lv_obj_set_style_shadow_width(row, 8, 0);
        lv_obj_set_style_shadow_opa(row, LV_OPA_20, 0);
        lv_obj_set_style_shadow_color(row, C_ACCENT, 0);
    }

    lv_obj_t *dot = lv_obj_create(row);
    style_panel(dot, selected ? lv_color_hex(0x0b3d2e) : icon_color, 5);
    lv_obj_set_size(dot, 8, 8);
    lv_obj_set_pos(dot, 9, 8);

    lv_obj_t *n = make_label(row, left, selected ? lv_color_hex(0x062018) : C_TEXT,
                             26, 3, lw);
    lv_label_set_long_mode(n, left_fits ? LV_LABEL_LONG_CLIP : LV_LABEL_LONG_DOT);
    if (right && right[0] && right_space > 0 && rw <= right_space) {
        lv_obj_t *r = make_label(row, right,
                                 selected ? lv_color_hex(0x062018) : C_MUTED,
                                 right_x, 3, right_space);
        lv_label_set_long_mode(r, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_RIGHT, 0);
    }
    (void)index;
}

static void render_home(const app_state_t *a)
{
    static const char *labels[HOME_COUNT] = {
        "我喜欢的音乐", "我的歌单", "每日推荐", "搜索", "本地音乐", "正在播放", "设置",
    };
    static const uint32_t colors[HOME_COUNT] = {
        0xf25f5c, 0x4cc9f0, 0xffb020, 0x9b5de5, 0x36d399, 0x4cc9f0, 0x8aa0bd,
    };
    bool online = wifi_manager_connected();
    for (int i = 0; i < HOME_COUNT; i++) {
        char right[24] = "";
        if (i == HOME_LIKED && a->n_liked > 0) snprintf(right, sizeof(right), "%d", a->n_liked);
        if (i == HOME_PLAYLISTS && a->n_playlists > 0) snprintf(right, sizeof(right), "%d", a->n_playlists);
        bool needs_net = (i == HOME_LIKED || i == HOME_PLAYLISTS ||
                          i == HOME_DAILY || i == HOME_SEARCH);
        make_row(i, i * 28, labels[i], right, a->home_sel == i,
                 online || !needs_net, lv_color_hex(colors[i]));
    }
}

static void render_playlists(const app_state_t *a)
{
    int first = a->pl_top;
    if (first < 0) first = 0;
    if (first >= a->n_playlists && a->n_playlists > 0)
        first = a->n_playlists - 1;
    int shown = 0;
    for (int i = first; i < a->n_playlists && shown < 6; i++, shown++) {
        const ne_playlist_t *p = &a->playlists[i];
        char cnt[16];
        snprintf(cnt, sizeof(cnt), "%d", p->track_count);
        make_row(i, shown * 33, p->name, cnt, a->pl_sel == i, true,
                 p->special ? lv_color_hex(0xf25f5c) : lv_color_hex(0x4cc9f0));
    }
    if (a->n_playlists == 0)
        make_label(s_body, "暂无歌单，按 BACK 返回", C_MUTED, 20, 36, 200);
}

static void render_tracks(const app_state_t *a)
{
    int first = a->tr_top;
    if (first < 0) first = 0;
    if (first >= a->n_tracks && a->n_tracks > 0) first = a->n_tracks - 1;
    int shown = 0;
    for (int i = first; i < a->n_tracks && shown < 6; i++, shown++) {
        const ne_track_t *t = &a->tracks[i];
        char idx[16], dur[16];
        snprintf(idx, sizeof(idx), "%02d", i + 1);
        unsigned sec = t->duration_ms / 1000;
        snprintf(dur, sizeof(dur), "%u:%02u", sec / 60, sec % 60);

        lv_obj_t *row = lv_obj_create(s_body);
        style_panel(row, a->tr_sel == i ? C_ACCENT : C_PANEL, 8);
        lv_obj_set_size(row, 224, 31);
        lv_obj_set_pos(row, 8, shown * 33);
        make_label(row, idx, a->tr_sel == i ? lv_color_hex(0x062018) : C_MUTED,
                   8, 7, 24);
        lv_obj_t *name = make_label(row, t->name,
                                    a->tr_sel == i ? lv_color_hex(0x062018) : C_TEXT,
                                    34, 5, 142);
        label_follow(name, a->tr_sel == i);
        make_label(row, dur, a->tr_sel == i ? lv_color_hex(0x062018) : C_MUTED,
                   180, 7, 36);
    }
    if (a->n_tracks == 0)
        make_label(s_body, "暂无歌曲", C_MUTED, 20, 36, 200);
}

static void render_portal(const app_state_t *a)
{
    make_label(s_body, "配网模式", C_ACCENT, 14, 18, 200);
    make_label(s_body, a->portal_ssid, C_TEXT, 14, 48, 210);
    make_label(s_body, "密码: netease123", C_MUTED, 14, 76, 210);
    make_label(s_body, "浏览器打开 192.168.4.1", C_ACCENT2, 14, 108, 210);
    make_label(s_body, "连接热点后浏览器配网", C_MUTED, 14, 136, 210);
    make_label(s_body, "BACK 返回并关闭热点", C_WARN, 14, 172, 210);
}

static void render_info(const app_state_t *a)
{
    make_label(s_body, "网易云音乐播放器", C_TEXT, 14, 14, 210);
    make_label(s_body, "ESP32-S3 + PCM5102A", C_ACCENT2, 14, 42, 210);
    char line[64];
    snprintf(line, sizeof(line), "固件: %s", "LVGL 9.3");
    make_label(s_body, line, C_MUTED, 14, 68, 210);
    snprintf(line, sizeof(line), "SD: %s", sd_card_is_mounted() ? "已挂载" : "未插入");
    make_label(s_body, line, sd_card_is_mounted() ? C_ACCENT : C_WARN, 14, 92, 210);
    snprintf(line, sizeof(line), "账号: %s",
             a->account_ok ? a->account.nickname : "未登录");
    make_label(s_body, line, a->account_ok ? C_TEXT : C_WARN, 14, 116, 210);
    snprintf(line, sizeof(line), "音质偏好: %s", config_quality_name(a->quality));
    make_label(s_body, line, C_MUTED, 14, 140, 210);
    make_label(s_body, "BACK 返回", C_MUTED, 14, 174, 210);
}

static void render_settings(const app_state_t *a)
{
    static const char *labels[] = {"音质偏好", "音量", "Wi-Fi 配网", "同步账号",
                                   "下载当前歌曲", "退出登录", "关于"};
    for (int i = 0; i < 7; i++) {
        char val[32] = "";
        if (i == 0) snprintf(val, sizeof(val), "%s", config_quality_name(a->quality));
        if (i == 1) snprintf(val, sizeof(val), "%d%%", a->volume);
        if (i == 2) snprintf(val, sizeof(val),
                             wifi_manager_portal_active() ? "热点已开启" :
                             (wifi_manager_connected() ? "已连接" : "未连接"));
        if (i == 3) snprintf(val, sizeof(val), a->account_ok ? a->account.nickname : "未同步");
        if (i == 4) snprintf(val, sizeof(val), "当前歌曲");
        if (i == 5) snprintf(val, sizeof(val), "清除 Cookie");
        if (i == 6) snprintf(val, sizeof(val), "v2.0");
        lv_color_t c = i == 5 ? C_DANGER : (i == 2 ? C_ACCENT2 : C_ACCENT);
        make_setting_row(i, i * 29, labels[i], val, a->set_sel == i, c);
    }
}

static void render_local(const app_state_t *a)
{
    if (a->n_local == 0) {
        make_label(s_body, "SD 卡中暂无本地音乐", C_MUTED, 18, 30, 204);
        make_label(s_body, "支持 MP3 / FLAC（递归扫描）", C_MUTED, 18, 58, 204);
        return;
    }
    int first = a->local_top;
    if (first < 0) first = 0;
    if (first >= a->n_local && a->n_local > 0) first = a->n_local - 1;
    int shown = 0;
    for (int i = first; i < a->n_local && shown < 6; i++, shown++) {
        char idx[16];
        snprintf(idx, sizeof(idx), "%02d", i + 1);
        lv_obj_t *row = lv_obj_create(s_body);
        style_panel(row, a->local_sel == i ? C_ACCENT : C_PANEL, 8);
        lv_obj_set_size(row, 224, 31);
        lv_obj_set_pos(row, 8, shown * 33);
        make_label(row, idx, a->local_sel == i ? lv_color_hex(0x062018) : C_MUTED,
                   8, 7, 24);
        lv_obj_t *name = make_label(row, a->local_files[i].name,
                   a->local_sel == i ? lv_color_hex(0x062018) : C_TEXT,
                   34, 5, 180);
        label_follow(name, a->local_sel == i);
    }
}

/* ------------------------------------------------------------------ */
/* Now playing: blurred cover backdrop, lyrics, bottom progress        */
/* ------------------------------------------------------------------ */
#define NOW_BG_SIZE   336
#define NOW_BG_SMALL  20
#define NOW_ART_SIZE  84
static uint8_t s_bg_small[NOW_BG_SMALL * NOW_BG_SMALL * 3];
static uint8_t s_bg_tmp[NOW_BG_SMALL * NOW_BG_SMALL * 3];
static char s_now_lvpath[768];
static char s_now_new_key[1024];

static const char *cover_lv_path(char *buf, size_t cap)
{
    const char *p = cover_cache_path();
    if (!p || !p[0]) return NULL;
    if (strncmp(p, "S:", 2) == 0) {
        snprintf(buf, cap, "%s", p);
    } else if (strncmp(p, SD_MOUNT_POINT, strlen(SD_MOUNT_POINT)) == 0) {
        snprintf(buf, cap, "S:%s", p + strlen(SD_MOUNT_POINT));
    } else {
        snprintf(buf, cap, "%s", p);
    }
    return buf;
}

static void now_make_key(const app_state_t *a, char *buf, size_t cap)
{
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];
    const char *c = cover_cache_path();
    snprintf(buf, cap, "%d:%d:%d|%s|%s|%s|%s",
             a->local_mode ? 1 : 0, a->local_index, a->q_index,
             t ? t->name : "", t ? t->artist : "",
             t ? t->album : "", c ? c : "");
}

typedef struct {
    uint8_t *rgb;
    int w;          /* destination size */
    int h;
    int src_w;      /* original JPEG size */
    int src_h;
} tjpg_output_t;

static tjpg_output_t *s_tjpg_out;

static size_t tjpg_input(JDEC *jd, uint8_t *buf, size_t n)
{
    FILE *f = (FILE *)jd->device;
    if (!f) return 0;
    if (buf) return fread(buf, 1, n, f);
    return fseek(f, (long)n, SEEK_CUR) == 0 ? n : 0;
}

static int tjpg_copy_rect(JDEC *jd, void *bitmap, JRECT *rect)
{
    tjpg_output_t *o = s_tjpg_out;
    if (!o) return 0;
    int rw = (int)rect->right - (int)rect->left + 1;
    int rh = (int)rect->bottom - (int)rect->top + 1;
    if (rw <= 0 || rh <= 0) return 1;
    const uint8_t *src = (const uint8_t *)bitmap;
    for (int y = 0; y < rh; y++) {
        int sy = (int)rect->top + y;
        if (sy < 0 || sy >= o->src_h) continue;
        int dy = sy * o->h / o->src_h;
        if (dy >= o->h) dy = o->h - 1;
        for (int x = 0; x < rw; x++) {
            int sx = (int)rect->left + x;
            if (sx < 0 || sx >= o->src_w) continue;
            int dx = sx * o->w / o->src_w;
            if (dx >= o->w) dx = o->w - 1;
            const uint8_t *s = src + ((size_t)y * rw + x) * 3;
            uint8_t *d = o->rgb + ((size_t)dy * o->w + dx) * 3;
            /* TJPGD's 'RGB888' output is stored as B,G,R. */
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
        }
    }
    (void)jd;
    return 1;
}

/* Local FLAC covers are often 3000-4000 px square; a full RGB buffer would
 * need tens of MB.  Decode the JPEG normally (MCU by MCU, no huge
 * intermediate) and sample it directly into a <=512 px RGB888 buffer, which
 * is enough for the 336 px background and 84 px artwork. */
static bool decode_jpeg_scaled(const char *path, uint8_t **out,
                               int *out_w, int *out_h)
{
    char posix[768];
    if (strncmp(path, "S:", 2) == 0)
        snprintf(posix, sizeof(posix), "%s%s", SD_MOUNT_POINT, path + 2);
    else
        snprintf(posix, sizeof(posix), "%s", path);

    FILE *f = fopen(posix, "rb");
    if (!f) return false;
    uint8_t magic[3] = {0};
    if (fread(magic, 1, 3, f) != 3 || magic[0] != 0xFF || magic[1] != 0xD8 ||
        magic[2] != 0xFF) {
        fclose(f);
        return false;
    }
    rewind(f);

    uint8_t *work = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!work) work = malloc(4096);
    if (!work) { fclose(f); return false; }
    JDEC jd;
    JRESULT rc = jd_prepare(&jd, tjpg_input, work, 4096, f);
    if (rc != JDR_OK) {
        heap_caps_free(work);
        fclose(f);
        return false;
    }

    int ow = (int)jd.width;
    int oh = (int)jd.height;
    if (ow > 512) ow = 512;
    if (oh > 512) oh = 512;
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    uint8_t *rgb = heap_caps_malloc((size_t)ow * oh * 3,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rgb) {
        heap_caps_free(work);
        fclose(f);
        return false;
    }

    /* TJPGD's JRECT uses full-image coordinates; keep the bitmap pointer
     * separate from JDEC::device (which is the FILE*). */
    tjpg_output_t o = {.rgb = rgb, .w = ow, .h = oh,
                       .src_w = (int)jd.width, .src_h = (int)jd.height};
    s_tjpg_out = &o;
    rc = jd_decomp(&jd, tjpg_copy_rect, 0);
    s_tjpg_out = NULL;

    heap_caps_free(work);
    fclose(f);
    if (rc != JDR_OK) {
        heap_caps_free(rgb);
        return false;
    }
    ESP_LOGI(TAG, "JPEG %ux%u -> %dx%d",
             (unsigned)jd.width, (unsigned)jd.height, ow, oh);
    *out = rgb;
    *out_w = ow;
    *out_h = oh;
    return true;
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

/* Decode a JPEG through LVGL's decoder into a packed RGB888 buffer. */
static bool decode_jpeg_rgb(const char *path, uint8_t **out, int *out_w, int *out_h)
{
    /* Large JPEGs (especially 4000x4000 embedded FLAC covers) must be
     * descrambled at reduced resolution; the LVGL decoder would need a
     * 48 MB full-size RGB buffer. */
    if (decode_jpeg_scaled(path, out, out_w, out_h)) return true;

    lv_image_decoder_dsc_t dsc;
    if (lv_image_decoder_open(&dsc, path, NULL) != LV_RESULT_OK) return false;
    int w = dsc.header.w;
    int h = dsc.header.h;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) {
        lv_image_decoder_close(&dsc);
        return false;
    }
    uint8_t *rgb = heap_caps_malloc((size_t)w * h * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rgb) {
        lv_image_decoder_close(&dsc);
        return false;
    }

    bool ok = false;
    if (dsc.decoded && dsc.decoded->data &&
        dsc.decoded->header.w == w && dsc.decoded->header.h == h) {
        if (dsc.decoded->header.cf == LV_COLOR_FORMAT_RGB888) {
            const uint8_t *src = dsc.decoded->data;
            for (int y = 0; y < h; y++)
                memcpy(rgb + (size_t)y * w * 3,
                       src + (size_t)y * dsc.decoded->header.stride, (size_t)w * 3);
            ok = true;
        } else if (dsc.decoded->header.cf == LV_COLOR_FORMAT_RGB565) {
            const uint8_t *src = dsc.decoded->data;
            for (int y = 0; y < h; y++)
                rgb565_row_to_rgb888(src + (size_t)y * dsc.decoded->header.stride,
                                     rgb + (size_t)y * w * 3, w);
            ok = true;
        } else if (dsc.decoded->header.cf == LV_COLOR_FORMAT_ARGB8888) {
            const uint8_t *src = dsc.decoded->data;
            for (int y = 0; y < h; y++) {
                const lv_color32_t *row = (const lv_color32_t *)
                    (src + (size_t)y * dsc.decoded->header.stride);
                uint8_t *dst = rgb + (size_t)y * w * 3;
                for (int x = 0; x < w; x++) {
                    dst[x * 3] = row[x].red;
                    dst[x * 3 + 1] = row[x].green;
                    dst[x * 3 + 2] = row[x].blue;
                }
            }
            ok = true;
        }
    }
    if (!ok) {
        lv_area_t full = {0, 0, w - 1, h - 1};
        lv_area_t area = {LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN, LV_COORD_MIN};
        while (lv_image_decoder_get_area(&dsc, &full, &area) == LV_RESULT_OK) {
            const lv_draw_buf_t *db = dsc.decoded;
            if (!db || !db->data) break;
            int cw = lv_area_get_width(&area);
            int ch = lv_area_get_height(&area);
            if (cw <= 0 || ch <= 0) break;
            if (area.x1 < 0) { cw += area.x1; area.x1 = 0; }
            if (area.y1 < 0) { ch += area.y1; area.y1 = 0; }
            if (area.x1 + cw > w) cw = w - area.x1;
            if (area.y1 + ch > h) ch = h - area.y1;
            for (int y = 0; y < ch; y++) {
                const uint8_t *src = db->data + (size_t)y * db->header.stride;
                uint8_t *dst = rgb + ((size_t)(area.y1 + y) * w + area.x1) * 3;
                if (db->header.cf == LV_COLOR_FORMAT_RGB888) {
                    memcpy(dst, src, (size_t)cw * 3);
                } else if (db->header.cf == LV_COLOR_FORMAT_RGB565) {
                    rgb565_row_to_rgb888(src, dst, cw);
                } else if (db->header.cf == LV_COLOR_FORMAT_ARGB8888) {
                    const lv_color32_t *row = (const lv_color32_t *)src;
                    for (int x = 0; x < cw; x++) {
                        dst[x * 3] = row[x].red;
                        dst[x * 3 + 1] = row[x].green;
                        dst[x * 3 + 2] = row[x].blue;
                    }
                } else {
                    break;
                }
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

/* Box-downsample, gaussian-blur the tiny image, then bilinear-upsample.
 * All heavy buffers are in PSRAM / static BSS, never on the caller stack. */
static bool build_now_background(const char *path)
{
    uint8_t *rgb = NULL;
    int w = 0, h = 0;
    if (!decode_jpeg_rgb(path, &rgb, &w, &h)) return false;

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
    uint16_t *art = heap_caps_malloc((size_t)NOW_ART_SIZE * NOW_ART_SIZE * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (art) {
        /* Center-crop to a square, then area-average each destination pixel
         * instead of point-sampling.  This avoids aliasing/moire and the
         * geometric stretch that made covers look distorted. */
        int side = w < h ? w : h;
        int ox = (w - side) / 2;
        int oy = (h - side) / 2;
        for (int y = 0; y < NOW_ART_SIZE; y++) {
            int sy0 = oy + y * side / NOW_ART_SIZE;
            int sy1 = oy + (y + 1) * side / NOW_ART_SIZE;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            if (sy1 > oy + side) sy1 = oy + side;
            for (int x = 0; x < NOW_ART_SIZE; x++) {
                int sx0 = ox + x * side / NOW_ART_SIZE;
                int sx1 = ox + (x + 1) * side / NOW_ART_SIZE;
                if (sx1 <= sx0) sx1 = sx0 + 1;
                if (sx1 > ox + side) sx1 = ox + side;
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
                int r = (int)(sr / n);
                int g = (int)(sg / n);
                int b = (int)(sb / n);
                art[(size_t)y * NOW_ART_SIZE + x] =
                    lv_color_to_u16(lv_color_make(clamp_u8(r), clamp_u8(g), clamp_u8(b)));
            }
        }
        s_now_art_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_now_art_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_now_art_dsc.header.flags = 0;
        s_now_art_dsc.header.w = NOW_ART_SIZE;
        s_now_art_dsc.header.h = NOW_ART_SIZE;
        s_now_art_dsc.header.stride = NOW_ART_SIZE * 2;
        s_now_art_dsc.data_size = (uint32_t)NOW_ART_SIZE * NOW_ART_SIZE * 2;
        s_now_art_dsc.data = (const uint8_t *)art;
        s_now_art_data = (uint8_t *)art;
    }
    heap_caps_free(rgb);

    blur_small(small, s_bg_tmp);
    blur_small(small, s_bg_tmp);

    int mx = br > bg ? (br > bb ? br : bb) : (bg > bb ? bg : bb);
    if (mx < 90 && mx > 0) {
        br = br * 150 / mx; bg = bg * 150 / mx; bb = bb * 150 / mx;
    } else if (mx > 220) {
        br = br * 210 / mx; bg = bg * 210 / mx; bb = bb * 210 / mx;
    }
    br = clamp_u8(br); bg = clamp_u8(bg); bb = clamp_u8(bb);
    s_now_accent = lv_color_make((uint8_t)br, (uint8_t)bg, (uint8_t)bb);
    s_now_accent_r = (uint8_t)br;
    s_now_accent_g = (uint8_t)bg;
    s_now_accent_b = (uint8_t)bb;

    uint16_t *out = heap_caps_malloc((size_t)NOW_BG_SIZE * NOW_BG_SIZE * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) return false;
    for (int y = 0; y < NOW_BG_SIZE; y++) {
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

    s_now_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_now_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_now_bg_dsc.header.flags = 0;
    s_now_bg_dsc.header.w = NOW_BG_SIZE;
    s_now_bg_dsc.header.h = NOW_BG_SIZE;
    s_now_bg_dsc.header.stride = NOW_BG_SIZE * 2;
    s_now_bg_dsc.data_size = (uint32_t)NOW_BG_SIZE * NOW_BG_SIZE * 2;
    s_now_bg_dsc.data = (const uint8_t *)out;
    s_now_bg_data = (uint8_t *)out;
    ESP_LOGI(TAG, "cover backdrop %dx%d accent #%02x%02x%02x", w, h,
             br, bg, bb);
    return true;
}

/* The now-playing badge always shows the actual stream format, e.g.
 * 44.1kHz/16bit or 96kHz/24bit, instead of the requested quality name. */
static void format_play_quality(char *buf, size_t cap)
{
    uint32_t rate = player_get_sample_rate();
    int bits = player_get_bits_per_sample();
    if (rate >= 1000) {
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

static void now_set_label(lv_obj_t *l, const char *text, char *cache, size_t cap)
{
    if (!l) return;
    if (!text) text = "";
    if (strcmp(cache, text) == 0) return;
    snprintf(cache, cap, "%s", text);
    lv_label_set_text(l, text);
}

static void now_update(const app_state_t *a)
{
    if (!s_now_title) return;
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];

    now_set_label(s_now_title, t ? t->name : "未播放",
                  s_now_last_title, sizeof(s_now_last_title));
    char artist_line[TRACK_ARTIST_LEN + TRACK_ALBUM_LEN + 8];
    if (t && t->album[0]) {
        snprintf(artist_line, sizeof(artist_line), "%s · %s",
                 t->artist[0] ? t->artist : "未知艺术家", t->album);
    } else {
        snprintf(artist_line, sizeof(artist_line), "%s",
                 t ? (t->artist[0] ? t->artist : "未知艺术家") : "选择一首歌曲");
    }
    if (strcmp(s_now_last_artist, artist_line) != 0) {
        snprintf(s_now_last_artist, sizeof(s_now_last_artist), "%s", artist_line);
        lv_label_set_text(s_now_artist, s_now_last_artist);
    }
    char q[32];
    format_play_quality(q, sizeof(q));
    if (strcmp(s_now_last_quality, q) != 0) {
        snprintf(s_now_last_quality, sizeof(s_now_last_quality), "%s", q);
        lv_label_set_text(s_now_quality, q);
    }
    const char *st = "播放中";
    player_state_t ps = player_get_state();
    if (ps == PLAYER_PAUSED) st = "已暂停";
    else if (ps == PLAYER_BUFFERING) st = "缓冲中";
    else if (ps == PLAYER_LOADING) st = "加载中";
    else if (ps == PLAYER_ERROR) st = "错误";
    if (strcmp(s_now_last_state, st) != 0) {
        snprintf(s_now_last_state, sizeof(s_now_last_state), "%s", st);
        lv_label_set_text(s_now_state, st);
        lv_obj_set_style_text_color(s_now_state,
            ps == PLAYER_ERROR ? C_DANGER : C_TEXT, 0);
    }

    uint32_t pos = player_get_position_ms();
    uint32_t dur = player_get_duration_ms();
    if (dur == 0 && t) dur = t->duration_ms;
    int pct = dur ? (int)((uint64_t)pos * 100 / dur) : 0;
    if (pct > 100) pct = 100;
    lv_bar_set_value(s_now_bar, pct, LV_ANIM_OFF);
    char t1[16], t2[16];
    snprintf(t1, sizeof(t1), "%u:%02u", (unsigned)(pos / 60000),
             (unsigned)((pos / 1000) % 60));
    snprintf(t2, sizeof(t2), "%u:%02u", (unsigned)(dur / 60000),
             (unsigned)((dur / 1000) % 60));
    lv_label_set_text(s_now_pos, t1);
    lv_label_set_text(s_now_dur, t2);

    char now_lrc[192] = "";
    lyrics_current(pos, now_lrc, sizeof(now_lrc), NULL, 0);
    if (!now_lrc[0]) snprintf(now_lrc, sizeof(now_lrc), "暂无歌词");

    int woff = 0, wlen = 0;
    int wi = lyrics_word_at(pos, &woff, &wlen);
    char marked[400];
    if (wi >= 0 && wlen > 0 && woff >= 0 &&
        woff + wlen <= (int)strlen(now_lrc)) {
        snprintf(marked, sizeof(marked), "%.*s#%02x%02x%02x %.*s#%s",
                 woff, now_lrc, s_now_accent_r, s_now_accent_g, s_now_accent_b,
                 wlen, now_lrc + woff, now_lrc + woff + wlen);
    } else {
        snprintf(marked, sizeof(marked), "%s", now_lrc);
    }
    now_set_label(s_now_lyric, marked, s_now_lyric_text, sizeof(s_now_lyric_text));

    if (s_now_bg_img) {
        /* Rotating a 336x336 backdrop costs a lot of PSRAM/CPU bandwidth.
         * At 96 kHz+ FLAC every bit of CPU is needed for the decoder, so
         * keep the blurred backdrop static for hi-res playback. */
        if (player_get_sample_rate() >= 96000) {
            if (s_now_last_angle != 0) {
                s_now_last_angle = 0;
                lv_image_set_rotation(s_now_bg_img, 0);
            }
        } else {
            int32_t angle = (int32_t)((a->tick / 10) * 30) % 3600;
            if (angle != s_now_last_angle) {
                s_now_last_angle = angle;
                lv_image_set_rotation(s_now_bg_img, angle);
            }
        }
    }
}

static void render_now(const app_state_t *a)
{
    const ne_track_t *t = NULL;
    if (a->n_queue > 0 && a->q_index >= 0 && a->q_index < a->n_queue)
        t = &a->queue[a->q_index];

    s_now_accent = C_ACCENT;
    s_now_accent_r = 0x36; s_now_accent_g = 0xd3; s_now_accent_b = 0x99;

    lv_obj_t *base = lv_obj_create(s_body);
    style_panel(base, C_BG, 0);
    lv_obj_set_size(base, 240, 240);
    lv_obj_set_pos(base, 0, 0);

    char *lvpath = s_now_lvpath;
    const char *cover = cover_lv_path(lvpath, sizeof(s_now_lvpath));
    if (cover && build_now_background(cover)) {
        s_now_bg_img = lv_image_create(s_body);
        lv_image_set_src(s_now_bg_img, &s_now_bg_dsc);
        lv_image_set_antialias(s_now_bg_img, true);
        lv_obj_set_pos(s_now_bg_img, -(NOW_BG_SIZE - 240) / 2,
                       -(NOW_BG_SIZE - 240) / 2);
        lv_image_set_pivot(s_now_bg_img, NOW_BG_SIZE / 2, NOW_BG_SIZE / 2);
        s_now_last_angle = 0;
        lv_image_set_rotation(s_now_bg_img, 0);
    }

    lv_obj_t *shade = lv_obj_create(s_body);
    style_panel(shade, lv_color_hex(0x000000), 0);
    lv_obj_set_size(shade, 240, 240);
    lv_obj_set_pos(shade, 0, 0);
    lv_obj_set_style_bg_opa(shade, LV_OPA_40, 0);
    lv_obj_set_style_bg_grad_color(shade, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(shade, LV_GRAD_DIR_VER, 0);

    lv_obj_t *art = lv_obj_create(s_body);
    style_panel(art, C_PANEL2, 12);
    lv_obj_set_size(art, 84, 84);
    lv_obj_set_pos(art, 12, 12);
    lv_obj_set_style_clip_corner(art, true, 0);
    if (s_now_art_data) {
        lv_obj_t *img = lv_image_create(art);
        lv_image_set_src(img, &s_now_art_dsc);
        lv_image_set_antialias(img, false);
        lv_image_set_scale(img, 256);
        lv_obj_center(img);
    } else {
        /* No cover yet / cover load failed: show the ri-fill music icon
         * (rasterized from music.svg) instead of an empty square. */
        lv_obj_t *ic = lv_image_create(art);
        lv_image_set_src(ic, &music_icon);
        lv_obj_center(ic);
    }

    s_now_title = make_label(s_body, t ? t->name : "未播放", C_TEXT, 106, 14, 122);
    lv_label_set_long_mode(s_now_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    s_now_artist = make_label(s_body, t ? t->artist : "选择一首歌曲",
                              C_MUTED, 106, 40, 122);
    /* Long artist/album names scroll instead of being cut off. */
    lv_label_set_long_mode(s_now_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);
    s_now_quality = make_label(s_body, "--kHz/--bit", C_MUTED, 106, 62, 122);
    lv_label_set_long_mode(s_now_quality, LV_LABEL_LONG_CLIP);
    s_now_state = make_label(s_body, "播放中", C_TEXT, 106, 82, 122);
    lv_obj_set_style_text_align(s_now_state, LV_TEXT_ALIGN_RIGHT, 0);

    lv_obj_t *lyr = lv_obj_create(s_body);
    style_panel(lyr, lv_color_hex(0x000000), 10);
    lv_obj_set_size(lyr, 224, 92);
    lv_obj_set_pos(lyr, 8, 102);
    lv_obj_set_style_bg_opa(lyr, LV_OPA_30, 0);
    /* Only the current line is shown, vertically and horizontally centered.
     * The next/previous lines and translations are deliberately omitted. */
    s_now_lyric = make_label(lyr, "暂无歌词", C_TEXT, 8, 0, 208);
    lv_label_set_long_mode(s_now_lyric, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(s_now_lyric, LV_SIZE_CONTENT);
    lv_obj_align(s_now_lyric, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_line_space(s_now_lyric, 2, 0);
    lv_label_set_recolor(s_now_lyric, true);

    s_now_bar = lv_bar_create(s_body);
    lv_obj_set_size(s_now_bar, 216, 6);
    lv_obj_set_pos(s_now_bar, 12, 206);
    lv_bar_set_range(s_now_bar, 0, 100);
    lv_bar_set_value(s_now_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_now_bar, lv_color_hex(0x3a4250), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_now_bar, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_now_bar, s_now_accent, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_now_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_now_bar, 3, LV_PART_INDICATOR);

    s_now_pos = make_label(s_body, "0:00", C_MUTED, 12, 216, 52);
    lv_obj_set_style_text_font(s_now_pos, &lv_font_montserrat_12, 0);
    s_now_dur = make_label(s_body, "0:00", C_MUTED, 176, 216, 52);
    lv_obj_set_style_text_font(s_now_dur, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_align(s_now_dur, LV_TEXT_ALIGN_RIGHT, 0);

    now_update(a);
}

static void render_body(const app_state_t *a)
{
    if (s_body) {
        lv_obj_delete(s_body);
        s_body = NULL;
    }
    bool now = a->screen == SCR_NOW;
    if (s_header) {
        if (now) lv_obj_add_flag(s_header, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_header, LV_OBJ_FLAG_HIDDEN);
    }
    s_body = lv_obj_create(s_scr);
    style_panel(s_body, C_BG, 0);
    lv_obj_set_size(s_body, 240, now ? 240 : 206);
    lv_obj_set_pos(s_body, 0, now ? 0 : 34);
    lv_obj_set_style_pad_all(s_body, 0, 0);

    switch (a->screen) {
        case SCR_HOME: render_home(a); break;
        case SCR_PLAYLISTS: render_playlists(a); break;
        case SCR_TRACKS: render_tracks(a); break;
        case SCR_NOW: render_now(a); break;
        case SCR_SETTINGS: render_settings(a); break;
        case SCR_INFO: render_info(a); break;
        case SCR_PORTAL: render_portal(a); break;
        case SCR_LOCAL: render_local(a); break;
        default: break;
    }
}

static void apply_common(const app_state_t *a)
{
    char title[96] = "网易云音乐";
    switch (a->screen) {
        case SCR_HOME: snprintf(title, sizeof(title), "网易云音乐"); break;
        case SCR_PLAYLISTS: snprintf(title, sizeof(title), "我的歌单"); break;
        case SCR_TRACKS: snprintf(title, sizeof(title), "%s",
                                  a->tracks_title[0] ? a->tracks_title : "歌曲"); break;
        case SCR_NOW: snprintf(title, sizeof(title), "正在播放"); break;
        case SCR_SETTINGS: snprintf(title, sizeof(title), "设置"); break;
        case SCR_INFO: snprintf(title, sizeof(title), "关于"); break;
        case SCR_PORTAL: snprintf(title, sizeof(title), "配网模式"); break;
        case SCR_LOCAL: snprintf(title, sizeof(title), "本地音乐"); break;
        default: break;
    }
    lv_label_set_text(s_title, title);

    char tm[8] = "--:--";
    if (wifi_manager_connected()) wifi_manager_time(tm, sizeof(tm));
    lv_label_set_text(s_clock, tm);

    if (s_toast) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }
    if (a->toast[0]) {
        s_toast = lv_obj_create(s_scr);
        style_panel(s_toast, lv_color_hex(0x26364f), 8);
        lv_obj_set_size(s_toast, 220, 30);
        lv_obj_set_pos(s_toast, 10, 200);
        lv_obj_set_style_border_width(s_toast, 1, 0);
        lv_obj_set_style_border_color(s_toast, C_ACCENT2, 0);
        lv_obj_t *l = make_label(s_toast, a->toast, C_TEXT, 8, 6, 204);
        (void)l;
    }

    if (s_loading) {
        lv_obj_delete(s_loading);
        s_loading = NULL;
    }
    if (a->loading) {
        s_loading = lv_obj_create(s_scr);
        style_panel(s_loading, C_PANEL2, 10);
        lv_obj_set_size(s_loading, 190, 62);
        lv_obj_set_pos(s_loading, 25, 86);
        lv_obj_set_style_border_width(s_loading, 1, 0);
        lv_obj_set_style_border_color(s_loading, C_ACCENT2, 0);
        make_label(s_loading, a->loading_text[0] ? a->loading_text : "加载中…",
                   C_TEXT, 12, 12, 166);
        lv_obj_t *sp = lv_spinner_create(s_loading);
        lv_obj_set_size(sp, 20, 20);
        lv_obj_set_pos(sp, 158, 34);
        lv_obj_set_style_arc_color(sp, C_ACCENT, LV_PART_INDICATOR);
    }

    if (s_dl) { lv_obj_delete(s_dl); s_dl = NULL; }
    if (download_busy()) {
        s_dl = lv_obj_create(s_scr);
        style_panel(s_dl, C_PANEL2, 10);
        lv_obj_set_size(s_dl, 210, 70);
        lv_obj_set_pos(s_dl, 15, 82);
        lv_obj_set_style_border_width(s_dl, 1, 0);
        lv_obj_set_style_border_color(s_dl, C_ACCENT, 0);
        make_label(s_dl, download_status(), C_TEXT, 10, 8, 190);
        lv_obj_t *bar = lv_bar_create(s_dl);
        lv_obj_set_size(bar, 190, 7);
        lv_obj_set_pos(bar, 10, 38);
        lv_bar_set_range(bar, 0, 100);
        lv_bar_set_value(bar, download_progress(), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bar, C_PANEL, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, C_ACCENT, LV_PART_INDICATOR);
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", download_progress());
        make_label(s_dl, pct, C_ACCENT2, 160, 8, 40);
    }

    if (s_logout) { lv_obj_delete(s_logout); s_logout = NULL; }
    if (a->logout_confirm) {
        s_logout = lv_obj_create(s_scr);
        style_panel(s_logout, lv_color_hex(0xb3261e), 0);
        lv_obj_set_size(s_logout, 240, 240);
        lv_obj_set_pos(s_logout, 0, 0);
        lv_obj_set_style_border_width(s_logout, 3, 0);
        lv_obj_set_style_border_color(s_logout, lv_color_hex(0xff8a8a), 0);

        make_label(s_logout, "退出登录？", C_TEXT, 16, 24, 208);
        make_label(s_logout, "将清除本机 Cookie 和账号信息", C_TEXT, 16, 62, 208);
        make_label(s_logout, "此操作不可撤销", C_TEXT, 16, 88, 208);

        char hold[64];
        if (a->logout_hold_pct > 0)
            snprintf(hold, sizeof(hold), "已按住 %d%%", a->logout_hold_pct);
        else
            snprintf(hold, sizeof(hold), "长按 CENTER 1.5 秒确认");
        make_label(s_logout, hold, C_TEXT, 16, 122, 208);

        lv_obj_t *bar = lv_bar_create(s_logout);
        lv_obj_set_size(bar, 200, 10);
        lv_obj_set_pos(bar, 20, 148);
        lv_bar_set_range(bar, 0, 100);
        lv_bar_set_value(bar, a->logout_hold_pct, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x5d0b13), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, C_TEXT, LV_PART_INDICATOR);
        lv_obj_set_style_radius(bar, 5, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 5, LV_PART_INDICATOR);

        lv_obj_t *cancel = lv_obj_create(s_logout);
        style_panel(cancel, C_TEXT, 8);
        lv_obj_set_size(cancel, 98, 34);
        lv_obj_set_pos(cancel, 14, 188);
        lv_obj_t *cl = make_label(cancel, "取消  BACK", lv_color_hex(0x111111),
                                  0, 8, 98);
        lv_obj_set_style_text_align(cl, LV_TEXT_ALIGN_CENTER, 0);

        lv_obj_t *confirm = lv_obj_create(s_logout);
        style_panel(confirm, lv_color_hex(0x5d0b13), 8);
        lv_obj_set_size(confirm, 102, 34);
        lv_obj_set_pos(confirm, 124, 188);
        lv_obj_set_style_border_width(confirm, 2, 0);
        lv_obj_set_style_border_color(confirm, C_TEXT, 0);
        lv_obj_t *cfl = make_label(confirm, "长按确认", C_TEXT, 0, 8, 102);
        lv_obj_set_style_text_align(cfl, LV_TEXT_ALIGN_CENTER, 0);
    }

    if (s_otg) { lv_obj_delete(s_otg); s_otg = NULL; }
    if (a->otg_prompt || a->otg_active) {
        s_otg = lv_obj_create(s_scr);
        style_panel(s_otg, lv_color_hex(0x071a2e), 0);
        lv_obj_set_size(s_otg, 240, 240);
        lv_obj_set_pos(s_otg, 0, 0);
        lv_obj_set_style_border_width(s_otg, 3, 0);
        lv_obj_set_style_border_color(s_otg, C_ACCENT2, 0);

        lv_obj_t *ttl = make_label(s_otg, "USB-OTG Mode", C_TEXT, 12, 24, 216);
        lv_obj_set_style_text_font(ttl, &lv_font_montserrat_24, 0);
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
            make_label(s_otg, "请在电脑上管理文件", C_TEXT, 16, 112, 208);
            make_label(s_otg, "完成后按 BACK 退出", C_WARN, 16, 144, 208);
            make_label(s_otg, "设备播放与 SD 访问已暂停", C_MUTED, 12, 190, 216);
        }
    }
}

/* Right-side volume bar, shown for 1.6 s after every volume change. */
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
        s_vol = lv_obj_create(s_scr);
        style_panel(s_vol, C_PANEL2, 10);
        lv_obj_set_size(s_vol, 30, 154);
        lv_obj_set_pos(s_vol, 204, 42);
        lv_obj_set_style_bg_opa(s_vol, LV_OPA_80, 0);
        lv_obj_set_style_border_width(s_vol, 1, 0);
        lv_obj_set_style_border_color(s_vol, C_ACCENT2, 0);

        s_vol_bar = lv_bar_create(s_vol);
        lv_obj_set_size(s_vol_bar, 10, 108);
        lv_obj_set_pos(s_vol_bar, 10, 8);
        lv_bar_set_orientation(s_vol_bar, LV_BAR_ORIENTATION_VERTICAL);
        lv_bar_set_range(s_vol_bar, 0, 100);
        lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(0x3a4250), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_70, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_vol_bar, C_ACCENT, LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_vol_bar, 5, LV_PART_MAIN);
        lv_obj_set_style_radius(s_vol_bar, 5, LV_PART_INDICATOR);

        s_vol_label = make_label(s_vol, "0", C_TEXT, 0, 122, 30);
        lv_obj_set_style_text_font(s_vol_label, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_align(s_vol_label, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_bar_set_value(s_vol_bar, a->volume, LV_ANIM_OFF);
    char v[8];
    snprintf(v, sizeof(v), "%d", a->volume);
    lv_label_set_text(s_vol_label, v);
    lv_obj_move_foreground(s_vol);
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
static lv_obj_t *s_ime_root;
static lv_obj_t *s_ime_query_label;
static lv_obj_t *s_ime_comp_label;
static lv_obj_t *s_ime_cand_btn[6];
static lv_obj_t *s_ime_key_btn[4][10];
static ime_candidate_t s_ime_cands[6];
static int s_ime_cand_count;
static int s_ime_cand_sel;
static int s_ime_row;
static int s_ime_col;
static int s_ime_mode = IME_MODE_PINYIN;
static bool s_ime_english;
static bool s_ime_cand_focus;
static char s_ime_query[64];
static char s_ime_comp[64];
static char s_ime_last_word[64];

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

static void ime_update_candidates(void)
{
    s_ime_cand_count = 0;
    if (s_ime_english) {
        s_ime_cand_count = 0;
    } else if (s_ime_comp[0]) {
        s_ime_cand_count = ime_lookup(s_ime_comp, s_ime_mode, s_ime_cands, 4);
    }
    if (s_ime_cand_sel >= s_ime_cand_count) s_ime_cand_sel = 0;
    for (int i = 0; i < 6; i++) {
        if (!s_ime_cand_btn[i]) continue;
        if (i < s_ime_cand_count && s_ime_cands[i].text[0]) {
            lv_label_set_text(lv_obj_get_child(s_ime_cand_btn[i], 0), s_ime_cands[i].text);
            lv_obj_remove_flag(s_ime_cand_btn[i], LV_OBJ_FLAG_HIDDEN);
            bool sel = (s_ime_cand_focus && i == s_ime_cand_sel);
            lv_obj_set_style_bg_color(s_ime_cand_btn[i],
                sel ? C_ACCENT : C_PANEL2, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_ime_cand_btn[i], 0),
                sel ? lv_color_hex(0x062018) : C_TEXT, 0);
        } else {
            lv_obj_add_flag(s_ime_cand_btn[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void ime_render(void)
{
    if (!s_ime_root) return;
    lv_label_set_text(s_ime_query_label, s_ime_query[0] ? s_ime_query : "拼音 / English");
    char comp[96];
    const char *mode = "拼音";
    if (s_ime_english) mode = "英文";
    else if (s_ime_mode == IME_MODE_SHUANGPIN) mode = "小鹤双拼";
    else if (s_ime_mode == IME_MODE_K9) mode = "9键";
    snprintf(comp, sizeof(comp), "%s  %s", s_ime_comp[0] ? s_ime_comp : "…", mode);
    lv_label_set_text(s_ime_comp_label, comp);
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
            lv_label_set_text(lv_obj_get_child(b, 0), disp);
            bool sel = (!s_ime_cand_focus && r == s_ime_row && c == s_ime_col);
            lv_obj_set_style_bg_color(b, sel ? C_ACCENT : C_PANEL2, 0);
            lv_obj_set_style_text_color(b, sel ? lv_color_hex(0x062018) : C_TEXT, 0);
            lv_obj_set_style_border_width(b, sel ? 1 : 0, 0);
            lv_obj_set_style_border_color(b, C_ACCENT2, 0);
        }
    }
    ime_update_candidates();
}

static void utf8_pop(char *s)
{
    size_t n = strlen(s);
    if (!n) return;
    size_t i = n - 1;
    while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) i--;
    s[i] = 0;
}

static void ime_commit(const char *text)
{
    if (!text || !text[0]) return;
    size_t l = strlen(s_ime_query);
    if (l + strlen(text) < sizeof(s_ime_query) - 1) strcat(s_ime_query, text);
    snprintf(s_ime_last_word, sizeof(s_ime_last_word), "%s", text);
    s_ime_comp[0] = 0;
    s_ime_cand_sel = 0;
}

static void ime_key_press(const char *k)
{
    if (!k || !k[0]) return;
    if (strcmp(k, "DEL") == 0) {
        if (s_ime_comp[0]) utf8_pop(s_ime_comp);
        else utf8_pop(s_ime_query);
    } else if (strcmp(k, "CLR") == 0) {
        s_ime_comp[0] = 0;
        s_ime_query[0] = 0;
    } else if (strcmp(k, "SP") == 0) {
        size_t l = strlen(s_ime_query);
        if (l + 1 < sizeof(s_ime_query)) { s_ime_query[l] = ' '; s_ime_query[l + 1] = 0; }
        s_ime_comp[0] = 0;
    } else if (strcmp(k, "OK") == 0) {
        if (s_ime_comp[0]) {
            if (s_ime_cand_count > 0) ime_commit(s_ime_cands[0].text);
            else ime_commit(s_ime_comp);
        }
        app_ui_search(s_ime_query);
    } else if (strcmp(k, "中") == 0) {
        s_ime_english = !s_ime_english;
        s_ime_comp[0] = 0;
    } else if (strcmp(k, "拼") == 0) {
        s_ime_mode = (s_ime_mode == IME_MODE_PINYIN) ? IME_MODE_SHUANGPIN
                                                      : IME_MODE_PINYIN;
        s_ime_comp[0] = 0;
    } else if (strcmp(k, "K9") == 0) {
        s_ime_mode = IME_MODE_K9;
        s_ime_comp[0] = 0;
    } else if (strcmp(k, "AB") == 0) {
        s_ime_mode = IME_MODE_PINYIN;
        s_ime_comp[0] = 0;
    } else {
        /* Letter/digit key. In 9-key mode only the leading digit is used. */
        char ch = k[0];
        if (s_ime_english) {
            if (isalpha((unsigned char)ch) || (ch >= '0' && ch <= '9')) {
                size_t l = strlen(s_ime_query);
                if (l + 1 < sizeof(s_ime_query)) {
                    s_ime_query[l] = (char)tolower((unsigned char)ch);
                    s_ime_query[l + 1] = 0;
                }
            }
        } else if (s_ime_mode == IME_MODE_K9) {
            if (ch >= '0' && ch <= '9') {
                size_t l = strlen(s_ime_comp);
                if (l + 1 < sizeof(s_ime_comp)) { s_ime_comp[l] = ch; s_ime_comp[l + 1] = 0; }
            }
        } else if (isalpha((unsigned char)ch)) {
            size_t l = strlen(s_ime_comp);
            if (l + 1 < sizeof(s_ime_comp)) {
                s_ime_comp[l] = (char)tolower((unsigned char)ch);
                s_ime_comp[l + 1] = 0;
            }
        }
    }
    ime_render();
}

static void build_keyboard(const app_state_t *a)
{
    s_kb_open = true;
    if (!ime_ready()) ime_init();
    snprintf(s_ime_query, sizeof(s_ime_query), "%s", a->query);
    s_ime_comp[0] = 0;
    s_ime_last_word[0] = 0;
    s_ime_mode = IME_MODE_PINYIN;
    s_ime_english = false;
    s_ime_row = 0;
    s_ime_col = 0;
    s_ime_cand_sel = 0;
    s_ime_cand_focus = false;

    s_ime_root = lv_obj_create(s_scr);
    style_panel(s_ime_root, C_BG, 0);
    lv_obj_set_size(s_ime_root, 240, 206);
    lv_obj_set_pos(s_ime_root, 0, 34);

    lv_obj_t *qp = lv_obj_create(s_ime_root);
    style_panel(qp, C_PANEL, 8);
    lv_obj_set_size(qp, 224, 30);
    lv_obj_set_pos(qp, 8, 4);
    s_ime_query_label = make_label(qp, s_ime_query[0] ? s_ime_query : "拼音 / English",
                                   C_TEXT, 8, 5, 208);
    lv_label_set_long_mode(s_ime_query_label, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_ime_comp_label = make_label(s_ime_root, "", C_ACCENT2, 10, 36, 220);

    /* Four wider candidate cells: 50 px labels hold common 3-character
     * phrases without the old 30 px clipping/ellipsis. */
    for (int i = 0; i < 4; i++) {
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
    ime_render();
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* TinyTTF asserts on malformed/truncated fonts.  Validate the SFNT table
 * directory before handing the file to it, so a half-uploaded full.ttf
 * cannot put the whole player into a boot loop. */
static bool ttf_file_valid(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz < 12 || sz > (32L * 1024 * 1024)) { fclose(f); return false; }
    rewind(f);
    uint8_t hdr[12];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) { fclose(f); return false; }
    uint32_t ver = be32(hdr);
    /* TinyTTF/stb_truetype only handles TrueType glyf outlines.  Some
     * "full.ttf" payloads are actually OTTO/CFF OpenType files; loading
     * those asserts inside stbtt and boot-loops the player. */
    if (ver != 0x00010000 && ver != 0x74727565) {
        fclose(f);
        return false;
    }
    int n = be16(hdr + 4);
    if (n <= 0 || n > 64) { fclose(f); return false; }
    bool cmap = false, head = false, hhea = false, maxp = false;
    bool name = false, cff = false, glyf = false;
    for (int i = 0; i < n; i++) {
        uint8_t rec[16];
        if (fread(rec, 1, sizeof(rec), f) != sizeof(rec)) {
            fclose(f);
            return false;
        }
        uint32_t tag = be32(rec);
        uint32_t off = be32(rec + 8);
        uint32_t len = be32(rec + 12);
        if ((uint64_t)off + len > (uint64_t)sz) {
            fclose(f);
            return false;
        }
        if (tag == 0x636D6170) cmap = true;       /* cmap */
        else if (tag == 0x68656164) head = true;  /* head */
        else if (tag == 0x68686561) hhea = true;  /* hhea */
        else if (tag == 0x6D617870) maxp = true;  /* maxp */
        else if (tag == 0x6E616D65) name = true;  /* name */
        else if (tag == 0x43464620) cff = true;   /* CFF  */
        else if (tag == 0x676C7966) glyf = true;  /* glyf */
    }
    fclose(f);
    return cmap && head && hhea && maxp && name && (cff || glyf);
}

void ui_lvgl_init(void)
{
    if (s_scr) return;
    if (!display_lvgl_lock(1000)) {
        ESP_LOGE(TAG, "LVGL lock failed during init");
        return;
    }
    s_common_font = lv_font_common_16;
    s_common_font.fallback = (lv_font_t *)&lv_font_ext_16;
    s_cjk = &s_common_font;
    if (sd_card_is_mounted()) {
#if LV_USE_FS_POSIX
        lv_fs_posix_init();
        /* Flash common + extended CJK font is the stable UI font.
         * The giant SD TTF is intentionally not handed to TinyTTF: on this
         * board stb_truetype can assert on large/edge-case CJK fonts and
         * leave the display blank. */
        ESP_LOGI(TAG, "using flash common + extended font; SD TTF disabled");
        s_full_font = NULL;
#endif
    }

    s_scr = lv_screen_active();
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_scr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_text_font(s_scr, cjk_font(), 0);

    make_header("网易云音乐");
    display_lvgl_unlock();
}

static lv_obj_t *s_boot;

void ui_boot_status(const char *text)
{
    if (!s_scr) return;
    if (!display_lvgl_lock(100)) return;
    if (!s_boot) {
        s_boot = lv_obj_create(s_scr);
        style_panel(s_boot, C_BG, 0);
        lv_obj_set_size(s_boot, 240, 240);
        lv_obj_set_pos(s_boot, 0, 0);
        make_label(s_boot, "网易云音乐", C_ACCENT, 16, 72, 208);
    }
    lv_obj_t *old = lv_obj_get_child(s_boot, 1);
    if (old) lv_obj_delete(old);
    make_label(s_boot, text, C_TEXT, 16, 108, 208);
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

static void ui_build(const app_state_t *a)
{
    make_header("");
    render_body(a);
    apply_common(a);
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

    if (a->screen == SCR_KEYBOARD) {
        if (!s_kb_open) {
            clear_body();
            make_header("搜索");
            apply_common(a);
            build_keyboard(a);
        }
        lv_label_set_text(s_title, "搜索");
        update_vol_overlay(a);
        update_color_test(a);
        display_lvgl_unlock();
        return;
    }

    if (a->screen == SCR_NOW) {
        char *key = s_now_new_key;
        now_make_key(a, key, sizeof(s_now_new_key));
        if (s_last_screen != SCR_NOW || !s_now_title || strcmp(key, s_now_key) != 0) {
            s_last_screen = SCR_NOW;
            clear_body();
            ui_build(a);
            snprintf(s_now_key, sizeof(s_now_key), "%s", key);
            force_full_refresh();
        } else {
            if (a->toast[0] || a->loading || download_busy()) apply_common(a);
            now_update(a);
        }
        update_vol_overlay(a);
        update_color_test(a);
        display_lvgl_unlock();
        return;
    }

    bool screen_changed = (s_last_screen != a->screen);
    s_last_screen = a->screen;
    clear_body();
    ui_build(a);
    update_vol_overlay(a);
    update_color_test(a);
    if (screen_changed) force_full_refresh();
    display_lvgl_unlock();
}

void ui_keyboard_handle_key(input_key_t key, bool repeat)
{
    (void)repeat;
    if (!s_kb_open || !s_ime_root) return;
    if (!display_lvgl_lock(100)) return;
    if (s_ime_cand_focus) {
        if (key == KEY_LEFT) {
            if (s_ime_cand_sel > 0) s_ime_cand_sel--;
        } else if (key == KEY_RIGHT) {
            if (s_ime_cand_sel + 1 < s_ime_cand_count) s_ime_cand_sel++;
        } else if (key == KEY_UP || key == KEY_DOWN) {
            s_ime_cand_focus = false;
        } else if (key == KEY_CENTER) {
            if (s_ime_cand_count > 0) ime_commit(s_ime_cands[s_ime_cand_sel].text);
            s_ime_cand_focus = false;
        }
    } else {
        if (key == KEY_UP) {
            if (s_ime_row == 0) {
                s_ime_cand_focus = true;
                s_ime_cand_sel = 0;
            } else {
                s_ime_row--;
            }
        } else if (key == KEY_DOWN) {
            if (s_ime_row < 3) s_ime_row++;
        } else if (key == KEY_LEFT) {
            if (s_ime_col == 0) {
                if (s_ime_row > 0) {
                    s_ime_row--;
                    s_ime_col = 0;
                } else {
                    int c = 9;
                    while (c > 0 && !key_text(s_ime_row, c)[0]) c--;
                    s_ime_col = c;
                }
            } else {
                int c = s_ime_col - 1;
                while (c > 0 && !key_text(s_ime_row, c)[0]) c--;
                s_ime_col = c;
            }
        } else if (key == KEY_RIGHT) {
            int c = s_ime_col + 1;
            while (c < 10 && !key_text(s_ime_row, c)[0]) c++;
            if (c >= 10) {
                if (s_ime_row < 3) {
                    s_ime_row++;
                    c = 0;
                    while (c < 10 && !key_text(s_ime_row, c)[0]) c++;
                    if (c >= 10) c = 0;
                } else {
                    c = 0;
                    while (c < 10 && !key_text(s_ime_row, c)[0]) c++;
                    if (c >= 10) c = 0;
                }
            }
            s_ime_col = c;
        } else if (key == KEY_CENTER) {
            const char *txt = key_text(s_ime_row, s_ime_col);
            if (txt[0]) ime_key_press(txt);
        }
    }
    ime_render();
    display_lvgl_unlock();
}

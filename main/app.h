#include <stdint.h>
#include <stdbool.h>
#include "netease.h"
#include "netease_login.h"
#include "local_media.h"
#include "web_server.h"

#pragma once

typedef enum {
    SCR_HOME = 0,
    SCR_PLAYLISTS,
    SCR_TRACKS,
    SCR_KEYBOARD,
    SCR_NOW,
    SCR_SETTINGS,
    SCR_INFO,
    SCR_PORTAL,
    SCR_LOCAL,
    SCR_WEB,
} screen_t;

typedef enum {
    HOME_LIKED = 0,
    HOME_PLAYLISTS,
    HOME_DAILY,
    HOME_SEARCH,
    HOME_LOCAL,
    HOME_NOW,
    HOME_SETTINGS,
    HOME_COUNT,
} home_item_t;

typedef enum {
    SET_QUALITY = 0,
    SET_VOLUME,
    SET_BRIGHTNESS,
    SET_WIFI,
    SET_WEB,
    SET_ACCOUNT,
    SET_DOWNLOAD,
    SET_LOGOUT,
    SET_INFO,
    SET_COUNT,
} setting_item_t;

#define LIST_VISIBLE 6
#define PLAYER_VERSION "3.2"
#define COLOR_TEST_COUNT 8

typedef struct {
    screen_t screen;
    screen_t back_screen;
    screen_t tracks_back;
    screen_t portal_back;

    int home_sel, home_top;
    int pl_sel, pl_top;
    int tr_sel, tr_top;
    int set_sel, set_top;
    int kb_row, kb_col;
    char query[64];

    ne_playlist_t *playlists;
    int n_playlists;
    ne_track_t *tracks;
    int n_tracks;
    int track_total;
    char tracks_title[80];

    ne_account_t account;
    bool account_ok;
    int64_t *liked;
    int n_liked;

    ne_track_t *queue;
    int n_queue;
    int q_index;
    local_file_t *local_files;
    int n_local;
    int local_sel;
    int local_top;
    int local_index;
    bool local_mode;

    int quality;
    int volume;
    int brightness;

    bool loading;
    char loading_text[32];
    uint32_t load_seq;

    char toast[80];
    int64_t toast_until_ms;
    bool vol_overlay;
    bool logout_confirm;
    bool logout_selected;
    int logout_hold_pct;
    int64_t logout_hold_start;
    int64_t vol_until_ms;

    /* Full-screen RGB calibration test: one color every 2 seconds. */
    bool color_test;
    int color_idx;
    int64_t color_next_ms;

    uint32_t tick;
    bool dirty;
    bool meta_pending;
    bool meta_cover_pending;
    int64_t meta_due_ms;
    bool portal;
    bool otg_prompt;
    bool otg_active;
    bool otg_dismissed;
    int otg_sel;
    char portal_ssid[33];
    char portal_pass[16];
    char web_code[WEB_CODE_SIZE];
    int64_t web_until_ms;
    char web_qr_key[NE_QR_KEY_SIZE];
    int web_qr_status;
} app_state_t;


typedef enum {
    APP_DBG_PLAY_INDEX = 0,
    APP_DBG_PLAY_ID,
    APP_DBG_SCREEN,
    APP_DBG_SELECT,
    APP_DBG_PORTAL_START,
    APP_DBG_PORTAL_STOP,
    APP_DBG_LOGOUT_SHOW,
    APP_DBG_LOGOUT_CANCEL,
    APP_DBG_LOGOUT_CONFIRM,
    APP_DBG_LYRICS,
    APP_DBG_COVER,
    APP_DBG_QUALITY,
    APP_DBG_OTG_START,
    APP_DBG_OTG_STOP,
    APP_DBG_OTG_PROMPT,
    APP_DBG_COLOR_TEST,
    APP_DBG_STATUS,
} app_debug_cmd_type_t;

typedef struct {
    int type;
    int index;
    int arg;
    int64_t id;
    char cover[256];
} app_debug_cmd_t;

bool app_debug_send(const app_debug_cmd_t *cmd);
void app_debug_print_status(void);

void app_run(void);
bool app_get_account_info(char *nickname, size_t nickname_len, int64_t *uid, int *vip_type);

/* Called by the LVGL keyboard screen. */
void app_ui_search(const char *text);
void app_ui_back(void);

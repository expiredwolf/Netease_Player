#include "debug_shell.h"
#include "app.h"
#include "input.h"
#include "audio_player.h"
#include "wifi_manager.h"
#include "sd_card.h"
#include "board.h"
#include "config_store.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdint.h>
#include <sys/stat.h>
#include <dirent.h>

static const char *TAG = "dbg";
static bool s_started;
static volatile bool s_mon_run;
static TaskHandle_t s_mon_task;
static int s_mon_ms = 1000;

static void monitor_task(void *arg)
{
    (void)arg;
    while (s_mon_run) {
        app_debug_print_status();
        vTaskDelay(pdMS_TO_TICKS(s_mon_ms));
    }
    s_mon_task = NULL;
    vTaskDelete(NULL);
}

static const char *task_state_name(eTaskState st)
{
    switch (st) {
        case eRunning: return "RUN";
        case eReady: return "READY";
        case eBlocked: return "BLOCK";
        case eSuspended: return "SUSP";
        case eDeleted: return "DEL";
        default: return "?";
    }
}

static bool parse_key(const char *name, input_key_t *key)
{
    static const struct { const char *name; input_key_t key; } map[] = {
        {"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT},
        {"right", KEY_RIGHT}, {"center", KEY_CENTER}, {"back", KEY_BACK},
        {"prev", KEY_PREV}, {"play", KEY_PLAY}, {"next", KEY_NEXT},
        {"fav", KEY_FAV},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(name, map[i].name) == 0) {
            *key = map[i].key;
            return true;
        }
    }
    return false;
}

static void send_key(input_key_t key, input_action_t action)
{
    input_event_t ev = {.key = key, .action = action, .time_ms = esp_timer_get_time() / 1000};
    if (xQueueSend(input_get_queue(), &ev, pdMS_TO_TICKS(20)) != pdPASS) {
        printf("key queue full\r\n");
    }
}

static void tap_key(input_key_t key)
{
    send_key(key, INPUT_PRESS);
    vTaskDelay(pdMS_TO_TICKS(45));
    send_key(key, INPUT_RELEASE);
}

static bool send_debug(const app_debug_cmd_t *cmd)
{
    bool ok = app_debug_send(cmd);
    if (!ok) printf("debug queue full\r\n");
    return ok;
}

static void cmd_key(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: key <up|down|left|right|center|back|play|next|prev|fav> [tap|press|release|repeat|hold] [ms]\r\n");
        return;
    }
    input_key_t key;
    if (!parse_key(argv[1], &key)) {
        printf("unknown key\r\n");
        return;
    }
    const char *act = argc >= 3 ? argv[2] : "tap";
    if (strcasecmp(act, "press") == 0) {
        send_key(key, INPUT_PRESS);
    } else if (strcasecmp(act, "release") == 0) {
        send_key(key, INPUT_RELEASE);
    } else if (strcasecmp(act, "repeat") == 0) {
        send_key(key, INPUT_REPEAT);
    } else if (strcasecmp(act, "hold") == 0) {
        int ms = argc >= 4 ? atoi(argv[3]) : 1600;
        if (ms < 50) ms = 50;
        send_key(key, INPUT_PRESS);
        vTaskDelay(pdMS_TO_TICKS(ms));
        send_key(key, INPUT_RELEASE);
        printf("held %s for %d ms\r\n", argv[1], ms);
    } else {
        tap_key(key);
    }
    printf("key %s %s\r\n", argv[1], act);
}

static void cmd_keys(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: keys <key> <key> ...\r\n");
        return;
    }
    for (int i = 1; i < argc; i++) {
        input_key_t key;
        if (parse_key(argv[i], &key)) {
            tap_key(key);
            printf("tap %s\r\n", argv[i]);
            vTaskDelay(pdMS_TO_TICKS(90));
        } else {
            printf("skip unknown key %s\r\n", argv[i]);
        }
    }
}

static bool parse_screen(const char *name, int *screen)
{
    static const struct { const char *name; screen_t screen; } map[] = {
        {"home", SCR_HOME}, {"playlists", SCR_PLAYLISTS}, {"tracks", SCR_TRACKS},
        {"keyboard", SCR_KEYBOARD}, {"now", SCR_NOW}, {"settings", SCR_SETTINGS},
        {"info", SCR_INFO}, {"portal", SCR_PORTAL}, {"local", SCR_LOCAL},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(name, map[i].name) == 0) {
            *screen = (int)map[i].screen;
            return true;
        }
    }
    return false;
}

static void cmd_screen(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: screen <home|playlists|tracks|keyboard|now|settings|info|portal|local>\r\n");
        return;
    }
    int sc;
    if (!parse_screen(argv[1], &sc)) {
        printf("unknown screen\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_SCREEN, .index = sc};
    send_debug(&c);
    printf("screen -> %s\r\n", argv[1]);
}

static void cmd_select(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: select <index>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_SELECT, .index = atoi(argv[1])};
    send_debug(&c);
    printf("select -> %d\r\n", c.index);
}

static void cmd_now(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: now <song_id> [cover_url]\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_PLAY_ID, .id = atoll(argv[1])};
    if (argc >= 3) snprintf(c.cover, sizeof(c.cover), "%s", argv[2]);
    if (send_debug(&c)) printf("now queued: id=%lld cover=%s\r\n",
                               (long long)c.id, c.cover[0] ? c.cover : "(none)");
}

static void cmd_playidx(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: playidx <index>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_PLAY_INDEX, .index = atoi(argv[1])};
    send_debug(&c);
    printf("playidx -> %d\r\n", c.index);
}

static void cmd_lyrics(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: lyrics <song_id>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_LYRICS, .id = atoll(argv[1])};
    send_debug(&c);
    printf("lyrics queued: %lld\r\n", (long long)c.id);
}

static void cmd_cover(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: cover <url>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_COVER};
    snprintf(c.cover, sizeof(c.cover), "%s", argv[1]);
    send_debug(&c);
    printf("cover queued\r\n");
}

static void cmd_portal(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: portal <start|stop>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_PORTAL_START};
    if (strcasecmp(argv[1], "stop") == 0) c.type = APP_DBG_PORTAL_STOP;
    send_debug(&c);
    printf("portal %s queued\r\n", argv[1]);
}

static void cmd_otg(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: otg <start|stop|prompt>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_OTG_START};
    if (strcasecmp(argv[1], "stop") == 0) c.type = APP_DBG_OTG_STOP;
    else if (strcasecmp(argv[1], "prompt") == 0) c.type = APP_DBG_OTG_PROMPT;
    send_debug(&c);
    printf("otg %s queued\r\n", argv[1]);
}

static void cmd_colortest(int argc, char **argv)
{
    int start = 1;
    if (argc >= 2 && strcasecmp(argv[1], "stop") == 0) start = 0;
    app_debug_cmd_t c = {.type = APP_DBG_COLOR_TEST, .arg = start};
    send_debug(&c);
    printf("colortest %s queued\r\n", start ? "start" : "stop");
}

static void cmd_logout(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: logout <show|cancel|clear>\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_LOGOUT_SHOW};
    if (strcasecmp(argv[1], "cancel") == 0) c.type = APP_DBG_LOGOUT_CANCEL;
    else if (strcasecmp(argv[1], "clear") == 0) c.type = APP_DBG_LOGOUT_CONFIRM;
    send_debug(&c);
    printf("logout %s queued\r\n", argv[1]);
}

static void cmd_player(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: player <pause|resume|stop|volume N|playid ID>\r\n");
        return;
    }
    if (strcasecmp(argv[1], "pause") == 0 || strcasecmp(argv[1], "resume") == 0) {
        player_toggle_pause();
    } else if (strcasecmp(argv[1], "stop") == 0) {
        player_stop();
    } else if (strcasecmp(argv[1], "volume") == 0 && argc >= 3) {
        player_set_volume(atoi(argv[2]));
    } else if (strcasecmp(argv[1], "playid") == 0 && argc >= 3) {
        player_play(atoll(argv[2]), 0, config_get_quality());
    } else {
        printf("unknown player command\r\n");
        return;
    }
    printf("player %s ok\r\n", argv[1]);
}

static void cmd_tasks(void)
{
    TaskStatus_t tasks[24];
    UBaseType_t n = uxTaskGetSystemState(tasks, 24, NULL);
    printf("tasks=%u\r\n", (unsigned)n);
    for (UBaseType_t i = 0; i < n; i++) {
        printf("  %-16s %-5s pri=%u hwm=%u\r\n",
               tasks[i].pcTaskName, task_state_name(tasks[i].eCurrentState),
               (unsigned)tasks[i].uxCurrentPriority,
               (unsigned)tasks[i].usStackHighWaterMark);
    }
}

static void cmd_heap(void)
{
    printf("heap internal free=%u min=%u largest=%u\r\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    printf("psram free=%u min=%u largest=%u\r\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

static void cmd_wifi(void)
{
    printf("wifi connected=%d portal=%d ip=%s ssid=%s rssi=%d saved=%d\r\n",
           wifi_manager_connected() ? 1 : 0,
           wifi_manager_portal_active() ? 1 : 0, wifi_manager_ip(),
           wifi_manager_ssid(), wifi_manager_rssi(), wifi_manager_saved_count());
    printf("portal ssid=%s pass=%s\r\n",
           wifi_manager_ap_ssid(), wifi_manager_ap_pass());
}

static void cmd_sd(void)
{
    printf("sd mounted=%d free=%llu bytes\r\n", sd_card_is_mounted() ? 1 : 0,
           (unsigned long long)sd_card_free_bytes());
}

static void cmd_quality(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: quality <0..4> (0 standard, 1 exhigh, 2 lossless, 3 jyeffect, 4 jymaster)\r\n");
        return;
    }
    app_debug_cmd_t c = {.type = APP_DBG_QUALITY, .index = atoi(argv[1])};
    send_debug(&c);
    printf("quality -> %d\r\n", c.index);
}

static void cmd_monitor(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: monitor <on|off> [interval_ms]\r\n");
        return;
    }
    if (strcasecmp(argv[1], "off") == 0) {
        s_mon_run = false;
        printf("monitor off\r\n");
        return;
    }
    s_mon_ms = argc >= 3 ? atoi(argv[2]) : 1000;
    if (s_mon_ms < 200) s_mon_ms = 200;
    if (s_mon_ms > 10000) s_mon_ms = 10000;
    s_mon_run = true;
    if (!s_mon_task) {
        if (xTaskCreatePinnedToCore(monitor_task, "dbg_mon", 4096, NULL, 2,
                                    &s_mon_task, 0) != pdPASS) {
            s_mon_task = NULL;
            s_mon_run = false;
            printf("monitor task create failed\r\n");
            return;
        }
    }
    printf("monitor on %d ms\r\n", s_mon_ms);
}

static void cmd_putraw(int argc, char **argv)
{
    if (argc < 3) {
        printf("putraw is disabled; use putb64 (base64 text lines)\r\n");
        return;
    }
    if (!sd_card_is_mounted()) {
        printf("SD not mounted\r\n");
        return;
    }
    char path[320];
    if (argv[1][0] == '/') snprintf(path, sizeof(path), "%s", argv[1]);
    else snprintf(path, sizeof(path), "%s/%s", SD_MOUNT_POINT, argv[1]);
    if (strncmp(path, SD_MOUNT_POINT "/", strlen(SD_MOUNT_POINT) + 1) != 0) {
        printf("path must be under %s\r\n", SD_MOUNT_POINT);
        return;
    }
    long long size = atoll(argv[2]);
    long long offset = argc >= 5 ? atoll(argv[4]) : 0;
    if (size < 0 || size > (200LL * 1024 * 1024) ||
        offset < 0 || offset > size) {
        printf("bad size/offset\r\n");
        return;
    }
    uint32_t expect = 0;
    bool have_expect = argc >= 4 && strcasecmp(argv[3], "-") != 0;
    if (have_expect) expect = (uint32_t)strtoul(argv[3], NULL, 16);

    FILE *f = fopen(path, offset > 0 ? "r+b" : "wb");
    if (!f) {
        printf("open failed: %s\r\n", path);
        return;
    }
    if (offset > 0 && fseek(f, (long)offset, SEEK_SET) != 0) {
        fclose(f);
        printf("seek failed\r\n");
        return;
    }
    uint8_t *buf = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        fclose(f);
        printf("no buffer\r\n");
        return;
    }
    printf("READY %lld\r\n", size);
    fflush(stdout);
    uint32_t crc = 0;
    long long remain = size;
    long long done = 0;
    long long next_log = 256 * 1024;
    while (remain > 0) {
        size_t want = remain > 8192 ? 8192 : (size_t)remain;
        size_t got = fread(buf, 1, want, stdin);
        if (!got) {
            printf("ERR short read at %lld\r\n", done);
            break;
        }
        if (fwrite(buf, 1, got, f) != got) {
            printf("ERR SD write at %lld\r\n", done);
            break;
        }
        crc = esp_rom_crc32_le(crc, buf, got);
        done += got;
        remain -= got;
        if (done >= next_log) {
            printf("... %lld/%lld\r\n", done, size);
            fflush(stdout);
            next_log += 256 * 1024;
        }
    }
    fflush(f);
    fclose(f);
    heap_caps_free(buf);
    if (remain == 0) {
        printf("OK %lld bytes crc=%08x%s\r\n", done, (unsigned)crc,
               have_expect ? ((crc == expect) ? " MATCH" : " MISMATCH") : "");
    } else {
        printf("FAILED %lld/%lld\r\n", done, size);
    }
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t b64_decode(const char *in, uint8_t *out, size_t out_cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (const char *p = in; *p && o < out_cap; p++) {
        if (*p == '=') break;
        int v = b64_val(*p);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    return o;
}

static int raw_readline(char *buf, size_t cap, TickType_t idle_ticks)
{
    size_t n = 0;
    TickType_t last = xTaskGetTickCount();
    while (n + 1 < cap) {
        char c;
        int r = usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(50));
        if (r <= 0) {
            if ((xTaskGetTickCount() - last) >= idle_ticks) return -1;
            continue;
        }
        last = xTaskGetTickCount();
        if (c == '\r') continue;
        if (c == '\n') break;
        buf[n++] = c;
    }
    buf[n] = 0;
    return (int)n;
}

static void cmd_putb64(int argc, char **argv)
{
    printf("putb64 disabled on UART console; use USB-OTG/SD reader\r\n");
    return;
    if (argc < 3) {
        printf("usage: putb64 <path> <size> [crc32hex]\r\n");
        return;
    }
    if (!sd_card_is_mounted()) {
        printf("SD not mounted\r\n");
        return;
    }
    char path[320];
    if (argv[1][0] == '/') snprintf(path, sizeof(path), "%s", argv[1]);
    else snprintf(path, sizeof(path), "%s/%s", SD_MOUNT_POINT, argv[1]);
    if (strncmp(path, SD_MOUNT_POINT "/", strlen(SD_MOUNT_POINT) + 1) != 0) {
        printf("path must be under %s\r\n", SD_MOUNT_POINT);
        return;
    }
    long long size = atoll(argv[2]);
    long long offset = argc >= 5 ? atoll(argv[4]) : 0;
    if (size < 0 || size > (200LL * 1024 * 1024) ||
        offset < 0 || offset > size) {
        printf("bad size/offset\r\n");
        return;
    }
    uint32_t expect = 0;
    bool have_expect = argc >= 4 && strcasecmp(argv[3], "-") != 0;
    if (have_expect) expect = (uint32_t)strtoul(argv[3], NULL, 16);

    FILE *f = fopen(path, offset > 0 ? "r+b" : "wb");
    if (!f) {
        printf("open failed: %s\r\n", path);
        return;
    }
    if (offset > 0 && fseek(f, (long)offset, SEEK_SET) != 0) {
        fclose(f);
        printf("seek failed\r\n");
        return;
    }
    bool drv_owned = false;
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t dcfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        dcfg.rx_buffer_size = 8192;
        dcfg.tx_buffer_size = 2048;
        if (usb_serial_jtag_driver_install(&dcfg) == ESP_OK) drv_owned = true;
    }
    if (usb_serial_jtag_is_driver_installed()) usb_serial_jtag_vfs_use_driver();
    printf("READY %lld\r\n", size);
    fflush(stdout);

    char line[512];
    uint8_t out[384];
    uint32_t crc = 0;
    long long done = offset;
    int line_count = 0;
    while (done < size) {
        int rl = raw_readline(line, sizeof(line), pdMS_TO_TICKS(30000));
        if (rl < 0) break;
        size_t n = b64_decode(line, out, sizeof(out));
        if (!n) continue;
        if (done + (long long)n > size) n = (size_t)(size - done);
        if (fwrite(out, 1, n, f) != n) {
            printf("ERR SD write at %lld\r\n", done);
            break;
        }
        crc = esp_rom_crc32_le(crc, out, n);
        done += n;
        line_count++;
    }
    fflush(f);
    fclose(f);
    if (done == size) {
        printf("OK %lld bytes crc=%08x%s\r\n", done, (unsigned)crc,
               have_expect ? ((crc == expect) ? " MATCH" : " MISMATCH") : "");
    } else {
        printf("FAILED %lld/%lld\r\n", done, size);
    }
    fflush(stdout);
    if (usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(2000));
        usb_serial_jtag_vfs_use_nonblocking();
        if (drv_owned) usb_serial_jtag_driver_uninstall();
    }
}

static void cmd_ls(int argc, char **argv)
{
    const char *path = argc >= 2 ? argv[1] : SD_MOUNT_POINT;
    DIR *d = opendir(path);
    if (!d) {
        printf("opendir failed: %s\r\n", path);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            printf("%10lld  %s%s\r\n", (long long)st.st_size, e->d_name,
                   S_ISDIR(st.st_mode) ? "/" : "");
        } else {
            printf("          %s\r\n", e->d_name);
        }
    }
    closedir(d);
}

static void cmd_help(void)
{
    printf("\r\n=== serial debug ===\r\n");
    printf("status                 app/player/wifi/sd/memory snapshot\r\n");
    printf("monitor on|off [ms]    periodic status to serial\r\n");
    printf("quality <0..4>         standard/exhigh/lossless/jyeffect/jymaster\r\n");
    printf("key  <name> [tap|press|release|repeat|hold] [ms]\r\n");
    printf("keys <k1> <k2> ...      tap several keys\r\n");
    printf("screen <name>          force screen\r\n");
    printf("select <index>         move selection on current screen\r\n");
    printf("now <song_id> [cover]  reproduce online playback + now page\r\n");
    printf("playidx <index>        play current track list entry\r\n");
    printf("player pause|resume|stop|volume N|playid ID\r\n");
    printf("lyrics <song_id>       fetch/parse online lyrics\r\n");
    printf("cover <url>            fetch PNG/JPEG cover\r\n");
    printf("portal start|stop      provisioning AP test\r\n");
    printf("otg start|stop        expose SD as USB Mass Storage\r\n");
    printf("colortest start|stop  full-screen RGB test, 2 s per color\r\n");
    printf("logout show|cancel|clear\r\n");
    printf("putb64 <path> <size> [crc] base64 upload (lines after READY)\r\n");
    printf("ls [path]              list SD directory\r\n");
    printf("wifi | sd | heap | tasks | reboot | help\r\n");
    printf("keys: up down left right center back play next prev fav\r\n");
    printf("screens: home playlists tracks keyboard now settings info portal local\r\n");
}

static void debug_task(void *arg)
{
    (void)arg;
    char line[384];
    printf("\r\nserial debug ready. type 'help'\r\n> ");
    fflush(stdout);
    for (;;) {
        if (!fgets(line, sizeof(line), stdin)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        char *save = NULL;
        char *argv[12];
        int argc = 0;
        for (char *p = strtok_r(line, " \t", &save); p && argc < 12;
             p = strtok_r(NULL, " \t", &save)) {
            argv[argc++] = p;
        }
        if (argc == 0) {
            printf("> ");
            fflush(stdout);
            continue;
        }
        const char *cmd = argv[0];
        if (strcasecmp(cmd, "help") == 0) {
            cmd_help();
        } else if (strcasecmp(cmd, "status") == 0) {
            app_debug_print_status();
        } else if (strcasecmp(cmd, "quality") == 0) {
            cmd_quality(argc, argv);
        } else if (strcasecmp(cmd, "monitor") == 0) {
            cmd_monitor(argc, argv);
        } else if (strcasecmp(cmd, "key") == 0) {
            cmd_key(argc, argv);
        } else if (strcasecmp(cmd, "keys") == 0) {
            cmd_keys(argc, argv);
        } else if (strcasecmp(cmd, "screen") == 0) {
            cmd_screen(argc, argv);
        } else if (strcasecmp(cmd, "select") == 0) {
            cmd_select(argc, argv);
        } else if (strcasecmp(cmd, "now") == 0) {
            cmd_now(argc, argv);
        } else if (strcasecmp(cmd, "playidx") == 0) {
            cmd_playidx(argc, argv);
        } else if (strcasecmp(cmd, "player") == 0) {
            cmd_player(argc, argv);
        } else if (strcasecmp(cmd, "lyrics") == 0) {
            cmd_lyrics(argc, argv);
        } else if (strcasecmp(cmd, "cover") == 0) {
            cmd_cover(argc, argv);
        } else if (strcasecmp(cmd, "otg") == 0) {
            cmd_otg(argc, argv);
        } else if (strcasecmp(cmd, "colortest") == 0) {
            cmd_colortest(argc, argv);
        } else if (strcasecmp(cmd, "portal") == 0) {
            cmd_portal(argc, argv);
        } else if (strcasecmp(cmd, "logout") == 0) {
            cmd_logout(argc, argv);
        } else if (strcasecmp(cmd, "wifi") == 0) {
            cmd_wifi();
        } else if (strcasecmp(cmd, "putb64") == 0) {
            cmd_putb64(argc, argv);
        } else if (strcasecmp(cmd, "putraw") == 0) {
            cmd_putraw(argc, argv);
        } else if (strcasecmp(cmd, "ls") == 0) {
            cmd_ls(argc, argv);
        } else if (strcasecmp(cmd, "sd") == 0) {
            cmd_sd();
        } else if (strcasecmp(cmd, "heap") == 0) {
            cmd_heap();
        } else if (strcasecmp(cmd, "tasks") == 0) {
            cmd_tasks();
        } else if (strcasecmp(cmd, "reboot") == 0) {
            printf("rebooting...\r\n");
            fflush(stdout);
            esp_restart();
        } else {
            printf("unknown command: %s (type help)\r\n", cmd);
        }
        printf("> ");
        fflush(stdout);
    }
}

void debug_shell_start(void)
{
    if (s_started) return;
    s_started = true;
    if (xTaskCreatePinnedToCore(debug_task, "debug", 8192, NULL, 2, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "debug task create failed");
    } else {
        ESP_LOGI(TAG, "serial debug shell on UART0 (COM5)");
    }
}

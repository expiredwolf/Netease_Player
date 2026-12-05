#include "config_store.h"
#include "board.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>

static const char *TAG = "config";
static const char *NS = "cfg";

/* Embedded at build time from main/cookie.txt. */
extern const uint8_t cookie_txt_start[] asm("_binary_cookie_txt_start");
extern const uint8_t cookie_txt_end[]   asm("_binary_cookie_txt_end");

static char s_cookie[COOKIE_MAX_LEN];

static const char *quality_names[] = {"标准", "极高", "无损", "Hi-Res", "母带"};
static const char *quality_levels[] = {"standard", "exhigh", "lossless", "hires", "jymaster"};

esp_err_t config_store_init(void)
{
    return ESP_OK;
}

static esp_err_t get_str(const char *key, char *out, size_t out_len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    size_t len = out_len;
    err = nvs_get_str(h, key, out, &len);
    nvs_close(h);
    if (err != ESP_OK) out[0] = 0;
    return err;
}

/* NVS blob holding up to eight Wi-Fi credentials in most-recent-first
 * order.  The old single-network keys are migrated on first read. */
#define WIFI_LIST_KEY    "wifi_list"
#define WIFI_LIST_MAGIC  0x5749  /* "WI" */
#define WIFI_LIST_VERSION 1

typedef struct {
    uint16_t magic;
    uint8_t version;
    uint8_t count;
    wifi_network_t nets[WIFI_MAX_NETWORKS];
} wifi_list_t;

static void wifi_list_sanitize(wifi_list_t *list)
{
    if (list->count > WIFI_MAX_NETWORKS) list->count = WIFI_MAX_NETWORKS;
    for (int i = 0; i < list->count; i++) {
        list->nets[i].ssid[WIFI_SSID_LEN - 1] = 0;
        list->nets[i].pass[WIFI_PASS_LEN - 1] = 0;
    }
}

static esp_err_t load_wifi_list(wifi_list_t *list)
{
    memset(list, 0, sizeof(*list));
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(*list);
        esp_err_t err = nvs_get_blob(h, WIFI_LIST_KEY, list, &len);
        nvs_close(h);
        if (err == ESP_OK && len >= sizeof(uint32_t) &&
            list->magic == WIFI_LIST_MAGIC && list->version == WIFI_LIST_VERSION) {
            wifi_list_sanitize(list);
            return ESP_OK;
        }
    }

    /* Migrate the legacy single network from older firmware. */
    memset(list, 0, sizeof(*list));
    list->magic = WIFI_LIST_MAGIC;
    list->version = WIFI_LIST_VERSION;
    char ssid[WIFI_SSID_LEN] = {0};
    char pass[WIFI_PASS_LEN] = {0};
    get_str("wifi_ssid", ssid, sizeof(ssid));
    get_str("wifi_pass", pass, sizeof(pass));
    if (ssid[0]) {
        snprintf(list->nets[0].ssid, sizeof(list->nets[0].ssid), "%s", ssid);
        snprintf(list->nets[0].pass, sizeof(list->nets[0].pass), "%s", pass);
        list->count = 1;
    }
    return list->count ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t save_wifi_list(const wifi_list_t *list)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, WIFI_LIST_KEY, list, sizeof(*list));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

int config_get_wifi_networks(wifi_network_t *out, int max)
{
    if (!out || max <= 0) return 0;
    wifi_list_t list;
    if (load_wifi_list(&list) != ESP_OK) return 0;
    int n = list.count;
    if (n > max) n = max;
    memcpy(out, list.nets, (size_t)n * sizeof(wifi_network_t));
    return n;
}

esp_err_t config_add_wifi_network(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    wifi_list_t list;
    load_wifi_list(&list);

    int found = -1;
    for (int i = 0; i < list.count; i++) {
        if (strcmp(list.nets[i].ssid, ssid) == 0) {
            found = i;
            break;
        }
    }
    if (found >= 0) {
        snprintf(list.nets[found].pass, sizeof(list.nets[found].pass), "%s", pass ? pass : "");
        if (found > 0) {
            wifi_network_t tmp = list.nets[found];
            memmove(&list.nets[1], &list.nets[0], (size_t)found * sizeof(wifi_network_t));
            list.nets[0] = tmp;
        }
    } else {
        int last = list.count < WIFI_MAX_NETWORKS ? list.count : WIFI_MAX_NETWORKS - 1;
        if (list.count < WIFI_MAX_NETWORKS) list.count++;
        for (int i = last; i > 0; i--) list.nets[i] = list.nets[i - 1];
        memset(&list.nets[0], 0, sizeof(list.nets[0]));
        snprintf(list.nets[0].ssid, sizeof(list.nets[0].ssid), "%s", ssid);
        snprintf(list.nets[0].pass, sizeof(list.nets[0].pass), "%s", pass ? pass : "");
    }
    list.magic = WIFI_LIST_MAGIC;
    list.version = WIFI_LIST_VERSION;
    wifi_list_sanitize(&list);
    return save_wifi_list(&list);
}

esp_err_t config_mark_wifi_connected(const char *ssid)
{
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    wifi_list_t list;
    if (load_wifi_list(&list) != ESP_OK) return ESP_ERR_NOT_FOUND;
    for (int i = 0; i < list.count; i++) {
        if (strcmp(list.nets[i].ssid, ssid) == 0) {
            if (i == 0) return ESP_OK;  /* already most recent */
            wifi_network_t tmp = list.nets[i];
            memmove(&list.nets[1], &list.nets[0], (size_t)i * sizeof(wifi_network_t));
            list.nets[0] = tmp;
            return save_wifi_list(&list);
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t config_remove_wifi_network(const char *ssid)
{
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    wifi_list_t list;
    if (load_wifi_list(&list) != ESP_OK) return ESP_ERR_NOT_FOUND;
    for (int i = 0; i < list.count; i++) {
        if (strcmp(list.nets[i].ssid, ssid) == 0) {
            if (i + 1 < list.count) {
                memmove(&list.nets[i], &list.nets[i + 1],
                        (size_t)(list.count - i - 1) * sizeof(wifi_network_t));
            }
            list.count--;
            memset(&list.nets[list.count], 0, sizeof(list.nets[0]));
            return save_wifi_list(&list);
        }
    }
    return ESP_ERR_NOT_FOUND;
}

bool config_get_wifi(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    if (!ssid || !pass) return false;
    wifi_network_t net[1];
    int n = config_get_wifi_networks(net, 1);
    if (n <= 0) {
        ssid[0] = 0;
        pass[0] = 0;
        return false;
    }
    snprintf(ssid, ssid_len, "%s", net[0].ssid);
    snprintf(pass, pass_len, "%s", net[0].pass);
    return true;
}

esp_err_t config_set_wifi(const char *ssid, const char *pass)
{
    return config_add_wifi_network(ssid, pass);
}

/* Normalise "k=v; k2=v2" / line separated cookie text into a single header. */
static void normalise_cookie(const char *in, char *out, size_t out_len)
{
    size_t o = 0;
    bool pending_space = false;
    while (*in && o + 1 < out_len) {
        char c = *in++;
        if (c == '\r' || c == '\n') c = ';';
        if (c == ';') {
            pending_space = true;
            continue;
        }
        if (c == ' ' || c == '\t') {
            if (o == 0) continue;
            continue;
        }
        if (pending_space && o > 0) {
            if (o + 2 < out_len) {
                out[o++] = ';';
                out[o++] = ' ';
            }
            pending_space = false;
        }
        out[o++] = c;
    }
    out[o] = 0;
}

void config_cookie_normalize(const char *in, char *out, size_t out_len)
{
    normalise_cookie(in ? in : "", out, out_len);
}

const char *config_get_cookie(void)
{
    nvs_handle_t h;
    uint8_t off = 0;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "cookie_off", &off);
        nvs_close(h);
    }
    if (off) {
        s_cookie[0] = 0;
        return s_cookie;
    }
    char tmp[COOKIE_MAX_LEN];
    tmp[0] = 0;
    get_str("cookie", tmp, sizeof(tmp));
    if (tmp[0] == 0) {
        size_t len = (size_t)(cookie_txt_end - cookie_txt_start);
        if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
        memcpy(tmp, cookie_txt_start, len);
        tmp[len] = 0;
    }
    /* Drop a possible BOM / "Cookie:" prefix. */
    char *p = tmp;
    if ((uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) p += 3;
    if (strncasecmp(p, "Cookie:", 7) == 0) p += 7;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    normalise_cookie(p, s_cookie, sizeof(s_cookie));
    return s_cookie;
}

esp_err_t config_set_cookie(const char *cookie)
{
    char normal[COOKIE_MAX_LEN];
    config_cookie_normalize(cookie, normal, sizeof(normal));
    if (!normal[0]) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, "cookie", normal);
    if (err == ESP_OK) err = nvs_set_u8(h, "cookie_off", 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t config_clear_cookie(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(h, "cookie");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_set_u8(h, "cookie_off", 1);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) s_cookie[0] = 0;
    return err;
}

int config_get_int(const char *key, int def)
{
    nvs_handle_t h;
    int32_t v = def;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i32(h, key, &v);
        nvs_close(h);
    }
    return (int)v;
}

void config_set_int(const char *key, int value)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, key, (int32_t)value);
        nvs_commit(h);
        nvs_close(h);
    }
}

esp_err_t config_set_str(const char *key, const char *value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, value ? value : "");
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

int config_get_volume(void)
{
    int v = config_get_int("volume", AUDIO_DEFAULT_VOLUME);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return v;
}

void config_set_volume(int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    config_set_int("volume", volume);
}

int config_get_quality(void)
{
    int q = config_get_int("quality", AUDIO_LEVEL_DEFAULT);
    if (q < 0) q = 0;
    if (q > 4) q = 4;
    return q;
}

void config_set_quality(int quality)
{
    if (quality < 0) quality = 0;
    if (quality > 4) quality = 4;
    config_set_int("quality", quality);
    ESP_LOGI(TAG, "quality -> %s", quality_levels[quality]);
}

const char *config_quality_name(int quality)
{
    if (quality < 0 || quality > 4) quality = 0;
    return quality_names[quality];
}

const char *config_quality_level(int quality)
{
    if (quality < 0 || quality > 4) quality = 0;
    return quality_levels[quality];
}

#include "wifi_manager.h"
#include "config_store.h"
#include "portal.h"
#include "web_access.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <sys/time.h>

static const char *TAG = "wifi";
static EventGroupHandle_t s_events;
#define BIT_CONNECTED BIT0
#define BIT_FAIL      BIT1

static atomic_bool s_portal;
static bool s_connecting = false;
static bool s_attempt_active = false;
static bool s_wifi_started = false;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static char s_ip[16] = "0.0.0.0";
static char s_ssid[WIFI_SSID_LEN];
static char s_ap_ssid[33];
static char s_ap_pass[13];
static char s_attempt_ssid[WIFI_SSID_LEN];
static int s_attempt_index;
static int s_attempt_total;
static bool s_sntp_started = false;
static volatile bool s_time_synced = false;
static SemaphoreHandle_t s_connect_mutex;
static TaskHandle_t s_reconnect_task;
static wifi_progress_cb_t s_progress_cb;

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static void fill_sta_config(wifi_config_t *wc, const char *ssid, const char *pass)
{
    memset(wc, 0, sizeof(*wc));
    size_t n = strlen(ssid);
    if (n > sizeof(wc->sta.ssid)) n = sizeof(wc->sta.ssid);
    memcpy(wc->sta.ssid, ssid, n);
    n = pass ? strlen(pass) : 0;
    if (n > sizeof(wc->sta.password)) n = sizeof(wc->sta.password);
    if (n) memcpy(wc->sta.password, pass, n);
    wc->sta.threshold.authmode = n ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc->sta.pmf_cfg.capable = true;
    wc->sta.pmf_cfg.required = false;
}

static void set_build_time(void)
{
    static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                   "Jul","Aug","Sep","Oct","Nov","Dec"};
    char mon[4];
    int day, year;
    if (sscanf(__DATE__, "%3s %d %d", mon, &day, &year) != 3) return;
    int m = 0;
    for (int i = 0; i < 12; i++) if (strcmp(mon, months[i]) == 0) m = i;
    struct tm tm = {0};
    tm.tm_year = year - 1900;
    tm.tm_mon = m;
    tm.tm_mday = day;
    tm.tm_hour = 12;
    setenv("TZ", "UTC0", 1);
    tzset();
    time_t t = mktime(&tm);
    struct timeval tv = {.tv_sec = t, .tv_usec = 0};
    settimeofday(&tv, NULL);
    setenv("TZ", "CST-8", 1);
    tzset();
    ESP_LOGI(TAG, "fallback clock set to build date");
}

static void sntp_sync_cb(struct timeval *tv)
{
    (void)tv;
    s_time_synced = true;
    ESP_LOGI(TAG, "SNTP time synchronised");
}

static void start_sntp(void)
{
    if (s_sntp_started) return;
    s_sntp_started = true;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "cn.pool.ntp.org");
    sntp_set_time_sync_notification_cb(sntp_sync_cb);
    esp_sntp_init();
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            /* Connection is always initiated explicitly by wifi_connect_all(). */
            ESP_LOGI(TAG, "STA started");
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
            xEventGroupClearBits(s_events, BIT_CONNECTED);
            s_ip[0] = 0;
            if (s_connecting) {
                if (s_attempt_active) {
                    xEventGroupSetBits(s_events, BIT_FAIL);
                }
                ESP_LOGW(TAG, "STA disconnected during attempt %d/%d (reason %d)",
                         s_attempt_index + 1, s_attempt_total, d ? d->reason : -1);
            } else if (!s_portal) {
                ESP_LOGW(TAG, "Wi-Fi link lost (reason %d), scheduling reconnect",
                         d ? d->reason : -1);
                if (s_reconnect_task) xTaskNotifyGive(s_reconnect_task);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(s_events, BIT_CONNECTED);
        xEventGroupClearBits(s_events, BIT_FAIL);
        ESP_LOGI(TAG, "got IP %s", s_ip);
        start_sntp();
    }
}

static esp_err_t wifi_connect_all(int timeout_ms)
{
    wifi_network_t nets[WIFI_MAX_NETWORKS];
    int n = config_get_wifi_networks(nets, WIFI_MAX_NETWORKS);
    if (n <= 0) {
        ESP_LOGW(TAG, "no saved Wi-Fi networks");
        return ESP_ERR_NOT_FOUND;
    }
    if (timeout_ms < 4000) timeout_ms = 4000;
    if (xSemaphoreTake(s_connect_mutex, pdMS_TO_TICKS(30000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_portal) {
        xSemaphoreGive(s_connect_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    s_connecting = true;
    s_attempt_total = n;
    esp_err_t result = ESP_ERR_TIMEOUT;

    if (!s_wifi_started) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        wifi_config_t wc;
        fill_sta_config(&wc, nets[0].ssid, nets[0].pass);
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        esp_wifi_set_ps(WIFI_PS_NONE);
        esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
            s_connecting = false;
            xSemaphoreGive(s_connect_mutex);
            return err;
        }
        s_wifi_started = true;
    } else {
        esp_wifi_set_mode(WIFI_MODE_STA);
    }

    for (int i = 0; i < n && !s_portal; i++) {
        s_attempt_index = i;
        copy_str(s_attempt_ssid, sizeof(s_attempt_ssid), nets[i].ssid);
        ESP_LOGI(TAG, "Wi-Fi %d/%d: \"%s\"", i + 1, n, nets[i].ssid);
        if (s_progress_cb) s_progress_cb(i + 1, n, nets[i].ssid);

        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(120));
        if (s_portal) break;
        xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_FAIL);

        wifi_config_t wc;
        fill_sta_config(&wc, nets[i].ssid, nets[i].pass);
        s_attempt_active = true;
        esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
        if (err == ESP_OK) err = esp_wifi_connect();
        if (err != ESP_OK) {
            s_attempt_active = false;
            ESP_LOGW(TAG, "connect request failed: %s", esp_err_to_name(err));
            continue;
        }

        EventBits_t bits = xEventGroupWaitBits(s_events, BIT_CONNECTED | BIT_FAIL,
                                                pdFALSE, pdFALSE,
                                                pdMS_TO_TICKS(timeout_ms));
        s_attempt_active = false;
        if (s_portal) break;
        if (bits & BIT_CONNECTED) {
            copy_str(s_ssid, sizeof(s_ssid), nets[i].ssid);
            config_mark_wifi_connected(nets[i].ssid);
            ESP_LOGI(TAG, "connected to \"%s\" (%s), saved order updated",
                     nets[i].ssid, s_ip);
            result = ESP_OK;
            break;
        }
        ESP_LOGW(TAG, "network \"%s\" failed/timed out, trying next", nets[i].ssid);
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    s_connecting = false;
    s_attempt_active = false;
    if (result != ESP_OK) {
        s_ssid[0] = 0;
        ESP_LOGW(TAG, "all %d saved Wi-Fi network(s) failed", n);
    }
    xSemaphoreGive(s_connect_mutex);
    return result;
}

static void wifi_reconnect_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_portal) continue;
        vTaskDelay(pdMS_TO_TICKS(1200));
        while (!s_portal && !wifi_manager_connected()) {
            esp_err_t err = wifi_connect_all(10000);
            if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) break;
            ESP_LOGW(TAG, "reconnect failed, retrying all saved networks in 15 s");
            for (int i = 0; i < 150 && !s_portal; i++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
    }
}

esp_err_t wifi_manager_init(void)
{
    s_events = xEventGroupCreate();
    s_connect_mutex = xSemaphoreCreateMutex();
    if (!s_events || !s_connect_mutex) return ESP_ERR_NO_MEM;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    (void)s_sta_netif;
    (void)s_ap_netif;

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL));

    uint8_t mac[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "NeteasePlayer-%02X%02X", mac[4], mac[5]);

    xTaskCreatePinnedToCore(wifi_reconnect_task, "wifi_reconnect", 4096, NULL, 3,
                            &s_reconnect_task, 0);

    set_build_time();
    ESP_LOGI(TAG, "AP name will be %s", s_ap_ssid);
    return ESP_OK;
}

esp_err_t wifi_manager_connect(int timeout_ms)
{
    if (s_portal) return ESP_ERR_INVALID_STATE;
    return wifi_connect_all(timeout_ms);
}

void wifi_manager_set_progress_cb(wifi_progress_cb_t cb)
{
    s_progress_cb = cb;
}

int wifi_manager_saved_count(void)
{
    wifi_network_t nets[WIFI_MAX_NETWORKS];
    return config_get_wifi_networks(nets, WIFI_MAX_NETWORKS);
}

bool wifi_manager_connected(void)
{
    return s_events && (xEventGroupGetBits(s_events) & BIT_CONNECTED);
}

bool wifi_manager_portal_active(void)
{
    return s_portal;
}

esp_err_t wifi_manager_start_portal(void)
{
    if (s_portal) return ESP_OK;
    s_portal = true;
    xEventGroupSetBits(s_events, BIT_FAIL);
    if (xSemaphoreTake(s_connect_mutex, pdMS_TO_TICKS(12000)) != pdTRUE) {
        s_portal = false;
        return ESP_ERR_TIMEOUT;
    }

    /* Start Wi-Fi before generating the PSK so the hardware RNG has RF entropy. */
    esp_err_t err = ESP_OK;
    if (!s_wifi_started) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = esp_wifi_start();
        s_wifi_started = err == ESP_OK;
    }
    if (err == ESP_OK) web_random_hex(s_ap_pass, sizeof(s_ap_pass));

    wifi_config_t ap = {0};
    copy_str((char *)ap.ap.ssid, sizeof(ap.ap.ssid), s_ap_ssid);
    ap.ap.ssid_len = strlen(s_ap_ssid);
    copy_str((char *)ap.ap.password, sizeof(ap.ap.password), s_ap_pass);
    ap.ap.channel = 6;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.pmf_cfg.required = false;

    if (err == ESP_OK) err = esp_wifi_stop();
    s_wifi_started = false;
    xEventGroupClearBits(s_events, BIT_CONNECTED | BIT_FAIL);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK) {
        err = esp_wifi_start();
        s_wifi_started = err == ESP_OK;
    }
    if (err == ESP_OK) err = portal_start(s_ap_ssid);
    xSemaphoreGive(s_connect_mutex);
    if (err != ESP_OK) wifi_manager_stop_portal();
    ESP_LOGI(TAG, "provisioning AP \"%s\" -> %s", s_ap_ssid, esp_err_to_name(err));
    return err;
}

void wifi_manager_stop_portal(void)
{
    if (!s_portal) return;
    xSemaphoreTake(s_connect_mutex, portMAX_DELAY);
    portal_stop();
    if (s_wifi_started) esp_wifi_stop();
    esp_wifi_set_mode(WIFI_MODE_STA);
    s_wifi_started = esp_wifi_start() == ESP_OK;
    if (s_wifi_started) esp_wifi_set_ps(WIFI_PS_NONE);
    s_ap_pass[0] = '\0';
    s_portal = false;
    xSemaphoreGive(s_connect_mutex);
    if (s_reconnect_task) xTaskNotifyGive(s_reconnect_task);
    ESP_LOGI(TAG, "provisioning AP stopped, returning to station mode");
}

const char *wifi_manager_ip(void)
{
    return s_ip[0] ? s_ip : "0.0.0.0";
}

const char *wifi_manager_ssid(void)
{
    return s_ssid;
}

const char *wifi_manager_ap_ssid(void)
{
    return s_ap_ssid;
}

const char *wifi_manager_ap_pass(void)
{
    return s_ap_pass;
}

int wifi_manager_rssi(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) return ap.rssi;
    return 0;
}

bool wifi_manager_wait_time(uint32_t timeout_ms)
{
    TickType_t start = xTaskGetTickCount();
    while (!s_time_synced) {
        if ((xTaskGetTickCount() - start) >= pdMS_TO_TICKS(timeout_ms)) return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    time_t now = time(NULL);
    ESP_LOGI(TAG, "epoch=%lld", (long long)now);
    return true;
}

void wifi_manager_time(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(buf, len, "%H:%M", &tm);
}

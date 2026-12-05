#include "board.h"
#include "app.h"
#include "display.h"
#include "sd_card.h"
#include "ui.h"
#include "input.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "netease.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdarg.h>

static const char *TAG = "main";
static bool s_ui;

static void boot_status(const char *fmt, ...)
{
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", line);
    if (s_ui) ui_boot_status(line);
}

static void wifi_progress(int attempt, int total, const char *ssid)
{
    boot_status("Wi-Fi %d/%d  %s", attempt, total, ssid ? ssid : "");
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    config_store_init();

    bool sd_ok = (sd_card_init() == ESP_OK);

    if (display_init() == ESP_OK) {
        ui_lvgl_init();
        s_ui = true;
        boot_status(sd_ok ? "SD 卡已挂载，正在启动…" : "未检测到 SD 卡，继续启动…");
    } else {
        ESP_LOGE(TAG, "display init failed; running headless");
    }

    input_init();
    ESP_ERROR_CHECK(wifi_manager_init());
    ne_init();

    wifi_manager_set_progress_cb(wifi_progress);
    err = wifi_manager_connect(10000);
    if (err == ESP_OK) {
        boot_status("正在同步网络时间…");
        wifi_manager_wait_time(8000);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi unavailable, starting silent provisioning portal");
        if (wifi_manager_start_portal() == ESP_OK) {
            boot_status("无网络，已开启配网热点");
            boot_status("热点 %s  密码 %s", wifi_manager_ap_ssid(),
                        wifi_manager_ap_pass());
            vTaskDelay(pdMS_TO_TICKS(3000));
        }
    }
    ui_boot_done();

    app_run();
}

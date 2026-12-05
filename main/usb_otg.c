#include "usb_otg.h"
#include "board.h"
#include "sd_card.h"
#include "audio_player.h"
#include "download.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "tusb.h"
#include "driver/sdmmc_host.h"
#include "driver/usb_serial_jtag.h"
#include "sdmmc_cmd.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <string.h>

static const char *TAG = "usb_otg";
static sdmmc_card_t *s_raw_card;
static tinyusb_msc_storage_handle_t s_msc;
static bool s_active;
static bool s_usb_installed;

static esp_err_t raw_sd_begin(void)
{
    if (sd_card_is_mounted()) sd_card_deinit();

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;
    host.max_freq_khz = 10000;

    esp_err_t err = sdmmc_host_init();
    if (err != ESP_OK) return err;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = -1;
    slot.d2 = -1;
    slot.d3 = -1;
    slot.width = 1;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    err = sdmmc_host_init_slot(host.slot, &slot);
    if (err != ESP_OK) {
        sdmmc_host_deinit();
        return err;
    }

    s_raw_card = heap_caps_calloc(1, sizeof(sdmmc_card_t),
                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_raw_card) {
        sdmmc_host_deinit();
        return ESP_ERR_NO_MEM;
    }
    err = sdmmc_card_init(&host, s_raw_card);
    if (err != ESP_OK) {
        heap_caps_free(s_raw_card);
        s_raw_card = NULL;
        sdmmc_host_deinit();
    }
    return err;
}

static void raw_sd_end(void)
{
    if (s_raw_card) {
        heap_caps_free(s_raw_card);
        s_raw_card = NULL;
    }
    sdmmc_host_deinit();
    esp_err_t err = sd_card_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD remount after OTG failed: %s", esp_err_to_name(err));
    }
}

esp_err_t usb_otg_start(void)
{
    if (s_active) return ESP_OK;
    if (!sd_card_is_mounted() || download_busy()) return ESP_ERR_INVALID_STATE;

    player_stop();
    esp_err_t err = raw_sd_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "raw SD init failed: %s", esp_err_to_name(err));
        sd_card_init();
        return err;
    }

    tinyusb_msc_storage_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.medium.card = s_raw_card;
    cfg.fat_fs.base_path = SD_MOUNT_POINT;
    cfg.fat_fs.config.format_if_mount_failed = false;
    cfg.fat_fs.config.max_files = 8;
    cfg.fat_fs.do_not_format = true;
    cfg.fat_fs.format_flags = 0;
    cfg.mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB;

    err = tinyusb_msc_new_storage_sdmmc(&cfg, &s_msc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MSC storage create failed: %s", esp_err_to_name(err));
        s_msc = NULL;
        raw_sd_end();
        return err;
    }

    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    err = tinyusb_driver_install(&tusb_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TinyUSB install failed: %s", esp_err_to_name(err));
        tinyusb_msc_delete_storage(s_msc);
        s_msc = NULL;
        raw_sd_end();
        return err;
    }

    s_usb_installed = true;
    s_active = true;
    ESP_LOGI(TAG, "USB MSC active, SD exposed to host");
    return ESP_OK;
}

esp_err_t usb_otg_stop(void)
{
    if (!s_active && !s_usb_installed && !s_msc) return ESP_OK;

    if (s_usb_installed) {
        tinyusb_driver_uninstall();
        s_usb_installed = false;
    }
    if (s_msc) {
        tinyusb_msc_delete_storage(s_msc);
        s_msc = NULL;
    }
    tinyusb_msc_uninstall_driver();
    s_active = false;
    raw_sd_end();
    ESP_LOGI(TAG, "USB MSC stopped, SD remounted for app");
    return ESP_OK;
}

bool usb_otg_is_active(void)
{
    return s_active;
}

bool usb_otg_host_connected(void)
{
    if (s_active) return tud_mounted();
    return usb_serial_jtag_is_connected();
}

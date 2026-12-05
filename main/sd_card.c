#include "sd_card.h"
#include "board.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sys/stat.h"
#include "dirent.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "sd";

static sdmmc_card_t *s_card;
static bool s_mounted;

esp_err_t sd_card_init(void)
{
    if (s_mounted) return ESP_OK;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;
    /* Start conservatively. Some cheap SD modules need several attempts
     * before the card leaves the identification state. */
    host.max_freq_khz = 4000;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = -1;
    slot.d2 = -1;
    slot.d3 = -1;
    slot.width = 1;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot,
                                      &mount_cfg, &s_card);
        if (err == ESP_OK) break;
        ESP_LOGW(TAG, "mount attempt %d failed: %s", attempt + 1,
                 esp_err_to_name(err));
        s_card = NULL;
        sdmmc_host_deinit();
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mount failed after retries: %s", esp_err_to_name(err));
        s_card = NULL;
        return err;
    }

    /* Raise the clock only after a successful mount. */
    esp_err_t clk_err = sdmmc_host_set_card_clk(host.slot, 10000);
    if (clk_err != ESP_OK) {
        ESP_LOGW(TAG, "could not raise SD clock: %s", esp_err_to_name(clk_err));
    }

    s_mounted = true;
    const char *type = "unknown";
    if (s_card) {
        switch (s_card->ocr & 0x00FF0000) {
            case 0x00000000: type = "SDSC"; break;
            case 0x00400000: type = "SDHC/SDXC"; break;
            default: break;
        }
    }
    ESP_LOGI(TAG, "mounted at %s, type=%s, %llu MB", SD_MOUNT_POINT, type,
             s_card ? (unsigned long long)s_card->csd.capacity / (1024ULL * 2) : 0);

    /* Create the standard directories once.  Failure is non-fatal: a
     * read-only card can still be used for playback. */
    mkdir(SD_MUSIC_DIR, 0775);
    mkdir(SD_FONT_DIR, 0775);
    mkdir(SD_IME_DIR, 0775);
    return ESP_OK;
}

void sd_card_deinit(void)
{
    if (!s_mounted) return;
    esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    s_card = NULL;
    s_mounted = false;
}

bool sd_card_is_mounted(void)
{
    return s_mounted;
}

uint64_t sd_card_total_bytes(void)
{
    if (!s_card) return 0;
    return (uint64_t)s_card->csd.capacity * s_card->csd.sector_size;
}

uint64_t sd_card_free_bytes(void)
{
    if (!s_mounted) return 0;
    FATFS *fs = NULL;
    DWORD free_clusters = 0;
    if (f_getfree("0:", &free_clusters, &fs) != FR_OK || !fs) return 0;
    uint64_t cluster = (uint64_t)fs->csize * 512;
    return (uint64_t)free_clusters * cluster;
}

const char *sd_card_mount_point(void)
{
    return SD_MOUNT_POINT;
}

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
static uint32_t s_mount_generation;
static unsigned s_readers;
static portMUX_TYPE s_mount_lock = portMUX_INITIALIZER_UNLOCKED;

esp_err_t sd_card_init(void)
{
    if (sd_card_is_mounted()) return ESP_OK;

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

    portENTER_CRITICAL(&s_mount_lock);
    s_mounted = true;
    s_mount_generation++;
    portEXIT_CRITICAL(&s_mount_lock);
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
    portENTER_CRITICAL(&s_mount_lock);
    bool mounted = s_mounted;
    s_mounted = false;
    portEXIT_CRITICAL(&s_mount_lock);
    if (!mounted) return;
    for (;;) {
        portENTER_CRITICAL(&s_mount_lock);
        unsigned readers = s_readers;
        portEXIT_CRITICAL(&s_mount_lock);
        if (!readers) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    s_card = NULL;
}

bool sd_card_is_mounted(void)
{
    portENTER_CRITICAL(&s_mount_lock);
    bool mounted = s_mounted;
    portEXIT_CRITICAL(&s_mount_lock);
    return mounted;
}

uint32_t sd_card_mount_generation(void)
{
    portENTER_CRITICAL(&s_mount_lock);
    uint32_t generation = s_mount_generation;
    portEXIT_CRITICAL(&s_mount_lock);
    return generation;
}

bool sd_card_acquire(void)
{
    portENTER_CRITICAL(&s_mount_lock);
    bool mounted = s_mounted;
    if (mounted) s_readers++;
    portEXIT_CRITICAL(&s_mount_lock);
    return mounted;
}

void sd_card_release(void)
{
    portENTER_CRITICAL(&s_mount_lock);
    s_readers--;
    portEXIT_CRITICAL(&s_mount_lock);
}

uint64_t sd_card_total_bytes(void)
{
    if (!sd_card_acquire()) return 0;
    uint64_t total = (uint64_t)s_card->csd.capacity * s_card->csd.sector_size;
    sd_card_release();
    return total;
}

uint64_t sd_card_free_bytes(void)
{
    if (!sd_card_acquire()) return 0;
    FATFS *fs = NULL;
    DWORD free_clusters = 0;
    uint64_t free_bytes = 0;
    if (f_getfree("0:", &free_clusters, &fs) == FR_OK && fs) {
        free_bytes = (uint64_t)free_clusters * fs->csize * 512;
    }
    sd_card_release();
    return free_bytes;
}

const char *sd_card_mount_point(void)
{
    return SD_MOUNT_POINT;
}

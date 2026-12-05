#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

esp_err_t sd_card_init(void);
void sd_card_deinit(void);
bool sd_card_is_mounted(void);
uint32_t sd_card_mount_generation(void);
/* Keep the FAT volume mounted while a background task has files open. */
bool sd_card_acquire(void);
void sd_card_release(void);
uint64_t sd_card_total_bytes(void);
uint64_t sd_card_free_bytes(void);
const char *sd_card_mount_point(void);

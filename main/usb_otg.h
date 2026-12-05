#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Expose the micro-SD card as a USB Mass Storage device on the native
 * USB-OTG port.  The application FATFS mount is released while active. */
esp_err_t usb_otg_start(void);
esp_err_t usb_otg_stop(void);
bool usb_otg_is_active(void);
bool usb_otg_host_connected(void);

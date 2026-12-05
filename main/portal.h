#include "esp_err.h"

#pragma once

esp_err_t portal_start(const char *ap_ssid);
void portal_stop(void);

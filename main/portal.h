#include "esp_err.h"

#pragma once

esp_err_t portal_start(const char *ap_ssid, const char *ap_pass);
void portal_stop(void);

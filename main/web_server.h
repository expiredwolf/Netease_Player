#include "esp_err.h"
#include <stdbool.h>

#pragma once

esp_err_t web_server_start(void);
void web_server_stop(void);
bool web_server_running(void);

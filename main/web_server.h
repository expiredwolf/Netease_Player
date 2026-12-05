#include "esp_err.h"
#include <stdint.h>

#pragma once

#define WEB_CODE_SIZE  13
#define WEB_SESSION_MS (5 * 60 * 1000)

typedef enum {
    WEB_COOKIE_IDLE,
    WEB_COOKIE_CHECKING,
    WEB_COOKIE_SYNCED,
    WEB_COOKIE_INVALID,
    WEB_COOKIE_SAVE_FAILED,
} web_cookie_state_t;

esp_err_t web_server_start(char code[WEB_CODE_SIZE], int64_t deadline_ms, uint32_t session);
void web_server_cookie_result(web_cookie_state_t state);
void web_server_stop(void);

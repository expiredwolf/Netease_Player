#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#pragma once

#define NE_QR_KEY_SIZE 160

enum {
    NE_QR_FAILED = -1,
    NE_QR_CREATING = 0,
    NE_QR_EXPIRED = 800,
    NE_QR_WAITING = 801,
    NE_QR_SCANNED = 802,
    NE_QR_CONFIRMED = 803,
};

/* NetEase QR login (eapi). */
esp_err_t ne_login_qr_start(char *unikey, size_t unikey_len);
int ne_login_qr_poll(const char *unikey, char *cookie, size_t cookie_len);
const char *ne_login_last_error(void);

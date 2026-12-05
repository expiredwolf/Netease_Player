#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#pragma once

/* NetEase QR login (eapi).  Returns 801=waiting, 802=scanned,
 * 803=success, 800=expired, -1=local/network error. */
esp_err_t ne_login_qr_start(char *unikey, size_t unikey_len);
int ne_login_qr_poll(const char *unikey, char *nickname, size_t nickname_len,
                     int64_t *uid);
const char *ne_login_last_error(void);

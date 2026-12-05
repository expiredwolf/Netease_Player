#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#pragma once

/* Build encrypted parameters for NetEase eapi (/eapi/...) and weapi
 * (/weapi/...) endpoints. Output buffers must be large enough. */
esp_err_t ne_eapi_encrypt(const char *url, const char *json, char *out_hex, size_t out_len);
esp_err_t ne_weapi_encrypt(const char *json, char *params_b64, size_t params_len,
                           char *enc_sec_key, size_t key_len);

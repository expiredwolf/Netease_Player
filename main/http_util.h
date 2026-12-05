#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

typedef struct {
    char *data;
    size_t len;
    int status;
    esp_err_t err;
} http_response_t;

typedef void (*http_header_cb_t)(const char *key, const char *value, void *user);
typedef bool (*http_cancel_cb_t)(void *user);

/* Perform an HTTP(S) GET (body == NULL) or POST request and collect the
 * response body (including its terminating NUL within max_bytes) in PSRAM. */
esp_err_t http_request(const char *url, const char *body, const char *content_type,
                       const char *cookie, http_response_t *resp, size_t max_bytes);
esp_err_t http_request_ex(const char *url, const char *body, const char *content_type,
                          const char *cookie, http_response_t *resp, size_t max_bytes,
                          http_header_cb_t header_cb, void *header_user);
esp_err_t http_request_cancelable(const char *url, const char *body, const char *content_type,
                                 const char *cookie, http_response_t *resp, size_t max_bytes,
                                 http_cancel_cb_t cancel, void *cancel_user);
void http_response_free(http_response_t *resp);
void http_url_encode(const char *in, char *out, size_t out_len);

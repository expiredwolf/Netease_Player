#include "http_util.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern const char music_chain_pem_start[] asm("_binary_music_chain_pem_start");
extern const char music_chain_pem_end[] asm("_binary_music_chain_pem_end");

static const char *TAG = "http";
static const char *UA =
    "Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Safari/537.36 Chrome/91.0.4472.164 NeteaseMusicDesktop/2.10.2.200154";

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t max;
    esp_err_t error;
    http_header_cb_t header_cb;
    void *header_user;
} accum_t;

static bool ensure_cap(accum_t *a, size_t need)
{
    size_t required = a->len + need + 1;
    if (required <= a->cap) return true;
    size_t cap = a->cap ? a->cap : 1024;
    while (cap < required && cap <= a->max / 2) cap *= 2;
    if (cap < required || cap > a->max) cap = a->max;
    char *nb = heap_caps_realloc(a->buf, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!nb) return false;
    a->buf = nb;
    a->cap = cap;
    return true;
}

static esp_err_t event_handler(esp_http_client_event_t *ev)
{
    accum_t *a = (accum_t *)ev->user_data;
    if (!a) return ESP_OK;
    if (ev->event_id == HTTP_EVENT_ON_DATA) {
        if (!ev->data || ev->data_len <= 0) return ESP_OK;
        if (a->error != ESP_OK) return a->error;
        if ((size_t)ev->data_len >= a->max - a->len) {
            ESP_LOGW(TAG, "response exceeds %u bytes", (unsigned)a->max);
            a->error = ESP_ERR_INVALID_SIZE;
            return a->error;
        }
        if (!ensure_cap(a, (size_t)ev->data_len)) {
            a->error = ESP_ERR_NO_MEM;
            return a->error;
        }
        memcpy(a->buf + a->len, ev->data, ev->data_len);
        a->len += ev->data_len;
        a->buf[a->len] = 0;
    } else if (ev->event_id == HTTP_EVENT_ON_HEADER) {
        if (a->header_cb && ev->header_key && ev->header_value) {
            a->header_cb(ev->header_key, ev->header_value, a->header_user);
        }
    }
    return ESP_OK;
}

esp_err_t http_request(const char *url, const char *body, const char *content_type,
                       const char *cookie, http_response_t *resp, size_t max_bytes)
{
    return http_request_ex(url, body, content_type, cookie, resp, max_bytes, NULL, NULL);
}

static esp_err_t request(const char *url, const char *body, const char *content_type,
                         const char *cookie, http_response_t *resp, size_t max_bytes,
                         http_header_cb_t header_cb, void *header_user,
                         http_cancel_cb_t cancel, void *cancel_user)
{
    if (!resp) return ESP_ERR_INVALID_ARG;
    memset(resp, 0, sizeof(*resp));
    resp->status = -1;
    if (!url) return ESP_ERR_INVALID_ARG;
    if (cancel && cancel(cancel_user)) return ESP_ERR_INVALID_STATE;
    bool netease = strncmp(url, "https://music.163.com/", sizeof("https://music.163.com/") - 1) == 0 ||
                   strncmp(url, "https://interface3.music.163.com/",
                           sizeof("https://interface3.music.163.com/") - 1) == 0;
    bool has_cookie = cookie && cookie[0];
    if (has_cookie && !netease) return ESP_ERR_INVALID_ARG;
    accum_t a = {
        .max = max_bytes ? max_bytes : 256 * 1024,
        .header_cb = header_cb,
        .header_user = header_user,
    };
    if (!ensure_cap(&a, 0)) return ESP_ERR_NO_MEM;
    a.buf[0] = 0;

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = event_handler,
        .user_data = &a,
        .timeout_ms = cancel || header_cb || strstr(url, "/eapi/login/") ? 6000 : 25000,
        .is_async = cancel && strncmp(url, "https://", 8) == 0,
        .buffer_size = 16384,
        /* NetEase requests carry an ~864-byte Cookie plus UA/Referer/body
         * headers; 1 KB made esp_http_client split and warn on every call. */
        .buffer_size_tx = 4096,
        .crt_bundle_attach = netease ? NULL : esp_crt_bundle_attach,
        .cert_pem = netease ? music_chain_pem_start : NULL,
        .cert_len = netease ? (size_t)(music_chain_pem_end - music_chain_pem_start) : 0,
        .disable_auto_redirect = netease,
        .max_redirection_count = 5,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        heap_caps_free(a.buf);
        return ESP_FAIL;
    }
    esp_http_client_set_header(client, "User-Agent", UA);
    esp_http_client_set_header(client, "Referer", "https://music.163.com/");
    if (has_cookie) esp_http_client_set_header(client, "Cookie", cookie);
    if (body) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        esp_http_client_set_header(client, "Content-Type",
                                   content_type ? content_type : "application/x-www-form-urlencoded");
        esp_http_client_set_post_field(client, body, (int)strlen(body));
    } else {
        esp_http_client_set_method(client, HTTP_METHOD_GET);
    }

    esp_err_t err;
    int64_t deadline = esp_timer_get_time() + cfg.timeout_ms * 1000LL;
    for (;;) {
        if (cancel && cancel(cancel_user)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        err = esp_http_client_perform(client);
        if (!cfg.is_async || err != ESP_ERR_HTTP_EAGAIN) break;
        if (esp_timer_get_time() >= deadline) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    resp->status = esp_http_client_get_status_code(client);
    if (a.error != ESP_OK) err = a.error;
    if (err == ESP_OK && !esp_http_client_is_complete_data_received(client)) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    resp->err = err;
    if (err != ESP_OK) {
        heap_caps_free(a.buf);
        if (!cancel || !cancel(cancel_user)) {
            ESP_LOGW(TAG, "request failed (%s), HTTP %d", esp_err_to_name(err), resp->status);
        }
    } else {
        resp->data = a.buf;
        resp->len = a.len;
    }
    esp_http_client_cleanup(client);
    return err;
}

esp_err_t http_request_ex(const char *url, const char *body, const char *content_type,
                          const char *cookie, http_response_t *resp, size_t max_bytes,
                          http_header_cb_t header_cb, void *header_user)
{
    return request(url, body, content_type, cookie, resp, max_bytes, header_cb, header_user, NULL, NULL);
}

esp_err_t http_request_cancelable(const char *url, const char *body, const char *content_type,
                                 const char *cookie, http_response_t *resp, size_t max_bytes,
                                 http_cancel_cb_t cancel, void *cancel_user)
{
    return request(url, body, content_type, cookie, resp, max_bytes, NULL, NULL, cancel, cancel_user);
}

void http_response_free(http_response_t *resp)
{
    if (!resp) return;
    if (resp->data) {
        heap_caps_free(resp->data);
        resp->data = NULL;
    }
    resp->len = 0;
}

void http_url_encode(const char *in, char *out, size_t out_len)
{
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < out_len; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = 0;
}

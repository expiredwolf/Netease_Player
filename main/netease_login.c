#include "netease_login.h"
#include "netease_crypto.h"
#include "http_util.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>

static const char *TAG = "ne_login";
static char s_error[128];

#define QR_UNIKEY_URL "https://interface3.music.163.com/eapi/login/qrcode/unikey"
#define QR_LOGIN_URL  "https://interface3.music.163.com/eapi/login/qrcode/client/login"
#define QR_COOKIE     "os=pc; appver=8.9.70; osver=; deviceId=pyncm!;"

static void set_error(const char *msg)
{
    snprintf(s_error, sizeof(s_error), "%s", msg ? msg : "登录失败");
    ESP_LOGW(TAG, "%s", s_error);
}

const char *ne_login_last_error(void)
{
    return s_error;
}

static void make_header(char *out, size_t len)
{
    snprintf(out, len,
             "{\"os\":\"pc\",\"appver\":\"8.9.70\",\"osver\":\"\","
             "\"deviceId\":\"pyncm!\",\"requestId\":\"%u\"}",
             (unsigned)(esp_random() % 10000000 + 20000000));
}

esp_err_t ne_login_qr_start(char *unikey, size_t unikey_len)
{
    if (!unikey || unikey_len < 8) return ESP_ERR_INVALID_ARG;
    unikey[0] = 0;
    s_error[0] = 0;

    char header[128];
    make_header(header, sizeof(header));
    cJSON *payload = cJSON_CreateObject();
    cJSON_AddNumberToObject(payload, "type", 1);
    cJSON_AddStringToObject(payload, "header", header);
    char *json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!json) {
        set_error("内存不足");
        return ESP_FAIL;
    }

    char params[1024];
    esp_err_t err = ne_eapi_encrypt(QR_UNIKEY_URL, json, params, sizeof(params));
    cJSON_free(json);
    if (err != ESP_OK) {
        set_error("加密失败");
        return err;
    }
    char body[1100];
    snprintf(body, sizeof(body), "params=%s", params);

    http_response_t r;
    err = http_request(QR_UNIKEY_URL, body, "application/x-www-form-urlencoded",
                       QR_COOKIE, &r, 8192);
    if (err != ESP_OK || r.status != 200) {
        set_error("无法获取二维码");
        http_response_free(&r);
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(r.data);
    http_response_free(&r);
    if (!root) {
        set_error("二维码响应解析失败");
        return ESP_FAIL;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    cJSON *key = cJSON_GetObjectItem(root, "unikey");
    if (!cJSON_IsNumber(code) || code->valueint != 200 || !cJSON_IsString(key) ||
        !key->valuestring[0] || strlen(key->valuestring) >= unikey_len) {
        char msg[64];
        snprintf(msg, sizeof(msg), "二维码接口返回 %d", code ? code->valueint : -1);
        set_error(msg);
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    snprintf(unikey, unikey_len, "%s", key->valuestring);
    cJSON_Delete(root);
    ESP_LOGI(TAG, "QR unikey created");
    return ESP_OK;
}

typedef struct {
    char *raw;
    size_t cap;
    size_t len;
    bool has_login;
    bool has_csrf;
} cookie_ctx_t;

static void header_cb(const char *key, const char *value, void *user)
{
    if (strcasecmp(key, "Set-Cookie") != 0) return;
    cookie_ctx_t *ctx = (cookie_ctx_t *)user;
    size_t n = strcspn(value, ";\r\n");
    bool login = n > 8 && strncmp(value, "MUSIC_U=", 8) == 0;
    bool csrf = n > 7 && strncmp(value, "__csrf=", 7) == 0;
    if ((!login && !csrf) || (login && ctx->has_login) || (csrf && ctx->has_csrf)) return;
    if (ctx->len + n + 2 + sizeof(QR_COOKIE) >= ctx->cap) return;
    if (ctx->len) {
        ctx->raw[ctx->len++] = ';';
        ctx->raw[ctx->len++] = ' ';
    }
    memcpy(ctx->raw + ctx->len, value, n);
    ctx->len += n;
    ctx->raw[ctx->len] = 0;
    if (login) ctx->has_login = true;
    if (csrf) ctx->has_csrf = true;
}

int ne_login_qr_poll(const char *unikey, char *cookie, size_t cookie_len)
{
    if (!unikey || !unikey[0] || !cookie || !cookie_len) {
        set_error("缺少二维码 key");
        return NE_QR_FAILED;
    }
    cookie[0] = 0;
    s_error[0] = 0;

    char header[128];
    make_header(header, sizeof(header));
    cJSON *payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "key", unikey);
    cJSON_AddNumberToObject(payload, "type", 1);
    cJSON_AddStringToObject(payload, "header", header);
    char *json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (!json) {
        set_error("内存不足");
        return NE_QR_FAILED;
    }
    char params[1024];
    esp_err_t err = ne_eapi_encrypt(QR_LOGIN_URL, json, params, sizeof(params));
    cJSON_free(json);
    if (err != ESP_OK) {
        set_error("加密失败");
        return NE_QR_FAILED;
    }
    char body[1100];
    snprintf(body, sizeof(body), "params=%s", params);

    cookie_ctx_t ctx = {.raw = cookie, .cap = cookie_len};
    http_response_t r;
    err = http_request_ex(QR_LOGIN_URL, body, "application/x-www-form-urlencoded",
                          QR_COOKIE, &r, 8192, header_cb, &ctx);
    if (err != ESP_OK || r.status != 200) {
        set_error("登录状态查询失败");
        http_response_free(&r);
        return NE_QR_FAILED;
    }
    cJSON *root = cJSON_Parse(r.data);
    http_response_free(&r);
    if (!root) {
        set_error("登录响应解析失败");
        return NE_QR_FAILED;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    int result = code ? code->valueint : NE_QR_FAILED;
    cJSON_Delete(root);

    if (result == NE_QR_WAITING || result == NE_QR_SCANNED || result == NE_QR_EXPIRED) {
        return result;
    }
    if (result != NE_QR_CONFIRMED) {
        char msg[64];
        snprintf(msg, sizeof(msg), "登录返回 %d", result);
        set_error(msg);
        return NE_QR_FAILED;
    }

    if (!ctx.has_login) {
        set_error("登录成功但未收到 MUSIC_U");
        return NE_QR_FAILED;
    }
    snprintf(cookie + ctx.len, cookie_len - ctx.len, "; %s", QR_COOKIE);
    return NE_QR_CONFIRMED;
}

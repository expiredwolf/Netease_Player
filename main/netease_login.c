#include "netease_login.h"
#include "netease.h"
#include "netease_crypto.h"
#include "http_util.h"
#include "config_store.h"
#include "net_task.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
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
    if (!code || code->valueint != 200 || !key || !cJSON_IsString(key)) {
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
    char raw[2048];
    size_t len;
} cookie_ctx_t;

static bool already_have(const cookie_ctx_t *ctx, const char *name)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "%s=", name);
    return strstr(ctx->raw, pat) != NULL;
}

static void header_cb(const char *key, const char *value, void *user)
{
    if (strcasecmp(key, "Set-Cookie") != 0) return;
    cookie_ctx_t *ctx = (cookie_ctx_t *)user;
    if (!ctx || !value) return;
    size_t n = strcspn(value, ";");
    if (n == 0 || n > 1024) return;
    char item[1056];
    memcpy(item, value, n);
    item[n] = 0;
    if (strncmp(item, "MUSIC_U=", 8) != 0 && strncmp(item, "__csrf=", 7) != 0) {
        return;
    }
    const char *eq = strchr(item, '=');
    if (!eq || eq[1] == 0) return;
    char name[16];
    size_t nl = (size_t)(eq - item);
    if (nl >= sizeof(name)) return;
    memcpy(name, item, nl);
    name[nl] = 0;
    if (already_have(ctx, name)) return;
    size_t add = strlen(item) + (ctx->len ? 2 : 0);
    if (ctx->len + add + 1 >= sizeof(ctx->raw)) return;
    if (ctx->len) {
        ctx->raw[ctx->len++] = ';';
        ctx->raw[ctx->len++] = ' ';
    }
    memcpy(ctx->raw + ctx->len, item, strlen(item));
    ctx->len += strlen(item);
    ctx->raw[ctx->len] = 0;
}

int ne_login_qr_poll(const char *unikey, char *nickname, size_t nickname_len,
                     int64_t *uid)
{
    if (nickname && nickname_len) nickname[0] = 0;
    if (uid) *uid = 0;
    if (!unikey || !unikey[0]) {
        set_error("缺少二维码 key");
        return -1;
    }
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
        return -1;
    }
    char params[1024];
    esp_err_t err = ne_eapi_encrypt(QR_LOGIN_URL, json, params, sizeof(params));
    cJSON_free(json);
    if (err != ESP_OK) {
        set_error("加密失败");
        return -1;
    }
    char body[1100];
    snprintf(body, sizeof(body), "params=%s", params);

    cookie_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    http_response_t r;
    err = http_request_ex(QR_LOGIN_URL, body, "application/x-www-form-urlencoded",
                          QR_COOKIE, &r, 8192, header_cb, &ctx);
    if (err != ESP_OK || r.status != 200) {
        set_error("登录状态查询失败");
        http_response_free(&r);
        return -1;
    }
    cJSON *root = cJSON_Parse(r.data);
    http_response_free(&r);
    if (!root) {
        set_error("登录响应解析失败");
        return -1;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    int result = code ? code->valueint : -1;
    cJSON_Delete(root);

    if (result == 801 || result == 802 || result == 800) {
        return result;
    }
    if (result != 803) {
        char msg[64];
        snprintf(msg, sizeof(msg), "登录返回 %d", result);
        set_error(msg);
        return -1;
    }

    if (!strstr(ctx.raw, "MUSIC_U=")) {
        set_error("登录成功但未收到 MUSIC_U");
        return -1;
    }
    char cookie[2400];
    snprintf(cookie, sizeof(cookie), "%s; os=pc; appver=8.9.70; osver=; deviceId=pyncm!;",
             ctx.raw);

    ne_account_t acct;
    if (ne_fetch_account_with_cookie(cookie, &acct) != ESP_OK) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Cookie 验证失败: %s", ne_last_error());
        set_error(msg);
        return -1;
    }
    if (config_set_cookie(cookie) != ESP_OK) {
        set_error("Cookie 保存失败");
        return -1;
    }
    if (nickname && nickname_len) snprintf(nickname, nickname_len, "%s", acct.nickname);
    if (uid) *uid = acct.user_id;
    ESP_LOGI(TAG, "QR login success: %s uid=%lld", acct.nickname, (long long)acct.user_id);

    /* Let the running app refresh the account/playlists immediately. */
    net_req_t req = {.type = NET_ACCOUNT};
    net_request(&req);
    return 803;
}

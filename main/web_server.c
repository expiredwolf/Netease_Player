#include "web_server.h"
#include "web_access.h"
#include "app.h"
#include "audio_player.h"
#include "board.h"
#include "config_store.h"
#include "net_task.h"
#include "sd_card.h"
#include "wifi_manager.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "web";
static httpd_handle_t s_server;
static atomic_bool s_active;
static int64_t s_deadline_ms;
static uint32_t s_session;
static char s_authorization[40];
static atomic_int s_cookie_state;

#define WEB_PAGE_HEAD \
    "<!doctype html><html lang=zh-CN><meta charset=utf-8>" \
    "<meta name=viewport content='width=device-width,initial-scale=1'><style>" \
    "*{box-sizing:border-box}body{margin:0;background:#151321;color:#fff4f1;" \
    "font:16px system-ui,sans-serif}main{max-width:640px;margin:auto;padding:28px 18px}" \
    "header,p,small,dt{color:#c1b5c9}header{font-size:12px;letter-spacing:.16em;color:#ff91a5}" \
    "h1{margin:6px 0}p{line-height:1.65}section{background:#242035;padding:16px;" \
    "border:1px solid #4a3b52;border-radius:14px;margin:16px 0}" \
    "a,button{display:inline-block;color:#151321;background:#ff91a5;border:0;border-radius:8px;" \
    "padding:10px 14px;font:inherit;font-weight:600;text-decoration:none;cursor:pointer}" \
    "a:focus-visible,button:focus-visible{outline:2px solid #86eadb;outline-offset:3px}" \
    "dl{display:grid;grid-template-columns:auto 1fr;gap:10px 16px;margin:0}" \
    "dd{margin:0;text-align:right;overflow-wrap:anywhere}" \
    "textarea{display:block;width:100%;margin:8px 0 12px;padding:10px;color:inherit;" \
    "background:#151321;border:1px solid #4a3b52;border-radius:8px;font:14px monospace;resize:vertical}" \
    "button:disabled{opacity:.55;cursor:wait}</style>"

static const char DASHBOARD_HTML[] = WEB_PAGE_HEAD
    "<title>播放器管理</title><main><header>NETEASE / PLAYER</header>"
    "<h1>播放器管理</h1><p>ESP32-S3 · ST7789 · PCM5102A</p>"
    "<section aria-live=polite><dl>"
    "<dt>账号</dt><dd id=account>—</dd><dt>网络</dt><dd id=network>—</dd>"
    "<dt>播放</dt><dd id=playback>—</dd><dt>输出</dt><dd id=format>—</dd>"
    "<dt>SD 卡</dt><dd id=storage>—</dd><dt>可用内存</dt><dd id=ram>—</dd>"
    "</dl></section><a href='/login'>输入网易云 Cookie</a>"
    "<p><small id=message>按设备 BACK 键或等待倒计时结束，即可关闭此页面的访问。</small></p>"
    "<script>"
    "const set=(id,t)=>document.getElementById(id).textContent=t;"
    "const fmt=ms=>{let s=Math.floor(ms/1000);return Math.floor(s/60)+':'+String(s%60).padStart(2,'0');};"
    "async function tick(){try{"
    "let r=await fetch('/api/status');if(!r.ok)throw 0;let j=await r.json();"
    "set('account',j.nickname||(j.cookie_configured?'账号同步中':'未登录'));"
    "set('network',j.ssid+' · '+j.ip+' · '+j.rssi+' dBm');"
    "set('playback',j.state+' · '+fmt(j.pos)+' / '+fmt(j.dur)+' · '+j.volume+'%');"
    "set('format',j.rate?(j.rate/1000)+' kHz / '+j.bits+' bit':j.quality);"
    "set('storage',j.sd?(j.sd_free/1073741824).toFixed(1)+' GiB 可用':'未挂载');"
    "set('ram',Math.round(j.heap/1024)+' KiB + '+(j.psram/1048576).toFixed(1)+' MiB PSRAM');"
    "setTimeout(tick,2500);"
    "}catch(e){set('message','管理连接已关闭。请在播放器上重新开启。');}}tick();"
    "</script></main></html>";

static const char LOGIN_HTML[] = WEB_PAGE_HEAD
    "<title>网易云 Cookie 登录</title><main><header>NETEASE / PLAYER</header>"
    "<h1>网易云 Cookie 登录</h1><p>也可以用网易云音乐 App 直接扫描播放器屏幕上的二维码。</p>"
    "<section><form id=login method=post action='/api/login/cookie' autocomplete=off>"
    "<label for=cookie>网易云 Cookie</label>"
    "<textarea name=cookie id=cookie rows=5 maxlength=8192 required spellcheck=false "
    "autocorrect=off autocapitalize=off placeholder='MUSIC_U=…; __csrf=…'></textarea>"
    "<button id=submit type=submit>验证并同步账号</button></form>"
    "<p id=status role=status>粘贴包含 MUSIC_U 的 Cookie。</p></section>"
    "<a href='/'>返回管理</a>"
    "<script>"
    "const form=document.getElementById('login'),cookie=document.getElementById('cookie'),"
    "button=document.getElementById('submit'),statusText=document.getElementById('status');"
    "let run=0,timer;"
    "async function poll(seq){try{const r=await fetch('/api/status');if(!r.ok)throw 0;"
    "const j=await r.json();if(seq!==run)return;button.disabled=j.cookie_status==='checking';"
    "if(button.disabled){statusText.textContent='正在验证 Cookie…';timer=setTimeout(()=>poll(seq),1000);return;}"
    "if(j.cookie_status==='synced')statusText.textContent='账号已同步'+(j.nickname?'：'+j.nickname:'');"
    "if(j.cookie_status==='invalid')statusText.textContent='Cookie 验证失败，请检查有效期或设备网络。';"
    "if(j.cookie_status==='save_failed')statusText.textContent='已验证，但设备保存失败，请重试。';"
    "}catch(e){if(seq===run){button.disabled=false;statusText.textContent='管理连接已关闭，请在播放器上重新开启。';}}}"
    "form.addEventListener('submit',async e=>{e.preventDefault();const seq=++run;clearTimeout(timer);"
    "button.disabled=true;statusText.textContent='正在提交…';"
    "try{const r=await fetch('/api/login/cookie',{method:'POST',headers:{"
    "'X-Player-Request':'1','Content-Type':'text/plain'},body:cookie.value});"
    "const j=await r.json();if(!r.ok||!j.ok){button.disabled=false;statusText.textContent=j.error||'提交失败，请重试。';return;}"
    "cookie.value='';poll(seq);"
    "}catch(e){button.disabled=false;statusText.textContent='提交失败，请检查管理连接。';}});poll(run);"
    "</script></main></html>";

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_json_object(httpd_req_t *req, cJSON *object)
{
    char *text = object ? cJSON_PrintUnformatted(object) : NULL;
    cJSON_Delete(object);
    if (!text) return httpd_resp_send_500(req);
    esp_err_t err = send_json(req, text);
    cJSON_free(text);
    return err;
}

static bool access_open(void)
{
    return atomic_load(&s_active) && wifi_manager_connected() &&
           esp_timer_get_time() / 1000 < s_deadline_ms;
}

static esp_err_t dispatch(httpd_req_t *req)
{
    web_private_response(req);
    if (!access_open() || !web_request_is_local(req, wifi_manager_ip()) ||
        (req->method == HTTP_POST && !web_header_is(req, "X-Player-Request", "1"))) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Management access denied");
    }
    if (!web_header_is(req, "Authorization", s_authorization)) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Netease Player\"");
        return httpd_resp_sendstr(req, "Use username player and the code shown on the player.");
    }
    const httpd_uri_t *route = req->user_ctx;
    return route->handler(req);
}

static esp_err_t dashboard_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, DASHBOARD_HTML);
}

static esp_err_t login_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, LOGIN_HTML);
}

static esp_err_t status_get(httpd_req_t *req)
{
    static const char *const names[] = {"待机", "加载中", "缓冲中", "播放中", "已暂停", "播放错误"};
    static const char *const cookie_states[] = {"idle", "checking", "synced", "invalid", "save_failed"};
    player_state_t state = player_get_state();
    int cookie_state = atomic_load(&s_cookie_state);
    char nickname[64] = "";
    app_get_account_info(nickname, sizeof(nickname), NULL, NULL);
    cJSON *json = cJSON_CreateObject();
    if (!json) return httpd_resp_send_500(req);
    cJSON_AddStringToObject(json, "nickname", nickname);
    cJSON_AddBoolToObject(json, "cookie_configured", config_has_cookie());
    cJSON_AddStringToObject(json, "cookie_status", cookie_states[cookie_state]);
    cJSON_AddStringToObject(json, "ssid", wifi_manager_ssid());
    cJSON_AddStringToObject(json, "ip", wifi_manager_ip());
    cJSON_AddNumberToObject(json, "rssi", wifi_manager_rssi());
    cJSON_AddStringToObject(json, "state", (unsigned)state < sizeof(names) / sizeof(names[0])
                                        ? names[state] : "未知");
    cJSON_AddStringToObject(json, "quality", config_quality_name(config_get_quality()));
    cJSON_AddNumberToObject(json, "pos", player_get_position_ms());
    cJSON_AddNumberToObject(json, "dur", player_get_duration_ms());
    cJSON_AddNumberToObject(json, "volume", player_get_volume());
    cJSON_AddNumberToObject(json, "rate", player_get_sample_rate());
    cJSON_AddNumberToObject(json, "bits", player_get_bits_per_sample());
    cJSON_AddNumberToObject(json, "heap", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(json, "psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    bool mounted = sd_card_is_mounted();
    cJSON_AddBoolToObject(json, "sd", mounted);
    cJSON_AddNumberToObject(json, "sd_free", mounted ? (double)sd_card_free_bytes() : 0);
    return send_json_object(req, json);
}

static esp_err_t cookie_post(httpd_req_t *req)
{
    size_t length = req->content_len;
    if (!length || length > 8192 || !web_header_is(req, "Content-Type", "text/plain")) {
        httpd_resp_set_status(req, "400 Bad Request");
        return send_json(req, "{\"ok\":false,\"error\":\"请粘贴 Cookie（最多 8192 字节）\"}");
    }
    if (atomic_load(&s_cookie_state) == WEB_COOKIE_CHECKING) {
        httpd_resp_set_status(req, "409 Conflict");
        return send_json(req, "{\"ok\":false,\"error\":\"正在验证上一份 Cookie\"}");
    }
    char *body = heap_caps_malloc(length + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *cookie = heap_caps_malloc(COOKIE_MAX_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body || !cookie) {
        heap_caps_free(body);
        heap_caps_free(cookie);
        return httpd_resp_send_500(req);
    }
    size_t received = 0;
    while (received < length) {
        int n = httpd_req_recv(req, body + received, length - received);
        if (n <= 0) break;
        received += (size_t)n;
    }
    body[received] = '\0';
    bool valid = received == length && !memchr(body, '\0', length) &&
                 config_cookie_normalize(body, cookie, COOKIE_MAX_LEN);
    mbedtls_platform_zeroize(body, length + 1);
    heap_caps_free(body);
    if (valid && access_open()) {
        net_req_t check = {.type = NET_LOGIN_COOKIE, .seq = s_session, .login_cookie = cookie};
        int previous = atomic_exchange(&s_cookie_state, WEB_COOKIE_CHECKING);
        if (net_request(&check)) return send_json(req, "{\"ok\":true}");
        atomic_store(&s_cookie_state, previous);
    }
    mbedtls_platform_zeroize(cookie, COOKIE_MAX_LEN);
    heap_caps_free(cookie);
    if (!valid) {
        httpd_resp_set_status(req, "400 Bad Request");
        return send_json(req, "{\"ok\":false,\"error\":\"Cookie 格式有误，须包含 MUSIC_U\"}");
    }
    if (!access_open()) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Session closed");
    httpd_resp_set_status(req, "503 Service Unavailable");
    return send_json(req, "{\"ok\":false,\"error\":\"网络任务繁忙，请重试\"}");
}

esp_err_t web_server_start(char code[WEB_CODE_SIZE], int64_t deadline_ms, uint32_t session)
{
    if (s_server || !wifi_manager_connected() || wifi_manager_portal_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    web_random_hex(code, WEB_CODE_SIZE);
    char credentials[sizeof("player:") + WEB_CODE_SIZE];
    int len = snprintf(credentials, sizeof(credentials), "player:%s", code);
    size_t encoded = 0;
    memcpy(s_authorization, "Basic ", 6);
    if (mbedtls_base64_encode((unsigned char *)s_authorization + 6,
                              sizeof(s_authorization) - 6, &encoded,
                              (const unsigned char *)credentials, len) != 0) {
        return ESP_FAIL;
    }
    s_deadline_ms = deadline_ms;
    s_session = session;
    atomic_store(&s_cookie_state, WEB_COOKIE_IDLE);
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 3;
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) return err;

    static const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = dashboard_get},
        {.uri = "/login", .method = HTTP_GET, .handler = login_get},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_get},
        {.uri = "/api/login/cookie", .method = HTTP_POST, .handler = cookie_post},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_uri_t guarded = routes[i];
        guarded.handler = dispatch;
        guarded.user_ctx = (void *)&routes[i];
        err = httpd_register_uri_handler(s_server, &guarded);
        if (err != ESP_OK) {
            web_server_stop();
            return err;
        }
    }
    atomic_store(&s_active, true);
    ESP_LOGI(TAG, "management session opened at http://%s/", wifi_manager_ip());
    return ESP_OK;
}

void web_server_cookie_result(web_cookie_state_t state)
{
    atomic_store(&s_cookie_state, state);
}

void web_server_stop(void)
{
    atomic_store(&s_active, false);
    if (!s_server) return;
    httpd_stop(s_server);
    s_server = NULL;
    memset(s_authorization, 0, sizeof(s_authorization));
    ESP_LOGI(TAG, "management session closed");
}

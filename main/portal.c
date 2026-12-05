#include "portal.h"
#include "board.h"
#include "config_store.h"
#include "web_access.h"
#include "wifi_manager.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/time.h>


static const char *TAG = "portal";
static httpd_handle_t s_server;
static esp_timer_handle_t s_restart_timer;
static SemaphoreHandle_t s_dns_done;
static atomic_bool s_dns_run;
static char s_ap_ssid[33];
static char s_form_token[33];
static bool s_restarting;

#define PORTAL_IP "192.168.4.1"

static esp_err_t redirect_get(httpd_req_t *req);

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

/* Decode a form field without accepting truncated values or embedded NULs. */
static bool form_get(const char *body, const char *key, char *out, size_t out_len)
{
    size_t klen = strlen(key);
    for (const char *p = body; p && *p;) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', end - p);
        if (eq && (size_t)(eq - p) == klen && strncmp(p, key, klen) == 0) {
            size_t o = 0;
            for (const char *src = eq + 1; src < end; src++) {
                unsigned char c = *src;
                if (c == '+') c = ' ';
                else if (c == '%') {
                    if (end - src < 3 || !isxdigit((unsigned char)src[1]) ||
                        !isxdigit((unsigned char)src[2])) return false;
                    char hex[] = {src[1], src[2], '\0'};
                    c = (unsigned char)strtoul(hex, NULL, 16);
                    src += 2;
                }
                if (c == '\0' || o + 1 >= out_len) return false;
                out[o++] = (char)c;
            }
            out[o] = '\0';
            return true;
        }
        p = amp ? amp + 1 : NULL;
    }
    return false;
}

static void json_escape(const char *in, char *out, size_t out_len)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 7 < out_len; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c < 0x20) {
            o += snprintf(out + o, out_len - o, "\\u%04x", c);
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
}

static esp_err_t root_get(httpd_req_t *req)
{
    if (!web_request_is_local(req, PORTAL_IP)) return redirect_get(req);
    web_private_response(req);
    char *html = malloc(8192);
    if (!html) return httpd_resp_send_500(req);
    int qi = config_get_quality();

    snprintf(html, 8192,
        "<!doctype html><html lang=zh-CN><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>网易云音乐播放器 · 配网</title><style>"
        "*{box-sizing:border-box}body{margin:0;background:#0e1117;color:#e8eaf0;font-family:-apple-system,'Segoe UI',Roboto,sans-serif}"
        ".wrap{max-width:520px;margin:0 auto;padding:24px 18px 40px}"
        "h1{font-size:24px;margin:0 0 4px;letter-spacing:.5px}.sub{color:#8b93a7;margin:0 0 18px;font-size:13px}"
        ".card{background:#171c26;border:1px solid #262d3b;border-radius:16px;padding:18px;margin-bottom:16px}"
        ".info{font-size:13px;line-height:1.9;color:#aeb6c8}.info b{color:#ff5c7a}"
        "label{display:block;font-size:13px;color:#aeb6c8;margin:14px 0 6px}"
        "input,select,textarea{width:100%%;background:#0e1117;color:#e8eaf0;border:1px solid #303849;"
        "border-radius:10px;padding:11px 12px;font-size:15px;outline:none}"
        "input:focus,select:focus,textarea:focus{border-color:#ff5c7a}"
        "textarea{resize:vertical;font-family:ui-monospace,Consolas,monospace;font-size:12px}"
        "button{width:100%%;margin-top:18px;background:#ff5c7a;color:#fff;border:0;border-radius:10px;"
        "padding:13px;font-size:16px;font-weight:600;cursor:pointer}"
        "button.ghost{background:#222a38;color:#cfd6e6;margin-top:8px;font-size:13px;padding:9px}"
        ".hint{font-size:12px;color:#7e879b;line-height:1.7;margin:14px 0 0}"
        "select{appearance:none}"
        "</style></head><body><div class=wrap>"
        "<h1>网易云音乐播放器</h1><p class=sub>ESP32-S3 · PCM5102A · 高保真有线播放器</p>"
        "<div class=card><div class=info>设备热点：<b>%s</b><br>"
        "管理地址：<b>http://" PORTAL_IP "</b></div></div>"
        "<form method=post action=/save><div class=card>"
        "<input type=hidden name=token value='%s'>"
        "<label for=ssid>Wi-Fi 名称（SSID）</label><input name=ssid id=ssid autocomplete=off placeholder='扫描或输入；仅更新 Cookie 时留空'>"
        "<button type=button class=ghost onclick=scan()>扫描附近 Wi-Fi</button>"
        "<label>Wi-Fi 密码</label><input name=pass type=password autocomplete=off placeholder='开放网络可留空'>"
        "<label>网易云 Cookie（留空保持不变）</label><textarea name=cookie rows=5 placeholder='MUSIC_U=...; __csrf=...'></textarea>"
        "<div class=hint>%s。最多保存 8 个 Wi-Fi，按最近成功连接顺序自动尝试。仅需 MUSIC_U 即可播放会员音质；“我喜欢的音乐”和“每日推荐”需要有效 Cookie。</div>"
        "<label>默认音质</label><select name=quality>"
        "<option value=0 %s>标准 128k</option><option value=1 %s>极高 320k</option>"
        "<option value=2 %s>无损 FLAC</option><option value=3 %s>Hi-Res</option>"
        "<option value=4 %s>母带</option></select>"
        "<button type=submit>保存并重启</button>"
        "</div></form>"
        "<p class=hint>Cookie 获取：电脑浏览器登录 music.163.com → F12 → Network → 刷新页面 → 复制任意请求的 Cookie。"
        "配网过程中设备热点会短暂断开，保存后设备将自动重启并连接 Wi-Fi。</p>"
        "</div><script>"
        "async function scan(){try{let b=document.querySelector('button.ghost');b.textContent='扫描中...';"
        "let r=await fetch('/scan');let j=await r.json();let dl=document.getElementById('ap-list');"
        "if(!dl){dl=document.createElement('div');dl.id='ap-list';dl.className='card';"
        "dl.innerHTML='<div class=info><b style=color:#8fc7ff>附近网络（点击选择）</b></div>';"
        "b.parentNode.insertBefore(dl,b.nextSibling);}dl.querySelectorAll('.ap').forEach(e=>e.remove());"
        "j.aps.sort((a,b)=>b.rssi-a.rssi).forEach(a=>{let d=document.createElement('div');d.className='ap';"
        "d.style.cssText='padding:8px 4px;border-bottom:1px solid #262d3b;cursor:pointer;font-size:14px';"
        "d.textContent=a.ssid+'  ('+a.rssi+' dBm)';d.onclick=()=>{document.getElementById('ssid').value=a.ssid;};"
        "dl.appendChild(d);});b.textContent='重新扫描附近 Wi-Fi';}catch(e){alert('扫描失败: '+e);}}"
        "</script></body></html>",
        s_ap_ssid, s_form_token, config_has_cookie() ? "已保存 Cookie" : "尚未保存 Cookie",
        qi == 0 ? "selected" : "", qi == 1 ? "selected" : "",
        qi == 2 ? "selected" : "", qi == 3 ? "selected" : "",
        qi == 4 ? "selected" : "");

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    free(html);
    return err;
}

static esp_err_t scan_get(httpd_req_t *req)
{
    web_private_response(req);
    if (!web_request_is_local(req, PORTAL_IP)) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Use the device address");
    }
    wifi_scan_config_t cfg = {.show_hidden = false};
    char *out = malloc(4096);
    if (!out) return httpd_resp_send_500(req);
    size_t o = 0;
    o += snprintf(out + o, 4096 - o, "{\"aps\":[");
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err == ESP_OK) {
        uint16_t num = 12;
        wifi_ap_record_t *recs = calloc(num, sizeof(wifi_ap_record_t));
        if (recs && esp_wifi_scan_get_ap_records(&num, recs) == ESP_OK) {
            for (int i = 0; i < num && o < 3800; i++) {
                char ssid[96];
                json_escape((const char *)recs[i].ssid, ssid, sizeof(ssid));
                o += snprintf(out + o, 4096 - o, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d}",
                              i ? "," : "", ssid, recs[i].rssi, recs[i].authmode);
            }
        }
        free(recs);
    }
    snprintf(out + o, 4096 - o, "]}");
    httpd_resp_set_type(req, "application/json");
    err = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
    free(out);
    return err;
}

static esp_err_t redirect_get(httpd_req_t *req)
{
    web_private_response(req);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" PORTAL_IP "/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t save_post(httpd_req_t *req)
{
    web_private_response(req);
    if (!web_request_is_local(req, PORTAL_IP)) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Use the device address");
    }
    if (s_restarting) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Restart pending");
    if (!web_header_is(req, "Content-Type", "application/x-www-form-urlencoded")) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form type");
    }
    size_t content_len = req->content_len;
    if (content_len == 0 || content_len > 7000) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
    }
    char *body = malloc(content_len + 1);
    if (!body) return httpd_resp_send_500(req);
    size_t got = 0;
    while (got < content_len) {
        int r = httpd_req_recv(req, body + got, content_len - got);
        if (r <= 0) {
            free(body);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "recv failed");
        }
        got += r;
    }
    body[got] = 0;

    char token[sizeof(s_form_token)];
    bool authorized = form_get(body, "token", token, sizeof(token)) &&
                      strcmp(token, s_form_token) == 0;
    char ssid[WIFI_SSID_LEN], pass[WIFI_PASS_LEN], cookie[COOKIE_MAX_LEN], qbuf[2];
    bool fields_ok = authorized && !memchr(body, '\0', got) &&
                     form_get(body, "ssid", ssid, sizeof(ssid)) &&
                     form_get(body, "pass", pass, sizeof(pass)) &&
                     form_get(body, "cookie", cookie, sizeof(cookie)) &&
                     form_get(body, "quality", qbuf, sizeof(qbuf));
    free(body);
    if (!authorized) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Reload the setup page");
    }
    if (!fields_ok || qbuf[0] < '0' || qbuf[0] > '4') {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form values");
    }
    size_t pass_len = strlen(pass);
    if ((!ssid[0] && (pass_len || !cookie[0] || wifi_manager_saved_count() == 0)) ||
        (pass_len != 0 && pass_len < 8) ||
        (pass_len == 64 && strspn(pass, "0123456789abcdefABCDEF") != 64)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi name or password");
    }
    if (cookie[0]) {
        char normal[COOKIE_MAX_LEN];
        if (!config_cookie_normalize(cookie, normal, sizeof(normal))) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid NetEase Cookie");
        }
    }
    if (ssid[0] && config_set_wifi(ssid, pass) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Wi-Fi");
    }
    if (cookie[0] && config_set_cookie(cookie) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Cookie");
    }
    config_set_quality(qbuf[0] - '0');
    if (esp_timer_start_once(s_restart_timer, 3000000) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Saved; restart the player");
    }
    s_restarting = true;

    ESP_LOGI(TAG, "provisioning settings saved");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req,
        "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<body style='background:#0e1117;color:#e8eaf0;font-family:sans-serif;padding:40px 20px;text-align:center'>"
        "<h2 style='color:#ff5c7a'>保存成功</h2><p>设备正在重启并连接 Wi-Fi…</p>"
        "<p style='color:#8b93a7;font-size:13px'>若 30 秒后仍未连上，请重新连接设备热点检查密码。</p></body>",
        HTTPD_RESP_USE_STRLEN);

}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* ---- tiny captive DNS server --------------------------------------- */
static void dns_task(void *arg)
{
    int sock = (int)(intptr_t)arg;
    struct timeval tv = {.tv_sec = 0, .tv_usec = 400000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    uint8_t buf[512];
    while (atomic_load(&s_dns_run)) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 17 || (buf[2] & 0xf8) != 0 || buf[4] != 0 || buf[5] != 1) continue;
        int q = 12;
        while (q < n && buf[q] > 0 && buf[q] <= 63) q += 1 + buf[q];
        if (q > 267 || q + 5 > n || buf[q] != 0) continue;
        int end = q + 5;
        const uint8_t answer[] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 30,
                                  0, 4, 192, 168, 4, 1};
        bool a_record = buf[q + 1] == 0 && buf[q + 2] == 1 &&
                        buf[q + 3] == 0 && buf[q + 4] == 1;
        buf[2] = 0x81;
        buf[3] = 0x80;
        memset(buf + 6, 0, 6);
        if (a_record) {
            buf[7] = 1;
            memcpy(buf + end, answer, sizeof(answer));
            end += sizeof(answer);
        }
        sendto(sock, buf, end, 0, (struct sockaddr *)&from, flen);
    }
    close(sock);
    xSemaphoreGive(s_dns_done);
    vTaskDelete(NULL);
}

esp_err_t portal_start(const char *ap_ssid)
{
    if (s_server) return ESP_OK;
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s", ap_ssid);
    web_random_hex(s_form_token, sizeof(s_form_token));
    s_restarting = false;

    if (!s_restart_timer) {
        const esp_timer_create_args_t args = {.callback = restart_cb, .name = "portal_restart"};
        esp_err_t err = esp_timer_create(&args, &s_restart_timer);
        if (err != ESP_OK) return err;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 12;
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 3;
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = root_get},
        {.uri = "/scan", .method = HTTP_GET, .handler = scan_get},
        {.uri = "/save", .method = HTTP_POST, .handler = save_post},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = redirect_get},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = root_get},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            portal_stop();
            return err;
        }
    }

    if (!s_dns_done) s_dns_done = xSemaphoreCreateBinary();
    int sock = s_dns_done ? socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : -1;
    if (sock >= 0) {
        struct sockaddr_in addr = {
            .sin_family = AF_INET,
            .sin_port = htons(53),
            .sin_addr.s_addr = inet_addr(PORTAL_IP),
        };
        if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            atomic_store(&s_dns_run, true);
            if (xTaskCreate(dns_task, "portal_dns", 3072, (void *)(intptr_t)sock, 3, NULL) != pdPASS) {
                atomic_store(&s_dns_run, false);
            }
        }
        if (!atomic_load(&s_dns_run)) close(sock);
    }
    ESP_LOGI(TAG, "portal at http://" PORTAL_IP "/, captive DNS %s",
             atomic_load(&s_dns_run) ? "ready" : "unavailable");
    return ESP_OK;
}

void portal_stop(void)
{
    if (atomic_exchange(&s_dns_run, false)) xSemaphoreTake(s_dns_done, portMAX_DELAY);
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    if (s_restart_timer) esp_timer_stop(s_restart_timer);
    ESP_LOGI(TAG, "portal stopped");
}

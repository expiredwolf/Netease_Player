#include "portal.h"
#include "config_store.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/time.h>


static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!cap) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static const char *TAG = "portal";
static httpd_handle_t s_server;
static esp_timer_handle_t s_restart_timer;
static volatile bool s_dns_run;
static TaskHandle_t s_dns_task;
static char s_ap_ssid[33];
static char s_ap_pass[16];

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

static void url_decode(char *dst, size_t dst_len, const char *src)
{
    size_t o = 0;
    while (*src && o + 1 < dst_len) {
        if (*src == '+') {
            dst[o++] = ' ';
            src++;
        } else if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = {src[1], src[2], 0};
            dst[o++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            dst[o++] = *src++;
        }
    }
    dst[o] = 0;
}

/* Extract a key from an application/x-www-form-urlencoded body. */
static bool form_get(const char *body, const char *key, char *out, size_t out_len)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p && *p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', end - p);
        if (eq && (size_t)(eq - p) == klen && strncmp(p, key, klen) == 0) {
            char tmp[2048];
            size_t n = (size_t)(end - eq - 1);
            if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
            memcpy(tmp, eq + 1, n);
            tmp[n] = 0;
            url_decode(out, out_len, tmp);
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
    char *html = malloc(8192);
    if (!html) return httpd_resp_send_500(req);
    int qi = config_get_quality();
    char cookie_state[64];
    size_t clen = strlen(config_get_cookie());
    if (clen) snprintf(cookie_state, sizeof(cookie_state), "已保存 Cookie（%u 字节）", (unsigned)clen);
    else snprintf(cookie_state, sizeof(cookie_state), "尚未保存 Cookie");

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
        "<div class=card><div class=info>设备热点：<b>%s</b><br>热点密码：<b>%s</b><br>"
        "管理地址：<b>http://192.168.4.1</b></div></div>"
        "<form method=post action=/save><div class=card>"
        "<label>Wi-Fi 名称（SSID）</label><input name=ssid id=ssid required autocomplete=off placeholder='点击下方扫描或直接输入'>"
        "<button type=button class=ghost onclick=scan()>扫描附近 Wi-Fi</button>"
        "<label>Wi-Fi 密码</label><input name=pass type=password autocomplete=off placeholder='开放网络可留空'>"
        "<label>网易云 Cookie（留空保持不变）</label><textarea name=cookie rows=5 placeholder='MUSIC_U=...; __csrf=...'></textarea>"
        "<div class=hint>%s。最多保存 8 个 Wi-Fi，按最近成功连接顺序自动尝试。仅需 MUSIC_U 即可播放会员音质；“我喜欢的音乐”和“每日推荐”需要有效 Cookie。</div>"
        "<label>默认音质</label><select name=quality>"
        "<option value=0 %s>标准 128k</option><option value=1 %s>极高 320k</option>"
        "<option value=2 %s>无损 FLAC</option><option value=3 %s>Hi-Res</option></select>"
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
        s_ap_ssid, s_ap_pass, cookie_state,
        qi == 0 ? "selected" : "", qi == 1 ? "selected" : "",
        qi == 2 ? "selected" : "", qi == 3 ? "selected" : "");

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t err = httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    free(html);
    return err;
}

static esp_err_t scan_get(httpd_req_t *req)
{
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
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t save_post(httpd_req_t *req)
{
    size_t content_len = req->content_len;
    if (content_len == 0 || content_len > 8191) {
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

    char ssid[33] = {0}, pass[65] = {0}, cookie[2048] = {0}, qbuf[8] = {0};
    bool have_ssid = form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    form_get(body, "cookie", cookie, sizeof(cookie));
    form_get(body, "quality", qbuf, sizeof(qbuf));
    free(body);

    if (!have_ssid || ssid[0] == 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ssid");
    }
    config_set_wifi(ssid, pass);
    if (cookie[0]) config_set_cookie(cookie);
    int q = atoi(qbuf);
    if (q >= 0 && q <= 3) config_set_quality(q);

    ESP_LOGI(TAG, "provisioned SSID \"%s\", cookie %s, quality %d",
             ssid, cookie[0] ? "updated" : "unchanged", q);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req,
        "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<body style='background:#0e1117;color:#e8eaf0;font-family:sans-serif;padding:40px 20px;text-align:center'>"
        "<h2 style='color:#ff5c7a'>保存成功</h2><p>设备正在重启并连接 Wi-Fi…</p>"
        "<p style='color:#8b93a7;font-size:13px'>若 30 秒后仍未连上，请重新连接设备热点检查密码。</p></body>",
        HTTPD_RESP_USE_STRLEN);

    if (s_restart_timer) esp_timer_start_once(s_restart_timer, 3000000);
    return ESP_OK;
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* ---- tiny captive DNS server --------------------------------------- */
static void dns_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "dns socket failed");
        vTaskDelete(NULL);
        return;
    }
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        close(sock);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "captive DNS running");
    struct timeval tv = {.tv_sec = 0, .tv_usec = 400000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    uint8_t buf[512];
    while (s_dns_run) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        if (n < 12) continue;
        /* Find end of QNAME. */
        int q = 12;
        while (q < n && buf[q] != 0) {
            if ((buf[q] & 0xC0) == 0xC0) { q += 1; break; }
            q += buf[q] + 1;
        }
        q++;
        if (q + 4 > n) continue;
        uint8_t resp[600];
        int rlen = 0;
        memcpy(resp, buf, q + 4);
        resp[2] = 0x81;
        resp[3] = 0x80;
        resp[6] = 0;
        resp[7] = 1;  /* answer count */
        resp[8] = 0; resp[9] = 0;
        resp[10] = 0; resp[11] = 0;
        rlen = q + 4;
        uint8_t ans[] = {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3C,
                         0x00, 0x04, 0xC0, 0xA8, 0x04, 0x01};
        memcpy(resp + rlen, ans, sizeof(ans));
        rlen += sizeof(ans);
        sendto(sock, resp, rlen, 0, (struct sockaddr *)&from, flen);
    }
    close(sock);
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t portal_start(const char *ap_ssid, const char *ap_pass)
{
    copy_str(s_ap_ssid, sizeof(s_ap_ssid), ap_ssid);
    copy_str(s_ap_pass, sizeof(s_ap_pass), ap_pass);

    if (!s_restart_timer) {
        const esp_timer_create_args_t args = {.callback = restart_cb, .name = "portal_restart"};
        esp_timer_create(&args, &s_restart_timer);
    }

    if (s_server) return ESP_OK;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 12;
    cfg.stack_size = 8192;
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
        httpd_register_uri_handler(s_server, &uris[i]);
    }

    s_dns_run = true;
    if (!s_dns_task && xTaskCreate(dns_task, "portal_dns", 3072, NULL, 3, &s_dns_task) != pdPASS) {
        ESP_LOGW(TAG, "dns task create failed");
    }
    ESP_LOGI(TAG, "portal at http://192.168.4.1/ (AP %s / %s)", s_ap_ssid, s_ap_pass);
    return ESP_OK;
}

void portal_stop(void)
{
    s_dns_run = false;
    if (s_restart_timer) esp_timer_stop(s_restart_timer);
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    ESP_LOGI(TAG, "portal stopped");
}

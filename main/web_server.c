#include "web_server.h"
#include "app.h"
#include "audio_player.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "netease_login.h"
#include "net_task.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "qrcodegen.h"
#include "netease.h"
#include "sd_card.h"
#include "cJSON.h"
#include <time.h>
#include "freertos/FreeRTOS.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const char *TAG = "web";
static httpd_handle_t s_server;
static char s_login_key[160];
static int s_login_code;
static char s_login_nick[64];
static int64_t s_login_uid;

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */
static void json_escape(const char *in, char *out, size_t cap)
{
    if (!cap) return;
    size_t o = 0;
    if (!in) in = "";
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 7 < cap; p++) {
        if (*p == '"' || *p == '\\') {
            out[o++] = '\\';
            out[o++] = (char)*p;
        } else if (*p < 0x20) {
            o += (size_t)snprintf(out + o, cap - o, "\\u%04x", *p);
        } else {
            out[o++] = (char)*p;
        }
    }
    out[o] = 0;
}

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static bool get_query_key(httpd_req_t *req, char *key, size_t key_len)
{
    char query[256];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) return false;
    if (httpd_query_key_value(query, "key", key, key_len) != ESP_OK) return false;
    return true;
}


static bool read_json_cookie(httpd_req_t *req, char *out, size_t out_len)
{
    if (req->content_len <= 0 || req->content_len >= 4096) return false;
    char body[4096];
    int got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return false;
        got += r;
    }
    body[got] = 0;
    cJSON *root = cJSON_Parse(body);
    if (!root) return false;
    cJSON *item = cJSON_GetObjectItem(root, "cookie");
    bool ok = item && cJSON_IsString(item) && item->valuestring[0];
    if (ok) snprintf(out, out_len, "%s", item->valuestring);
    cJSON_Delete(root);
    return ok;
}

static void vip_label(int vip_type, int red_level, int vip_level, char *out, size_t cap)
{
    if (red_level > 0) {
        snprintf(out, cap, "黑胶VIP Lv.%d", red_level);
    } else if (vip_level > 0) {
        snprintf(out, cap, "VIP Lv.%d", vip_level);
    } else if (vip_type >= 100) {
        snprintf(out, cap, "黑胶VIP");
    } else if (vip_type > 0) {
        snprintf(out, cap, "VIP");
    } else {
        snprintf(out, cap, "普通用户");
    }
}

/* Validate a pasted Cookie.  When save is true, it is written to NVS and the
 * running app is asked to refresh the account. */
static bool cookie_result(const char *raw, bool save, char *json, size_t cap)
{
    char cookie[COOKIE_MAX_LEN];
    config_cookie_normalize(raw, cookie, sizeof(cookie));
    if (!strstr(cookie, "MUSIC_U=")) {
        snprintf(json, cap, "{\"ok\":false,\"error\":\"Cookie 中未找到 MUSIC_U\"}");
        return false;
    }
    ne_account_t acct;
    if (ne_fetch_account_with_cookie(cookie, &acct) != ESP_OK) {
        char esc[220];
        json_escape(ne_last_error(), esc, sizeof(esc));
        snprintf(json, cap, "{\"ok\":false,\"error\":\"%s\"}", esc);
        return false;
    }
    ne_vip_info_t vip;
    memset(&vip, 0, sizeof(vip));
    ne_fetch_vip_info(acct.user_id, cookie, &vip);
    char label[48];
    vip_label(acct.vip_type, vip.red_vip_level, vip.vip_level, label, sizeof(label));
    char expire[24] = "";
    if (vip.expire_ms > 0) {
        time_t t = (time_t)(vip.expire_ms / 1000);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(expire, sizeof(expire), "%Y-%m-%d", &tm);
    }
    if (save) {
        if (config_set_cookie(cookie) != ESP_OK) {
            snprintf(json, cap, "{\"ok\":false,\"error\":\"Cookie 保存失败\"}");
            return false;
        }
        net_req_t r = {.type = NET_ACCOUNT};
        net_request(&r);
        ESP_LOGI(TAG, "Cookie saved via LAN, account %lld", (long long)acct.user_id);
    }
    char esc_nick[160], esc_label[96], esc_exp[32];
    json_escape(acct.nickname, esc_nick, sizeof(esc_nick));
    json_escape(label, esc_label, sizeof(esc_label));
    json_escape(expire, esc_exp, sizeof(esc_exp));
    snprintf(json, cap,
             "{\"ok\":true,\"nickname\":\"%s\",\"uid\":%lld,\"vip_type\":%d,"
             "\"vip_label\":\"%s\",\"vip_expire\":\"%s\"}",
             esc_nick, (long long)acct.user_id, acct.vip_type, esc_label, esc_exp);
    return true;
}

static const char *state_name(player_state_t st)
{
    switch (st) {
        case PLAYER_IDLE: return "idle";
        case PLAYER_LOADING: return "loading";
        case PLAYER_BUFFERING: return "buffering";
        case PLAYER_PLAYING: return "playing";
        case PLAYER_PAUSED: return "paused";
        case PLAYER_ERROR: return "error";
        default: return "unknown";
    }
}

static char *make_qr_svg(const char *text)
{
    uint8_t *temp = heap_caps_malloc(qrcodegen_BUFFER_LEN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *qr = heap_caps_malloc(qrcodegen_BUFFER_LEN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!temp || !qr) {
        heap_caps_free(temp);
        heap_caps_free(qr);
        return NULL;
    }
    bool ok = qrcodegen_encodeText(text, temp, qr, qrcodegen_Ecc_MEDIUM,
                                   qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                                   qrcodegen_Mask_AUTO, true);
    heap_caps_free(temp);
    if (!ok) {
        heap_caps_free(qr);
        return NULL;
    }
    int size = qrcodegen_getSize(qr);
    int border = 4;
    int dim = size + border * 2;
    size_t cap = (size_t)dim * dim * 10 + 1024;
    char *svg = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!svg) {
        heap_caps_free(qr);
        return NULL;
    }
    int n = snprintf(svg, cap,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" "
        "width=\"280\" height=\"280\" shape-rendering=\"crispEdges\">"
        "<rect width=\"100%%\" height=\"100%%\" fill=\"#ffffff\"/>"
        "<path fill=\"#000000\" d=\"", dim, dim);
    for (int y = 0; y < size; y++) {
        int x = 0;
        while (x < size) {
            if (!qrcodegen_getModule(qr, x, y)) {
                x++;
                continue;
            }
            int start = x;
            while (x < size && qrcodegen_getModule(qr, x, y)) x++;
            int run = x - start;
            n += snprintf(svg + n, cap - (size_t)n, "M%d %d h%d v1 h-%d z",
                          start + border, y + border, run, run);
            if ((size_t)n >= cap - 64) break;
        }
        if ((size_t)n >= cap - 64) break;
    }
    if (n < 0 || (size_t)n >= cap - 16) {
        heap_caps_free(qr);
        heap_caps_free(svg);
        return NULL;
    }
    snprintf(svg + n, cap - (size_t)n, "\"/></svg>");
    heap_caps_free(qr);
    return svg;
}

/* ------------------------------------------------------------------ */
/* pages                                                              */
/* ------------------------------------------------------------------ */
static const char DASHBOARD_HTML[] =
"<!doctype html><html lang=zh-CN><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>网易云播放器 · 调试后台</title><style>"
"*{box-sizing:border-box}body{margin:0;background:#0e1117;color:#e8eaf0;"
"font-family:-apple-system,'Segoe UI',Roboto,sans-serif}"
".wrap{max-width:900px;margin:0 auto;padding:24px 18px 44px}"
"h1{font-size:25px;margin:0 0 3px;letter-spacing:.5px}"
".sub{color:#8b93a7;margin:0 0 20px;font-size:13px}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:14px}"
".card{background:#171c26;border:1px solid #262d3b;border-radius:16px;padding:16px 18px}"
".card h2{font-size:13px;color:#ff5c7a;margin:0 0 12px;font-weight:600;letter-spacing:.5px}"
".row{display:flex;justify-content:space-between;gap:12px;padding:5px 0;font-size:14px}"
".row span:first-child{color:#8b93a7;flex:none}.row span:last-child{text-align:right;word-break:break-all}"
".ok{color:#6ee7a8}.warn{color:#ffb86b}.bad{color:#ff7a90}"
".actions{display:flex;gap:10px;flex-wrap:wrap;margin-top:18px}"
"a.btn,button{border:0;border-radius:10px;padding:12px 18px;font-size:14px;font-weight:600;"
"text-decoration:none;cursor:pointer;background:#ff5c7a;color:#fff}"
"button.ghost{background:#222a38;color:#cfd6e6}a.ghost{background:#222a38;color:#cfd6e6}"
".foot{color:#697286;font-size:12px;line-height:1.8;margin-top:22px}"
"</style></head><body><div class=wrap>"
"<h1>网易云音乐播放器</h1><p class=sub>ESP32-S3 · LAN 调试后台 · PCM5102A</p>"
"<div class=grid>"
"<div class=card><h2>网络</h2>"
"<div class=row><span>IP 地址</span><span id=ip>-</span></div>"
"<div class=row><span>Wi-Fi</span><span id=ssid>-</span></div>"
"<div class=row><span>信号</span><span id=rssi>-</span></div>"
"<div class=row><span>保存网络</span><span id=saved>-</span></div>"
"<div class=row><span>运行时间</span><span id=uptime>-</span></div></div>"
"<div class=card><h2>网易云账号</h2>"
"<div class=row><span>状态</span><span id=account>-</span></div>"
"<div class=row><span>UID</span><span id=uid>-</span></div>"
"<div class=row><span>Cookie</span><span id=cookie>-</span></div>"
"<div class=row><span>会员</span><span id=vip>-</span></div>"
"<div class=row><span>音质</span><span id=quality>-</span></div></div>"
"<div class=card><h2>播放器</h2>"
"<div class=row><span>状态</span><span id=player>-</span></div>"
"<div class=row><span>进度</span><span id=progress>-</span></div>"
"<div class=row><span>音量</span><span id=volume>-</span></div>"
"<div class=row><span>输出格式</span><span id=format>-</span></div>"
"<div class=row><span>歌曲 ID</span><span id=song>-</span></div>"
"<div class=row><span>错误</span><span id=error>-</span></div></div>"
"<div class=card><h2>系统</h2>"
"<div class=row><span>内部 RAM</span><span id=heap>-</span></div>"
"<div class=row><span>PSRAM</span><span id=psram>-</span></div>"
"<div class=row><span>固件</span><span>Netease_Player v1.1</span></div>"
"<div class=row><span>OLED</span><span>SSD1306 128×64</span></div></div>"
"</div>"
"<div class=actions><a class=btn href='/login'>扫码登录网易云</a>"
"<button class=ghost onclick=refreshAccount()>刷新账号资料</button>"
"<a class='btn ghost' href='/login'>更换 Cookie</a></div>"
"<div class=foot>本后台仅在局域网内提供，无公网认证。扫码登录由设备直接向网易云请求，"
"Cookie 只保存在 ESP32 NVS 中，不会显示在网页上。</div>"
"</div><script>"
"function fmt(ms){if(!ms)return '--:--';let s=Math.floor(ms/1000);"
"return Math.floor(s/60)+':'+String(s%60).padStart(2,'0');}"
"function set(id,v,cls){let e=document.getElementById(id);e.textContent=v;e.className=cls||'';}"
"async function tick(){try{let j=await(await fetch('/api/status')).json();"
"set('ip',j.ip);set('ssid',j.ssid);set('rssi',j.rssi+' dBm',j.rssi>-60?'ok':'warn');"
"set('saved',j.saved+' / 8');set('uptime',Math.floor(j.uptime/60)+' 分钟');"
"set('account',j.account_ok?j.nickname:'未登录',j.account_ok?'ok':'bad');"
"set('uid',j.uid||'-');set('cookie',j.cookie_len?('已保存 '+j.cookie_len+' 字节'):'未配置',j.cookie_len?'ok':'bad');"
"set('vip',j.account_ok?(j.vip_type>=100?'黑胶VIP':(j.vip_type>0?'VIP':'普通用户')):'未登录',j.account_ok?'ok':'bad');"
"set('quality',j.quality);set('player',j.state,j.player===5?'bad':(j.player===3?'ok':''));"
"set('progress',fmt(j.pos)+' / '+fmt(j.dur));set('volume',j.volume+'%');"
"set('format',j.rate?(j.rate/1000).toFixed(1)+' kHz / '+j.bits+' bit':'-');"
"set('song',j.song||'-');set('error',j.error||'-',j.error?'bad':'');"
"set('heap',(j.heap/1024).toFixed(0)+' KB');set('psram',(j.psram/1048576).toFixed(1)+' MB');"
"}catch(e){set('error','后台连接中断');}}"
"async function refreshAccount(){await fetch('/api/account/refresh',{method:'POST'});tick();}"
"tick();setInterval(tick,2000);"
"</script></body></html>";

static const char LOGIN_HTML[] =
"<!doctype html><html lang=zh-CN><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>网易云登录</title><style>"
"*{box-sizing:border-box}body{margin:0;background:#0e1117;color:#e8eaf0;font-family:-apple-system,'Segoe UI',Roboto,sans-serif}"
".wrap{max-width:520px;margin:0 auto;padding:26px 18px 48px;text-align:center}"
"h1{font-size:24px;margin:0 0 4px}.sub{color:#8b93a7;font-size:13px;margin:0 0 18px}"
".card{background:#171c26;border:1px solid #262d3b;border-radius:18px;padding:18px;margin-top:14px}"
"h2{font-size:15px;color:#ff5c7a;margin:0 0 12px;text-align:left}"
".qrbox{width:290px;height:290px;max-width:100%;margin:0 auto;background:#fff;border-radius:14px;display:flex;align-items:center;justify-content:center;overflow:hidden}"
".qrbox img{width:100%;height:100%;display:none}.placeholder{color:#6b7385;font-size:13px;padding:20px}"
"#status{font-size:14px;margin:16px 0 6px;min-height:22px;color:#ffb86b}"
"#status.ok{color:#6ee7a8}#status.bad{color:#ff7a90}"
"#cookieStatus{text-align:left;font-size:13px;line-height:1.55;min-height:20px;color:#ffb86b;margin-bottom:8px;word-break:break-all}"
"#cookieStatus.ok{color:#6ee7a8}#cookieStatus.bad{color:#ff7a90}"
"textarea{width:100%;min-height:92px;background:#0e1117;color:#e8eaf0;border:1px solid #303849;border-radius:10px;"
"padding:10px 11px;font-size:12px;font-family:ui-monospace,Consolas,monospace;outline:none;resize:vertical}"
"textarea:focus{border-color:#ff5c7a}"
"button{border:0;border-radius:10px;padding:12px 20px;font-size:14px;font-weight:600;cursor:pointer;background:#ff5c7a;color:#fff}"
"button.ghost{background:#222a38;color:#cfd6e6}"
".actions{display:flex;gap:10px;justify-content:center;margin-top:14px;flex-wrap:wrap}"
"a{color:#8fc7ff;font-size:13px;text-decoration:none}.foot{color:#697286;font-size:12px;line-height:1.8;margin-top:16px}"
"</style></head><body><div class=wrap><h1>网易云音乐登录</h1>"
"<p class=sub>扫码登录，或直接粘贴 Cookie</p>"
"<div class=card><div class=qrbox><span class=placeholder id=placeholder>正在生成二维码…</span><img id=qr alt='网易云登录二维码'></div>"
"<div id=status>请稍候…</div>"
"<div class=actions><button class=ghost onclick=start()>刷新二维码</button><a href='/'>返回调试后台</a></div></div>"
"<div class=card><h2>直接输入 Cookie</h2>"
"<div id=cookieStatus>粘贴 Cookie 后会自动验证账号名称和会员等级</div>"
"<textarea id=cookieInput spellcheck=false autocomplete=off placeholder='MUSIC_U=...; __csrf=...'></textarea>"
"<div class=actions><button onclick=saveCookie()>验证并保存 Cookie</button></div></div>"
"<div class=foot>二维码由 ESP32 本机生成，登录请求直接发往网易云。<br>"
"Cookie 只写入设备 NVS，不会在后台其他页面显示。</div>"
"</div><script>"
"let key='',timer=null,valSeq=0,valTimer=null;"
"function st(t,cls){let e=document.getElementById('status');e.textContent=t;e.className=cls||'';}"
"function cst(t,cls){let e=document.getElementById('cookieStatus');e.textContent=t;e.className=cls||'';}"
"async function start(){if(timer){clearTimeout(timer);timer=null;}key='';document.getElementById('qr').style.display='none';"
"document.getElementById('placeholder').style.display='block';document.getElementById('placeholder').textContent='正在生成二维码…';"
"st('正在向网易云请求二维码…');"
"try{let r=await fetch('/api/login/start',{method:'POST'});let j=await r.json();if(!j.ok){st(j.error||'生成失败','bad');return;}"
"key=j.key;let img=document.getElementById('qr');img.onload=()=>{document.getElementById('placeholder').style.display='none';img.style.display='block';};"
"img.onerror=()=>{st('二维码图片加载失败','bad');};img.src='/login/qr.svg?key='+encodeURIComponent(key);st('等待扫码…');poll();"
"}catch(e){st('无法连接设备后台','bad');}}"
"async function poll(){if(!key)return;try{let r=await fetch('/api/login/status?key='+encodeURIComponent(key));let j=await r.json();"
"if(j.code===801){st('等待扫码…');}else if(j.code===802){st('已扫码，请在手机确认登录…');}"
"else if(j.code===803){st('登录成功：'+j.nickname,'ok');document.getElementById('qr').style.display='none';"
"document.getElementById('placeholder').style.display='block';document.getElementById('placeholder').textContent='登录成功';return;}"
"else if(j.code===800){st('二维码已过期，请刷新二维码','bad');return;}else{st(j.error||'登录失败','bad');return;}"
"timer=setTimeout(poll,2000);}catch(e){st('登录状态查询中断','bad');}}"
"function cookieText(){return document.getElementById('cookieInput').value.trim();}"
"function showAccount(j,prefix){let s=prefix+(j.nickname||'')+' · '+(j.vip_label||'未知会员');if(j.vip_expire)s+=' · 到期 '+j.vip_expire;return s;}"
"async function validateCookie(v){let seq=++valSeq;cst('正在验证 Cookie…');"
"try{let r=await fetch('/api/login/validate',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({cookie:v})});"
"let j=await r.json();if(seq!==valSeq)return;if(j.ok){cst('可用：'+showAccount(j,''),'ok');}"
"else{cst('不可用：'+(j.error||'Cookie 无效'),'bad');}}"
"catch(e){if(seq===valSeq)cst('验证请求失败，检查设备网络','bad');}}"
"function onCookieInput(){clearTimeout(valTimer);let v=cookieText();"
"if(!v){cst('粘贴 Cookie 后会自动验证账号名称和会员等级');return;}"
"if(v.indexOf('MUSIC_U=')<0){cst('Cookie 中未找到 MUSIC_U','bad');return;}"
"if(v.length<30){cst('Cookie 长度不足','bad');return;}"
"cst('等待输入完成…');valTimer=setTimeout(()=>validateCookie(v),800);}"
"async function saveCookie(){let v=cookieText();if(!v){cst('请先粘贴 Cookie','bad');return;}"
"cst('正在验证并保存…');"
"try{let r=await fetch('/api/login/cookie',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({cookie:v})});"
"let j=await r.json();if(j.ok){cst(showAccount(j,'保存成功：'),'ok');setTimeout(()=>{location.href='/';},1500);}"
"else{cst('保存失败：'+(j.error||'Cookie 无效'),'bad');}}"
"catch(e){cst('保存请求失败','bad');}}"
"document.getElementById('cookieInput').addEventListener('input',onCookieInput);"
"window.addEventListener('load',start);"
"</script></body></html>;";

/* ------------------------------------------------------------------ */
/* handlers                                                           */
/* ------------------------------------------------------------------ */
static esp_err_t dashboard_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, DASHBOARD_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t login_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, LOGIN_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_get(httpd_req_t *req)
{
    char nick[64] = "";
    int64_t uid = 0;
    int vip_type = 0;
    bool account_ok = app_get_account_info(nick, sizeof(nick), &uid, &vip_type);
    char esc_nick[160], esc_ssid[160], esc_err[260], esc_quality[64];
    json_escape(nick, esc_nick, sizeof(esc_nick));
    json_escape(wifi_manager_ssid(), esc_ssid, sizeof(esc_ssid));
    json_escape(player_get_error(), esc_err, sizeof(esc_err));
    json_escape(config_quality_name(config_get_quality()), esc_quality, sizeof(esc_quality));

    int cookie_len = (int)strlen(config_get_cookie());
    player_state_t st = player_get_state();
    uint32_t pos = player_get_position_ms();
    uint32_t dur = player_get_duration_ms();
    int64_t song = player_get_song_id();
    uint32_t sample_rate = player_get_sample_rate();
    int bits_per_sample = player_get_bits_per_sample();
    int64_t uptime = esp_timer_get_time() / 1000000;

    char json[2048];
    int n = snprintf(json, sizeof(json),
        "{\"ip\":\"%s\",\"ssid\":\"%s\",\"rssi\":%d,\"saved\":%d,\"uptime\":%lld,"
        "\"heap\":%u,\"psram\":%u,\"player\":%d,\"state\":\"%s\",\"pos\":%u,\"dur\":%u,"
        "\"song\":%lld,\"error\":\"%s\",\"quality\":\"%s\",\"volume\":%d,"
        "\"cookie_len\":%d,\"account_ok\":%s,\"nickname\":\"%s\",\"uid\":%lld,\"vip_type\":%d,"
        "\"rate\":%u,\"bits\":%d,\"sd\":%s,\"sd_free\":%llu}",
        wifi_manager_ip(), esc_ssid, wifi_manager_rssi(), wifi_manager_saved_count(),
        (long long)uptime,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (int)st, state_name(st), (unsigned)pos, (unsigned)dur,
        (long long)song, esc_err, esc_quality, player_get_volume(), cookie_len,
        account_ok ? "true" : "false", esc_nick, (long long)uid, vip_type,
        (unsigned)sample_rate, bits_per_sample,
        sd_card_is_mounted() ? "true" : "false",
        (unsigned long long)sd_card_free_bytes());
    if (n >= (int)sizeof(json)) {
        return send_json(req, "{\"error\":\"status truncated\"}");
    }
    return send_json(req, json);
}

static esp_err_t login_start_post(httpd_req_t *req)
{
    if (!wifi_manager_connected()) {
        return send_json(req, "{\"ok\":false,\"error\":\"Wi-Fi 未连接\"}");
    }
    char key[160];
    esp_err_t err = ne_login_qr_start(key, sizeof(key));
    if (err != ESP_OK) {
        char esc[320];
        json_escape(ne_login_last_error(), esc, sizeof(esc));
        char json[420];
        snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}", esc);
        return send_json(req, json);
    }
    snprintf(s_login_key, sizeof(s_login_key), "%s", key);
    s_login_code = 0;
    s_login_nick[0] = 0;
    s_login_uid = 0;
    char esc[320];
    json_escape(key, esc, sizeof(esc));
    char json[420];
    snprintf(json, sizeof(json), "{\"ok\":true,\"key\":\"%s\"}", esc);
    return send_json(req, json);
}

static esp_err_t login_status_get(httpd_req_t *req)
{
    char key[160];
    if (!get_query_key(req, key, sizeof(key)) || strcmp(key, s_login_key) != 0) {
        return send_json(req, "{\"code\":-1,\"ok\":false,\"error\":\"二维码已失效，请刷新\"}");
    }
    if (s_login_code == 803) {
        char esc[160];
        json_escape(s_login_nick, esc, sizeof(esc));
        char json[320];
        snprintf(json, sizeof(json),
                 "{\"code\":803,\"ok\":true,\"nickname\":\"%s\",\"uid\":%lld}",
                 esc, (long long)s_login_uid);
        return send_json(req, json);
    }

    char nick[64] = "";
    int64_t uid = 0;
    int code = ne_login_qr_poll(key, nick, sizeof(nick), &uid);
    if (code == 803) {
        s_login_code = 803;
        snprintf(s_login_nick, sizeof(s_login_nick), "%s", nick);
        s_login_uid = uid;
    }
    char esc[200] = "";
    json_escape(code == 803 ? nick : ne_login_last_error(), esc, sizeof(esc));
    char json[420];
    if (code < 0) {
        snprintf(json, sizeof(json), "{\"code\":-1,\"ok\":false,\"error\":\"%s\"}", esc);
    } else if (code == 803) {
        snprintf(json, sizeof(json),
                 "{\"code\":803,\"ok\":true,\"nickname\":\"%s\",\"uid\":%lld}",
                 esc, (long long)uid);
    } else {
        snprintf(json, sizeof(json), "{\"code\":%d,\"ok\":true}", code);
    }
    return send_json(req, json);
}


static esp_err_t login_validate_post(httpd_req_t *req)
{
    char raw[COOKIE_MAX_LEN];
    if (!read_json_cookie(req, raw, sizeof(raw))) {
        return send_json(req, "{\"ok\":false,\"error\":\"缺少 Cookie\"}");
    }
    char json[1024];
    cookie_result(raw, false, json, sizeof(json));
    return send_json(req, json);
}

static esp_err_t login_cookie_post(httpd_req_t *req)
{
    char raw[COOKIE_MAX_LEN];
    if (!read_json_cookie(req, raw, sizeof(raw))) {
        return send_json(req, "{\"ok\":false,\"error\":\"缺少 Cookie\"}");
    }
    char json[1024];
    cookie_result(raw, true, json, sizeof(json));
    return send_json(req, json);
}

static esp_err_t qr_svg_get(httpd_req_t *req)
{
    char key[160];
    if (!get_query_key(req, key, sizeof(key)) || strcmp(key, s_login_key) != 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "QR not found");
        return ESP_FAIL;
    }
    char url[256];
    snprintf(url, sizeof(url), "https://music.163.com/login?codekey=%s", key);
    char *svg = make_qr_svg(url);
    if (!svg) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "QR failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/svg+xml");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, svg, HTTPD_RESP_USE_STRLEN);
    heap_caps_free(svg);
    return err;
}


static esp_err_t player_post(httpd_req_t *req)
{
    char query[256] = "";
    char action[16] = "play";
    char idbuf[32] = "0";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "action", action, sizeof(action));
        httpd_query_key_value(query, "id", idbuf, sizeof(idbuf));
    }
    if (strcmp(action, "stop") == 0) {
        player_stop();
        return send_json(req, "{\"ok\":true,\"action\":\"stop\"}");
    }
    if (strcmp(action, "pause") == 0) {
        player_toggle_pause();
        return send_json(req, "{\"ok\":true,\"action\":\"pause\"}");
    }
    if (strcmp(action, "volume") == 0) {
        player_set_volume(atoi(idbuf));
        return send_json(req, "{\"ok\":true,\"action\":\"volume\"}");
    }
    long long id = atoll(idbuf);
    if (id <= 0) return send_json(req, "{\"ok\":false,\"error\":\"id required\"}");
    player_play((int64_t)id, 0, config_get_quality());
    return send_json(req, "{\"ok\":true,\"action\":\"play\"}");
}

static esp_err_t account_refresh_post(httpd_req_t *req)
{
    net_req_t r = {.type = NET_ACCOUNT};
    bool ok = net_request(&r);
    return send_json(req, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"队列已满\"}");
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* ------------------------------------------------------------------ */
esp_err_t web_server_start(void)
{
    if (s_server) return ESP_OK;
    if (!wifi_manager_connected() || wifi_manager_portal_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 16;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = dashboard_get},
        {.uri = "/login", .method = HTTP_GET, .handler = login_get},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_get},
        {.uri = "/api/login/start", .method = HTTP_POST, .handler = login_start_post},
        {.uri = "/api/login/status", .method = HTTP_GET, .handler = login_status_get},
        {.uri = "/api/login/validate", .method = HTTP_POST, .handler = login_validate_post},
        {.uri = "/api/login/cookie", .method = HTTP_POST, .handler = login_cookie_post},
        {.uri = "/login/qr.svg", .method = HTTP_GET, .handler = qr_svg_get},
        {.uri = "/api/account/refresh", .method = HTTP_POST, .handler = account_refresh_post},
        {.uri = "/api/player", .method = HTTP_POST, .handler = player_post},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_server, &uris[i]);
    }
    ESP_LOGI(TAG, "LAN dashboard: http://%s/", wifi_manager_ip());
    return ESP_OK;
}

void web_server_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
        ESP_LOGI(TAG, "LAN dashboard stopped");
    }
}

bool web_server_running(void)
{
    return s_server != NULL;
}

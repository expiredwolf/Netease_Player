#include "web_access.h"
#include "esp_random.h"
#include <stdio.h>
#include <string.h>

void web_random_hex(char *out, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    uint32_t word = 0;
    for (size_t i = 0; i + 1 < size; i++) {
        if (i % 8 == 0) word = esp_random();
        out[i] = digits[word & 0xf];
        word >>= 4;
    }
    out[size - 1] = '\0';
}

bool web_header_is(httpd_req_t *req, const char *name, const char *expected)
{
    char actual[64];
    size_t len = strlen(expected);
    if (len >= sizeof(actual) || httpd_req_get_hdr_value_len(req, name) != len ||
        httpd_req_get_hdr_value_str(req, name, actual, sizeof(actual)) != ESP_OK) {
        return false;
    }
    unsigned diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= (unsigned char)actual[i] ^ (unsigned char)expected[i];
    }
    return diff == 0;
}

bool web_request_is_local(httpd_req_t *req, const char *ip)
{
    char host[24], origin[32];
    snprintf(host, sizeof(host), "%s:80", ip);
    if (!web_header_is(req, "Host", ip) && !web_header_is(req, "Host", host)) {
        return false;
    }
    char supplied[64];
    esp_err_t err = httpd_req_get_hdr_value_str(req, "Origin", supplied, sizeof(supplied));
    if (err == ESP_ERR_NOT_FOUND) return true;
    if (err != ESP_OK) return false;
    snprintf(origin, sizeof(origin), "http://%s", ip);
    if (strcmp(supplied, origin) == 0) return true;
    snprintf(origin, sizeof(origin), "http://%s", host);
    return strcmp(supplied, origin) == 0;
}

void web_private_response(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
                       "default-src 'self'; script-src 'self' 'unsafe-inline'; "
                       "style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; "
                       "base-uri 'none'; form-action 'self'; object-src 'none'");
}

#pragma once

#include "esp_http_server.h"

void web_random_hex(char *out, size_t size);
bool web_header_is(httpd_req_t *req, const char *name, const char *expected);
bool web_request_is_local(httpd_req_t *req, const char *ip);
void web_private_response(httpd_req_t *req);

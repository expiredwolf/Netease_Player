#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#pragma once

typedef void (*wifi_progress_cb_t)(int attempt, int total, const char *ssid);

esp_err_t wifi_manager_init(void);
/* Try saved networks in most-recent-first order. timeout_ms is per network. */
esp_err_t wifi_manager_connect(int timeout_ms);
void wifi_manager_set_progress_cb(wifi_progress_cb_t cb);
int wifi_manager_saved_count(void);
bool wifi_manager_connected(void);
bool wifi_manager_portal_active(void);
esp_err_t wifi_manager_start_portal(void);
void wifi_manager_stop_portal(void);
const char *wifi_manager_ip(void);
const char *wifi_manager_ssid(void);
const char *wifi_manager_ap_ssid(void);
const char *wifi_manager_ap_pass(void);
int wifi_manager_rssi(void);
void wifi_manager_time(char *buf, size_t len);
bool wifi_manager_wait_time(uint32_t timeout_ms);

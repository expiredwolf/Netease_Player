#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#pragma once

esp_err_t config_store_init(void);

/* Wi-Fi: up to 8 networks, most recently connected first. */
#define WIFI_MAX_NETWORKS 8
#define WIFI_SSID_LEN     33
#define WIFI_PASS_LEN     65

typedef struct {
    char ssid[WIFI_SSID_LEN];
    char pass[WIFI_PASS_LEN];
} wifi_network_t;

int config_get_wifi_networks(wifi_network_t *out, int max);
esp_err_t config_add_wifi_network(const char *ssid, const char *pass);
esp_err_t config_mark_wifi_connected(const char *ssid);
esp_err_t config_remove_wifi_network(const char *ssid);
bool config_get_wifi(char *ssid, size_t ssid_len, char *pass, size_t pass_len);
esp_err_t config_set_wifi(const char *ssid, const char *pass);

/* NetEase credentials are stored in NVS. */
bool config_get_cookie(char *out, size_t out_len);
bool config_has_cookie(void);
uint32_t config_cookie_generation(void);
bool config_cookie_normalize(const char *in, char *out, size_t out_len);
esp_err_t config_set_cookie(const char *cookie);
esp_err_t config_clear_cookie(void);

/* Player settings */
int  config_get_volume(void);
void config_set_volume(int volume);
int  config_get_brightness(void);
void config_set_brightness(int brightness);
enum {
    QUALITY_STANDARD = 0,
    QUALITY_EXHIGH,
    QUALITY_LOSSLESS,
    QUALITY_JYEFFECT,
    QUALITY_JYMASTER,
    QUALITY_COUNT,
};

int  config_get_quality(void);
void config_set_quality(int quality);
const char *config_quality_name(int quality);
const char *config_quality_level(int quality);

/* Misc */
esp_err_t config_set_str(const char *key, const char *value);
int config_get_int(const char *key, int def);
void config_set_int(const char *key, int value);

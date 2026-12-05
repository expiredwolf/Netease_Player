#include "input.h"
#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "input";

typedef struct {
    gpio_num_t pin;
    input_key_t key;
    bool repeat;
    bool raw;
    bool stable;
    TickType_t changed_at;
    TickType_t pressed_at;
    TickType_t last_repeat;
} key_state_t;

static key_state_t s_keys[] = {
    {PIN_JOY_UP,     KEY_UP,     true,  false, false, 0, 0, 0},
    {PIN_JOY_DOWN,   KEY_DOWN,   true,  false, false, 0, 0, 0},
    {PIN_JOY_LEFT,   KEY_LEFT,   true,  false, false, 0, 0, 0},
    {PIN_JOY_RIGHT,  KEY_RIGHT,  true,  false, false, 0, 0, 0},
    {PIN_JOY_CENTER, KEY_CENTER, false, false, false, 0, 0, 0},
    {PIN_BTN_BACK,   KEY_BACK,   false, false, false, 0, 0, 0},
    {PIN_BTN_PLAY,   KEY_PLAY,   false, false, false, 0, 0, 0},
    {PIN_BTN_NEXT,   KEY_NEXT,   false, false, false, 0, 0, 0},
    {PIN_BTN_FAV,    KEY_FAV,    false, false, false, 0, 0, 0},
};

static QueueHandle_t s_queue;

static void scan_task(void *arg)
{
    (void)arg;
    const TickType_t debounce = pdMS_TO_TICKS(20);
    const TickType_t repeat_delay = pdMS_TO_TICKS(550);
    const TickType_t repeat_period = pdMS_TO_TICKS(140);

    for (;;) {
        TickType_t now = xTaskGetTickCount();
        for (size_t i = 0; i < sizeof(s_keys) / sizeof(s_keys[0]); i++) {
            key_state_t *k = &s_keys[i];
            bool raw = gpio_get_level(k->pin) == 0;  /* active low */
            if (raw != k->raw) {
                k->raw = raw;
                k->changed_at = now;
            }
            if (k->raw != k->stable && (now - k->changed_at) >= debounce) {
                k->stable = k->raw;
                if (k->stable) {
                    k->pressed_at = now;
                    k->last_repeat = now;
                    input_event_t ev = {.key = k->key, .action = INPUT_PRESS};
                    xQueueSend(s_queue, &ev, 0);
                } else {
                    input_event_t ev = {.key = k->key, .action = INPUT_RELEASE};
                    xQueueSend(s_queue, &ev, 0);
                }
            }
            if (k->stable && k->repeat && (now - k->pressed_at) >= repeat_delay &&
                (now - k->last_repeat) >= repeat_period) {
                k->last_repeat = now;
                input_event_t ev = {.key = k->key, .action = INPUT_REPEAT};
                xQueueSend(s_queue, &ev, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t input_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    for (size_t i = 0; i < sizeof(s_keys) / sizeof(s_keys[0]); i++) {
        cfg.pin_bit_mask |= 1ULL << s_keys[i].pin;
    }
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) return err;

    s_queue = xQueueCreate(32, sizeof(input_event_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    xTaskCreatePinnedToCore(scan_task, "input", 3072, NULL, 5, NULL, 0);
    ESP_LOGI(TAG, "9 keys initialized (PREV replaced by SD D0)");
    return ESP_OK;
}

QueueHandle_t input_get_queue(void)
{
    return s_queue;
}

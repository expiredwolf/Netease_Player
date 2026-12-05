#include "display.h"
#include "board.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lvgl_port.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include <string.h>

static const char *TAG = "display";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static bool s_ready;

/* Motion blur: blend the new full-frame buffer with the previous frame.
 * Static content converges immediately; scrolling text/animations get a
 * short trail that makes 30 fps movement look smoother. */
static uint16_t *s_blur_prev;
static size_t s_blur_pixels;

void lvgl_port_motion_blur(uint16_t *buf, size_t pixels)
{
    if (!buf || pixels == 0) return;
    if (!s_blur_prev || s_blur_pixels != pixels) {
        uint16_t *p = heap_caps_malloc(pixels * sizeof(uint16_t),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) return;
        if (s_blur_prev) heap_caps_free(s_blur_prev);
        s_blur_prev = p;
        s_blur_pixels = pixels;
        memcpy(s_blur_prev, buf, pixels * sizeof(uint16_t));
        return;
    }
    /* 81% new frame + 19% previous frame. */
    const int A = 208;
    for (size_t i = 0; i < pixels; i++) {
        uint16_t n = buf[i];
        uint16_t p = s_blur_prev[i];
        int r = ((((n >> 11) & 0x1F) * A + ((p >> 11) & 0x1F) * (256 - A)) >> 8);
        int g = ((((n >> 5) & 0x3F) * A + ((p >> 5) & 0x3F) * (256 - A)) >> 8);
        int b = (((n & 0x1F) * A + (p & 0x1F) * (256 - A)) >> 8);
        uint16_t v = (uint16_t)((r << 11) | (g << 5) | b);
        buf[i] = v;
        s_blur_prev[i] = v;
    }
}

static void backlight_init(void)
{
    const ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    const ledc_channel_config_t channel_cfg = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_cfg));
}

void display_set_backlight(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    uint32_t duty = (uint32_t)((1023 * percent) / 100);
#if LCD_BL_ON_LEVEL == 0
    duty = 1023 - duty;
#endif
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_err_t display_init(void)
{
    if (s_ready) return ESP_OK;

    ESP_LOGI(TAG, "ST7789 240x240: SCLK=%d MOSI=%d CS=%d DC=%d RST=%d BL=%d",
             PIN_LCD_SCLK, PIN_LCD_MOSI, PIN_LCD_CS, PIN_LCD_DC,
             PIN_LCD_RST, PIN_LCD_BL);

    backlight_init();
    display_set_backlight(0);

    const spi_bus_config_t bus_cfg = {
        .sclk_io_num = PIN_LCD_SCLK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * 8 * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO),
                        TAG, "spi bus init");

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = PIN_LCD_DC,
        .spi_mode = LCD_SPI_MODE,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                                 &io_cfg, &s_io),
                        TAG, "panel io");

    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ORDER ? LCD_RGB_ELEMENT_ORDER_BGR
                                       : LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
        .flags.reset_active_high = 0,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel),
                        TAG, "panel create");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
#if LCD_INVERT_COLOR
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "invert");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, 0, 0), TAG, "gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "disp on");

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 12288;
    lvgl_cfg.timer_period_ms = 2;
    /* Keep the UI/decoder on separate cores: core 1 is dedicated to the
     * I2S/FLAC pipeline so hi-res playback is not preempted by LVGL. */
    lvgl_cfg.task_affinity = 0;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "lvgl port init");

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = s_io,
        .panel_handle = s_panel,
        /* Full-screen double buffering: LVGL renders a complete frame and
         * sends it in one SPI transfer.  This avoids the partial-strip
         * updates that caused visible tearing during scrolling. */
        .buffer_size = LCD_H_RES * LCD_V_RES,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .rotation = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            .buff_spiram = true,
            .swap_bytes = true,
            .full_refresh = true,
        },
    };
    s_disp = lvgl_port_add_disp(&disp_cfg);
    if (!s_disp) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return ESP_FAIL;
    }

    s_ready = true;
    display_set_backlight(100);
    ESP_LOGI(TAG, "display ready");
    return ESP_OK;
}

bool display_is_ready(void)
{
    return s_ready;
}

bool display_lvgl_lock(uint32_t timeout_ms)
{
    return s_ready && lvgl_port_lock(timeout_ms);
}

void display_lvgl_unlock(void)
{
    if (s_ready) lvgl_port_unlock();
}

struct _lv_display_t *display_get_lvgl(void)
{
    return s_disp;
}

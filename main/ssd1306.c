#include "ssd1306.h"
#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "ssd1306";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_fb[8][SSD1306_WIDTH];

static esp_err_t write_cmds(const uint8_t *cmds, size_t n)
{
    uint8_t buf[32];
    if (n + 1 > sizeof(buf)) return ESP_ERR_INVALID_ARG;
    buf[0] = 0x00;
    memcpy(&buf[1], cmds, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 100);
}

static esp_err_t init_sequence(void)
{
    static const uint8_t seq[] = {
        0xAE,       /* off */
        0xD5, 0x80, /* clock div */
        0xA8, 0x3F, /* multiplex 64 */
        0xD3, 0x00, /* display offset */
        0x40,       /* start line 0 */
        0x8D, 0x14, /* charge pump on */
#if !OLED_SH1106
        0x20, 0x00, /* horizontal addressing */
#endif
        0xA1,       /* segment remap */
        0xC8,       /* COM scan dec */
        0xDA, 0x12, /* COM pins */
        0x81, 0xCF, /* contrast */
        0xD9, 0xF1, /* precharge */
        0xDB, 0x40, /* VCOMH */
        0xA4,       /* display follows RAM */
        0xA6,       /* normal */
        0x2E,       /* deactivate scroll */
        0xAF,       /* on */
    };
    return write_cmds(seq, sizeof(seq));
}

esp_err_t ssd1306_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = OLED_I2C_PORT,
        .sda_io_num = PIN_OLED_SDA,
        .scl_io_num = PIN_OLED_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t addr = OLED_I2C_ADDR;
    if (i2c_master_probe(s_bus, addr, 100) != ESP_OK) {
        if (i2c_master_probe(s_bus, 0x3D, 100) == ESP_OK) {
            addr = 0x3D;
        } else {
            ESP_LOGE(TAG, "no SSD1306 found at 0x3C/0x3D");
            return ESP_ERR_NOT_FOUND;
        }
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = OLED_I2C_FREQ_HZ,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) return err;

    err = init_sequence();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "init at 400 kHz failed, retrying at 100 kHz");
        i2c_master_bus_rm_device(s_dev);
        dev_cfg.scl_speed_hz = 100000;
        i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
        err = init_sequence();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init sequence failed: %s", esp_err_to_name(err));
        return err;
    }
    ssd1306_clear();
    ssd1306_flush();
    ESP_LOGI(TAG, "SSD1306 ready at 0x%02X", addr);
    return ESP_OK;
}

void ssd1306_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

void ssd1306_fill(uint8_t color)
{
    memset(s_fb, color ? 0xFF : 0x00, sizeof(s_fb));
}

void ssd1306_draw_pixel(int x, int y, uint8_t color)
{
    if (x < 0 || x >= SSD1306_WIDTH || y < 0 || y >= SSD1306_HEIGHT) return;
    if (color) s_fb[y / 8][x] |= (uint8_t)(1u << (y & 7));
    else s_fb[y / 8][x] &= (uint8_t)~(1u << (y & 7));
}

void ssd1306_draw_hline(int x, int y, int w, uint8_t color)
{
    for (int i = 0; i < w; i++) ssd1306_draw_pixel(x + i, y, color);
}

void ssd1306_draw_vline(int x, int y, int h, uint8_t color)
{
    for (int i = 0; i < h; i++) ssd1306_draw_pixel(x, y + i, color);
}

void ssd1306_draw_rect(int x, int y, int w, int h, uint8_t color)
{
    ssd1306_draw_hline(x, y, w, color);
    ssd1306_draw_hline(x, y + h - 1, w, color);
    ssd1306_draw_vline(x, y, h, color);
    ssd1306_draw_vline(x + w - 1, y, h, color);
}

void ssd1306_fill_rect(int x, int y, int w, int h, uint8_t color)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            ssd1306_draw_pixel(x + i, y + j, color);
        }
    }
}

void ssd1306_invert_rect(int x, int y, int w, int h)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int px = x + i, py = y + j;
            if (px < 0 || px >= SSD1306_WIDTH || py < 0 || py >= SSD1306_HEIGHT) continue;
            s_fb[py / 8][px] ^= (uint8_t)(1u << (py & 7));
        }
    }
}

esp_err_t ssd1306_flush(void)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t buf[SSD1306_WIDTH + 1];
    buf[0] = 0x40;
    for (int page = 0; page < 8; page++) {
        uint8_t cmds[] = {
            (uint8_t)(0xB0 | page),
#if OLED_SH1106
            0x02, 0x10,   /* SH1106 RAM has a 2-column offset */
#else
            0x00, 0x10,
#endif
        };
        esp_err_t err = write_cmds(cmds, sizeof(cmds));
        if (err != ESP_OK) return err;
        memcpy(&buf[1], s_fb[page], SSD1306_WIDTH);
        err = i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

void ssd1306_set_contrast(uint8_t contrast)
{
    uint8_t cmds[] = {0x81, contrast};
    write_cmds(cmds, sizeof(cmds));
}

void ssd1306_display_on(bool on)
{
    uint8_t cmd = on ? 0xAF : 0xAE;
    write_cmds(&cmd, 1);
}

void ssd1306_debug_dump(void)
{
    char line[SSD1306_WIDTH + 1];
    for (int y = 0; y < SSD1306_HEIGHT; y++) {
        for (int x = 0; x < SSD1306_WIDTH; x++) {
            line[x] = (s_fb[y / 8][x] & (1u << (y & 7))) ? '#' : '.';
        }
        line[SSD1306_WIDTH] = 0;
        printf("%s\n", line);
    }
}

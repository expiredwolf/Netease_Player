idf_component_register(
    SRCS
        "app_main.c"
        "app.c"
        "debug_shell.c"
        "usb_otg.c"
        "display.c"
        "ui_lvgl.c"
        "sd_card.c"
        "net_task.c"
        "input.c"
        "config_store.c"
        "wifi_manager.c"
        "portal.c"
        "http_util.c"
        "netease_crypto.c"
        "netease.c"
        "audio_player.c"
        "lyrics.c"
        "local_media.c"
        "download.c"
        "cover_cache.c"
        "fonts/lv_font_common_16.c"
        "fonts/lv_font_ext_16.c"
        "assets/music_icon.c"
        "ime.c"
        "netease_login.c"
        "web_server.c"
        "web_access.c"
    INCLUDE_DIRS "."
    REQUIRES
        nvs_flash
        esp_wifi
        esp_event
        esp_netif
        esp_http_client
        esp_http_server
        esp_timer
        esp_driver_i2s
        esp_driver_spi
        esp_driver_ledc
        esp_driver_usb_serial_jtag
        esp_lcd
        esp_lvgl_port
        lvgl
        espressif__esp_tinyusb
        sdmmc
        fatfs
        mbedtls
        esp-tls
        cjson
        qrcodegen
    EMBED_TXTFILES "music_chain.pem"
)

set(NETEASE_LCD_SCLK "38" CACHE STRING "ST7789 SCLK GPIO: 38 (original wiring) or 2")
set(NETEASE_LCD_SPI_MHZ "40" CACHE STRING "ST7789 SPI clock request in MHz")
option(NETEASE_DAC_BCK_PLL "Use PCM5102A three-wire I2S with its SCK held low" OFF)

if(NOT NETEASE_LCD_SCLK MATCHES "^(2|38)$")
    message(FATAL_ERROR "NETEASE_LCD_SCLK must be 2 or 38")
endif()
if(NOT NETEASE_LCD_SPI_MHZ MATCHES "^[1-9][0-9]?$" OR NETEASE_LCD_SPI_MHZ GREATER 40)
    message(FATAL_ERROR "NETEASE_LCD_SPI_MHZ must be an integer from 1 to 40")
endif()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    NETEASE_LCD_SCLK=${NETEASE_LCD_SCLK}
    NETEASE_LCD_SPI_MHZ=${NETEASE_LCD_SPI_MHZ}
    NETEASE_DAC_BCK_PLL=$<BOOL:${NETEASE_DAC_BCK_PLL}>
)

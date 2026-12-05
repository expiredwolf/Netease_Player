#include <stdint.h>

/* ======================================================================
 * ESP32-S3-N16R8  "Netease_Player" board pin map
 *
 * 1.54" ST7789 240x240 (SPI) + PCM5102A (I2S) + SD card (SDMMC 1-bit)
 * + 5-way switch + tactile buttons.
 *
 * GPIO 26..37 are reserved for the in-package octal PSRAM/flash on
 * N16R8 modules and are deliberately avoided.  GPIO 19/20 are native
 * USB and 43/44 are UART0.  GPIO 38..42 are the JTAG pins; using them
 * as LCD GPIO means on-chip JTAG is unavailable, but the USB-Serial/
 * JTAG console on GPIO19/20 still works.
 * ====================================================================== */

/* PCM5102A I2S DAC
 * SCK/MCLK is normally tied to GND on the common purple PCM5102A
 * breakout (internal PLL).  If your board wires MCLK, use PIN_I2S_MCLK. */
#define PIN_I2S_MCLK        4
#define PIN_I2S_BCLK        5
#define PIN_I2S_LRCK        6
#define PIN_I2S_DOUT        7
#define PIN_DAC_XSMT        1   /* soft mute: low = mute, high = play */

/* 1.54" ST7789 240x240 SPI display */
#define LCD_HOST            SPI2_HOST
#define LCD_H_RES           240
#define LCD_V_RES           240
#define LCD_PIXEL_CLOCK_HZ  (40 * 1000 * 1000)
#define LCD_SPI_MODE        0
#define PIN_LCD_SCLK        38
#define PIN_LCD_MOSI        39
#define PIN_LCD_CS          40
#define PIN_LCD_DC          41
#define PIN_LCD_RST         42
#define PIN_LCD_BL          47
#define LCD_BL_ON_LEVEL     1
#define LCD_INVERT_COLOR    1
#define LCD_RGB_ORDER       0   /* 0 RGB, 1 BGR */

/* SD card, SDMMC 1-bit mode.  FAT32 and exFAT are both handled by
 * ESP-IDF FatFs.  Pull-ups are enabled internally; add 10k-47k external
 * pull-ups on CMD/D0 if the card is unstable. */
#define PIN_SD_CLK          8
#define PIN_SD_CMD          9
#define PIN_SD_D0           16   /* freed by dropping the separate PREV button */
#define PIN_WS2812          48   /* onboard RGB LED, not driven while SD is in use */
#define SD_MOUNT_POINT      "/sdcard"
#define SD_MUSIC_DIR        SD_MOUNT_POINT "/Music/Netease_Download"
#define SD_FONT_DIR         SD_MOUNT_POINT "/fonts"
#define SD_IME_DIR          SD_MOUNT_POINT "/ime"
#define SD_FULL_FONT_PATH   SD_FONT_DIR "/full.ttf"

/* Five-way navigation switch (common to GND, active low) */
#define PIN_JOY_UP          10
#define PIN_JOY_DOWN        11
#define PIN_JOY_LEFT        12
#define PIN_JOY_RIGHT       13
#define PIN_JOY_CENTER      14

/* Extra tactile buttons (other side to GND, active low) */
#define PIN_BTN_BACK        15
/* GPIO16 is now SD D0.  PREV is available on the 5-way LEFT key. */
#define PIN_BTN_PLAY        17
#define PIN_BTN_NEXT        18
#define PIN_BTN_FAV         21

/* Audio */
#define AUDIO_DEFAULT_VOLUME   60
#define AUDIO_RING_SIZE        (1024 * 1024)
#define AUDIO_PREBUFFER_BYTES  (256 * 1024)
#define AUDIO_LEVEL_DEFAULT    2   /* 0 standard, 1 exhigh, 2 lossless, 3 hires, 4 jymaster */

/* Application limits */
#define MAX_TRACKS            500
#define MAX_PLAYLISTS         64
#define TRACK_NAME_LEN        96
#define TRACK_ARTIST_LEN      64
#define TRACK_ALBUM_LEN       64
#define TRACK_COVER_LEN       256
#define PLAYLIST_NAME_LEN     80
#define COOKIE_MAX_LEN        2048
#define LYRIC_MAX_LEN         (96 * 1024)

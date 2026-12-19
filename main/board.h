#pragma once
/* What differs from one board to the next: the screen (or none), its pins and timing, touch, Ethernet.
 * Pick one in menuconfig (rm08head > Board). Everything else (the radio on the P4's high-speed USB, Wi-Fi on the
 * C6, the web page, CAT) is the same on every board.
 *
 * The C6's SDIO pins and reset are esp_hosted's own settings (sdkconfig.defaults): a board with different ones
 * needs its own sdkconfig.defaults.<board> as well as an entry here.
 *
 * Adding a board: copy a block below, fill in its pins and panel, add it to the choice in Kconfig.projbuild.
 * Limits today: the screens are drawn for 1024x600 (the classic view's button art and the Touch layout); another size
 * needs that work first: the #error below says so rather than drawing a broken screen. BOARD_ROTATE_180: the frame
 * buffer written turned (a panel mounted upside down) or as it scans (FB_X/FB_Y below). */

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#if defined(CONFIG_RM08HEAD_BOARD_HEADLESS)
/* No screen: a P4 + C6 board on the radio's USB, run from the browser page, CAT and OTA. Same pins as the
 * JC1060P470 for the rest (C6, Ethernet), with nothing on the display or touch. */
#define BOARD_NAME "headless"
#define BOARD_KEY "" /* no release build: no update check */
#define BOARD_HAS_DISPLAY 0
#define BOARD_HAS_TOUCH 0
#define BOARD_HAS_SPEAKER 0 /* listen in the browser */
#define BOARD_HAS_ETH 1
#define BOARD_ETH_PHY_ADDR 1
#define BOARD_ETH_PHY_RST 51
/* the drawing code still compiles against a screen size; nothing is drawn */
#define DISP_W 1024
#define DISP_H 600
#define BOARD_ROTATE_180 1

#elif defined(CONFIG_RM08HEAD_BOARD_WAVESHARE_7B)
/* Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: 7" EK79007 over 2-lane MIPI-DSI, 1024x600, GT911 touch, ES8311 speaker,
 * ESP32-C6 on the same SDIO pins as the Guition, no Ethernet. ESP32-P4 v3 silicon (boards/waveshare-7b.defaults).
 * From Waveshare's board definition (waveshare/waveshare_boards, esp32_p4_wifi6_touch_lcd_7b) and its examples. */
#define BOARD_NAME "Waveshare 7B"
#define BOARD_KEY "waveshare-7b" /* the release's manifest-KEY.json (tools/release.py) */
#define BOARD_HAS_DISPLAY 1
#define BOARD_HAS_TOUCH 1
#define BOARD_HAS_SPEAKER 1
#define BOARD_HAS_ETH 0
#define DISP_W 1024
#define DISP_H 600
#define BOARD_ROTATE_180 1 /* Waveshare's own UI runs this panel turned 180 too */
#define BOARD_LCD_EK79007 1
#define BOARD_LCD_RST 33
#define BOARD_LCD_BL 32
#define BOARD_LCD_BL_ACTIVE_LOW 1
#define BOARD_LCD_LDO_CHAN 3
#define BOARD_LCD_LDO_MV 2500
#define BOARD_LCD_LANES 2
#define BOARD_LCD_LANE_MBPS 1000
#define BOARD_LCD_DPI_MHZ 52
#define BOARD_LCD_HSYNC_PULSE 10
#define BOARD_LCD_HSYNC_BACK 160
#define BOARD_LCD_HSYNC_FRONT 160
#define BOARD_LCD_VSYNC_PULSE 1
#define BOARD_LCD_VSYNC_BACK 23
#define BOARD_LCD_VSYNC_FRONT 12
#define BOARD_TOUCH_SDA 7
#define BOARD_TOUCH_SCL 8
#define BOARD_TOUCH_TURNED 0 /* the GT911 reports in the turned picture's own coordinates */
#define BOARD_SPK_MCLK 13
#define BOARD_SPK_BCLK 12
#define BOARD_SPK_WS 10
#define BOARD_SPK_DOUT 9
#define BOARD_SPK_PA 53 /* the speaker amplifier's enable, active high */

#elif defined(CONFIG_RM08HEAD_BOARD_CROWPANEL_10_V1) || defined(CONFIG_RM08HEAD_BOARD_CROWPANEL_10_V2)
/* Elecrow CrowPanel Advanced 10.1" ESP32-P4 (DHE04310D): 10.1" EK79007 over 2-lane MIPI-DSI, 1024x600, not turned
 * (drawn as it scans), GT911 touch, ESP32-C6 on SDIO with D0-D3 the other way round from the Guition's
 * (boards/crowpanel-10*.defaults), no Ethernet. From Elecrow's repository (Elecrow-RD/CrowPanel-Advanced-10.1inch-
 * ESP32-P4-HMI-AI-Display-1024x600-IPS-Touch-Screen): example/V1.2 and V2.0, idf-code Lesson07 (panel), 05 (touch),
 * 12 (audio), 17 (C6), and V2.0's ESPHome configuration.
 *   V1.x: ESP32-P4 before v3, an NS4168 I2S amplifier (no codec), the C6's reset on 54.
 *   V2.0: ESP32-P4 v3.2, an ES8311 codec at 0x18 on the touch's bus, the C6's reset on 32. */
#define BOARD_HAS_DISPLAY 1
#define BOARD_HAS_TOUCH 1
#define BOARD_HAS_SPEAKER 1
#define BOARD_HAS_ETH 0
#define DISP_W 1024
#define DISP_H 600
#define BOARD_ROTATE_180 0 /* Elecrow's own UI runs it unturned, touch unswapped */
#define BOARD_LCD_EK79007 1
#define BOARD_LCD_RST -1 /* not driven by Elecrow's code */
#define BOARD_LCD_BL 31  /* PWM, active high (30 kHz in Elecrow's) */
#define BOARD_LCD_LDO_CHAN 3
#define BOARD_LCD_LDO_MV 2500
#define BOARD_LDO2_CHAN 4 /* the IO domain, as Elecrow's main.c */
#define BOARD_LDO2_MV 3300
#define BOARD_LCD_LANES 2
#define BOARD_LCD_LANE_MBPS 900
#define BOARD_LCD_DPI_MHZ 51
#define BOARD_LCD_HSYNC_PULSE 70
#define BOARD_LCD_HSYNC_BACK 160
#define BOARD_LCD_HSYNC_FRONT 160
#define BOARD_LCD_VSYNC_PULSE 10
#define BOARD_LCD_VSYNC_BACK 23
#define BOARD_LCD_VSYNC_FRONT 12
#define BOARD_TOUCH_SDA 45
#define BOARD_TOUCH_SCL 46
#define BOARD_TOUCH_TURNED 0
#define BOARD_SPK_BCLK 22
#define BOARD_SPK_WS 21
#define BOARD_SPK_DOUT 23
#define BOARD_SPK_PA 30 /* the amplifier's enable/CTRL, active low */
#define BOARD_SPK_PA_ACTIVE_LOW 1
#if defined(CONFIG_RM08HEAD_BOARD_CROWPANEL_10_V2)
#define BOARD_NAME "CrowPanel 10.1 V2"
#define BOARD_KEY "crowpanel-10"
#define BOARD_SPK_MCLK 24
#else
#define BOARD_NAME "CrowPanel 10.1 V1"
#define BOARD_KEY "crowpanel-10"
#define BOARD_SPK_MCLK -1
#define BOARD_SPK_CODEC 0 /* an NS4168 on I2S: samples straight out, the volume in software */
#endif

#else /* CONFIG_RM08HEAD_BOARD_JC1060P470_V2, the default (also the host renderer's) */
/* Guition JC1060P470 V2 (2026 "New Panel"): 7" JD9165 over 2-lane MIPI-DSI, 1024x600, GT911 touch, IP101 PHY */
#define BOARD_NAME "JC1060P470 V2"
#define BOARD_KEY "jc1060p470"
#define BOARD_HAS_DISPLAY 1
#define BOARD_HAS_TOUCH 1
#define BOARD_HAS_SPEAKER 1
#define DISP_W 1024
#define DISP_H 600
#define BOARD_ROTATE_180 1 /* mounted upside down */
#define BOARD_LCD_RST 0
#define BOARD_LCD_BL 23
#define BOARD_LCD_LDO_CHAN 3 /* the DSI PHY's supply */
#define BOARD_LCD_LDO_MV 2500
#define BOARD_LCD_LANES 2
#define BOARD_LCD_LANE_MBPS 750
#define BOARD_LCD_DPI_MHZ 52
#define BOARD_LCD_HSYNC_PULSE 24
#define BOARD_LCD_HSYNC_BACK 136
#define BOARD_LCD_HSYNC_FRONT 160
#define BOARD_LCD_VSYNC_PULSE 2
#define BOARD_LCD_VSYNC_BACK 21
#define BOARD_LCD_VSYNC_FRONT 12
#define BOARD_TOUCH_SDA 7 /* also the speaker codec's (ES8311) control bus */
#define BOARD_TOUCH_SCL 8
#define BOARD_TOUCH_TURNED 1 /* the GT911 reports in the panel's unturned coordinates */
#define BOARD_SPK_MCLK 13 /* the ES8311 speaker codec's I2S */
#define BOARD_SPK_BCLK 12
#define BOARD_SPK_WS 10
#define BOARD_SPK_DOUT 9
#define BOARD_SPK_PA 11 /* the NS4150 amplifier's enable */
#define BOARD_HAS_ETH 1
#define BOARD_ETH_PHY_ADDR 1
#define BOARD_ETH_PHY_RST 51
#endif

#ifndef BOARD_LCD_EK79007
#define BOARD_LCD_EK79007 0 /* else the JD9165 */
#endif
#ifndef BOARD_LCD_BL_ACTIVE_LOW
#define BOARD_LCD_BL_ACTIVE_LOW 0
#endif
#ifndef BOARD_LDO2_CHAN
#define BOARD_LDO2_CHAN 0 /* none: a second LDO channel some boards power their IO from */
#define BOARD_LDO2_MV 0
#endif
#ifndef BOARD_SPK_CODEC
#define BOARD_SPK_CODEC 1 /* an ES8311; 0 a plain I2S amplifier */
#endif
#ifndef BOARD_SPK_PA_ACTIVE_LOW
#define BOARD_SPK_PA_ACTIVE_LOW 0
#endif

/* The frame buffer's row and column for a point as the user sees it (draw.c, display.c) */
#if BOARD_ROTATE_180
#define FB_Y(y) (DISP_H - 1 - (y))
#define FB_X(x) (DISP_W - 1 - (x))
#define FB_RX(x, w) (DISP_W - (x) - (w)) /* a rect's left column in the frame buffer */
#define FB_RY(y, h) (DISP_H - (y) - (h))
#else
#define FB_Y(y) (y)
#define FB_X(x) (x)
#define FB_RX(x, w) (x)
#define FB_RY(y, h) (y)
#endif

#if DISP_W != 1024 || DISP_H != 600
#error "the screens are drawn for 1024x600: another size needs the layouts reworked first"
#endif

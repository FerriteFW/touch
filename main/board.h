#pragma once
/* What differs from one board to the next: the screen (or none), its pins and timing, touch, Ethernet.
 * Pick one in menuconfig (rm08head > Board). Everything else (the radio on the P4's high-speed USB, Wi-Fi on the
 * C6, the web page, CAT) is the same on every board.
 *
 * The C6's SDIO pins and reset are esp_hosted's own settings (sdkconfig.defaults): a board with different ones
 * needs its own sdkconfig.defaults.<board> as well as an entry here.
 *
 * Adding a board: copy a block below, fill in its pins and panel, add it to the choice in Kconfig.projbuild.
 * Limits today: the screens are drawn for 1024x600 (the classic view's button art and the Touch layout), and the
 * frame buffer is written rotated 180 (the panel is mounted upside down). Another size or rotation needs that
 * work first: the #errors below say so rather than drawing a broken screen. */

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#if defined(CONFIG_RM08HEAD_BOARD_HEADLESS)
/* No screen: a P4 + C6 board on the radio's USB, run from the browser page, CAT and OTA. Same pins as the
 * JC1060P470 for the rest (C6, Ethernet), with nothing on the display or touch. */
#define BOARD_NAME "headless"
#define BOARD_HAS_DISPLAY 0
#define BOARD_HAS_TOUCH 0
#define BOARD_HAS_SPEAKER 0 /* listen in the browser */
#define BOARD_ETH_PHY_ADDR 1
#define BOARD_ETH_PHY_RST 51
/* the drawing code still compiles against a screen size; nothing is drawn */
#define DISP_W 1024
#define DISP_H 600
#define BOARD_ROTATE_180 1

#else /* CONFIG_RM08HEAD_BOARD_JC1060P470_V2, the default (also the host renderer's) */
/* Guition JC1060P470 V2 (2026 "New Panel"): 7" JD9165 over 2-lane MIPI-DSI, 1024x600, GT911 touch, IP101 PHY */
#define BOARD_NAME "JC1060P470 V2"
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
#define BOARD_SPK_MCLK 13 /* the ES8311 speaker codec's I2S */
#define BOARD_SPK_BCLK 12
#define BOARD_SPK_WS 10
#define BOARD_SPK_DOUT 9
#define BOARD_ETH_PHY_ADDR 1
#define BOARD_ETH_PHY_RST 51
#endif

#if DISP_W != 1024 || DISP_H != 600
#error "the screens are drawn for 1024x600: another size needs the layouts reworked first"
#endif
#if !BOARD_ROTATE_180
#error "draw.c writes the frame buffer rotated 180: an unrotated panel needs that made a setting first"
#endif

#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The board's screen (board.h: DISP_W x DISP_H RGB565, drawn rotated 180). Coordinates here are as the user sees
 * the screen. On a board with no screen display_start() does nothing and every drawing call is a no-op. */
#include "board.h"
void display_start(void);
void display_splash(void);
void display_fill(int x, int y, int w, int h, uint16_t c);
/* src is a w x h RGB565 image; (sx..sx+sw, sy..sy+sh) of it is drawn at (dx, dy) scaled up by `scale`. */
void display_blit_scaled(const uint16_t *src, int w, int sx, int sy, int sw, int sh, int dx, int dy, int scale);
void display_backlight(int percent);
uint32_t display_frames(void);  /* frames the panel has been sent since boot */
int display_backlight_get(void);
void display_read_row(int y, uint16_t *out); /* the screen as shown, one row (/panel.bmp) */
void display_backlight_cap(int percent); /* dims below the user's level (night, idle); 100 lifts it */
void display_layout_set(int set);                            /* 0: the face buttons, 1: the mic keypad */
void display_layout(void);                                    /* the buttons screen, all up */
void display_layout_rect(int x, int y, int w, int h, bool down); /* one button, up or pressed */
void display_lock(void);   /* one page at a time: the UI's page switches and the mirror's redraws */
void display_unlock(void);
void display_clear(uint16_t c);
void display_icon(int which);
void display_icon_at(int which, int x, int y); /* icons.bin's, ICON_W x ICON_H: 4 no network, 5-8 Wi-Fi 1-4, 9 Ethernet, 10 with activity */  /* the top-right icon: 0 gear, 1 gear pressed, 2 close, 3 close pressed */
/* text in Barlow (FONT_H px tall times scale), anti-aliased onto bg; stops before max_w px (0: no limit).
 * Returns the x after the text. */
int display_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale, int max_w);
int display_text_width(const char *s, int scale);
#define RGB565(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))
enum { TINT_OFF, TINT_NIGHT, TINT_DAY, TINT_GROUND };
void display_tint(int mode, uint16_t ground); /* images in the Touch view's theme (draw.c) */
void display_round_rect(int x, int y, int w, int h, int r, uint16_t c);
/* fonts: 0 Barlow 30 pt (FONT_H), 1 SemiBold 46 pt, 2 SemiBold 112 pt (digits, '.', '-', '/', space only) */
/* 3-7: Ferrite's kit (Touch): JetBrains Mono Medium 24, Bold 28, Bold 40; Ferrite Mono Tight Bold 50 and 96 (digits) */
enum { FONT_SMALL, FONT_MID, FONT_BIG, FONT_T, FONT_TB, FONT_N, FONT_DM, FONT_DL };
void display_font_ink(int f, int *top, int *bottom); /* a '0''s inked rows in the glyph box */
int display_font_h(int f);
int display_text_f(int f, int x, int y, const char *s, uint16_t fg, uint16_t bg, int max_w);
int display_text_width_f(int f, const char *s);
/* Draw a whole area without flicker: everything drawn between these goes to a back buffer, then the area is copied
 * to the screen in one go. */
void display_offscreen_begin(void);
void display_offscreen_end(int x, int y, int w, int h);

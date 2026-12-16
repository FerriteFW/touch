#pragma once
#include <stdbool.h>
#include <stdint.h>
#define VIEW_ICON_X 804 /* the Radio/Touch icon in both headers, left of the network icon (NET_X 876) */
/* The Touch view (drive.c, drawn by touchview.c; "drive" in code and NVS): the radio's Home, entry and screens in
 * Ferrite's look with the radio's keys beside them, the panel's volume, night red and idle dimming. The UI task calls
 * these with the display locked. */
void drive_init(void);  /* at start: night mode and brightness from NVS */
void drive_open(void);  /* the page's background and Radio button (the UI draws the header's icons, then the body) */
void drive_draw_body(void); /* the cards and buttons */
void drive_brightness(int64_t now); /* every UI turn on any page: night and idle dimming */
void drive_header_button(bool down); /* on the main page's header */
bool drive_header_hit(int x, int y);
void drive_tick(int64_t now); /* every UI turn: what changed */
void drive_wake(void);  /* full brightness again (a touch anywhere, on any page) */
bool drive_night(void);
void drive_set_night(bool on); /* the UI task only (ui_request_night from elsewhere): night red, or the radio's theme */
int drive_theme(void);          /* the theme Touch draws in (TV_DARK .. TV_CYBER, touchview.h) */
int drive_theme_mode(void);     /* TV_MODE_RADIO, TV_MODE_NIGHT or TV_MODE_DAY */
void drive_set_theme_mode(int m);
bool drive_theme_stale(void);   /* the theme changed since the page was drawn (the radio's changed): redraw it */
uint16_t drive_colour(int token); /* a TV_C_* token in the theme now */
uint16_t drive_bg(void);
enum { DRIVE_LEAVE = 1, DRIVE_THEME = 2 };
/* the touch each turn: t held, fresh a new touch. Returns DRIVE_LEAVE (the view icon) or DRIVE_THEME (night). */
int drive_touch(bool t, int x, int y, bool fresh, int64_t now);

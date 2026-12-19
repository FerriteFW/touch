#pragma once
/* The Touch view's drawing (touchview.c): the radio's own Home and frequency entry, drawn from its Live View in
 * Ferrite's kit (JetBrains Mono, Ferrite Mono Tight, the theme's tokens, slot letters, the 20-segment meter, keycap
 * hints), and the radio's keys beside it. Pure drawing on display.c and head-core, so tools/host renders it on the PC.
 * drive.c owns touches, the radio and NVS. Live View reads happen with radio_live_lock held (by the caller). */
#include <stdbool.h>
#include <stdint.h>

#include "head_core.h"

/* the radio area (the Radio view's size, so the mirror fits at 2x) and the keys to its right */
#define TV_AREA_X 24
#define TV_AREA_Y 92
#define TV_AREA_W 640
#define TV_AREA_H 480
#define TV_KEYS_X 680
#define TV_KEYS_W 320
#define TV_NIGHT_X 732 /* the header's theme button, left of the view icon */
#define TV_NIGHT_Y 16
#define TV_NIGHT_S 60
/* the Touch view's status in the page's header (layout E, Dec 15): the radio's flags from the left, GPS, supply and
 * clock to the right, up to the header's buttons. The panel's alert goes in the hint bar (outside entry). */
#define TV_STATUS_X0 290
#define TV_STATUS_X1 (TV_NIGHT_X - 16)
#define TV_STATUS_Y 14
#define TV_STATUS_H 62
#define TV_HEADER_LINE_Y 84 /* the header's rule */

/* the themes, as the radio's 0 7 1 numbers them; and the panel's choice (NVS "theme"): the radio's, night or day */
enum { TV_DARK = 0, TV_DAY = 1, TV_NIGHT = 2, TV_CYBER = 3 };
enum { TV_MODE_RADIO = 0, TV_MODE_NIGHT = 1, TV_MODE_DAY = 2 };
/* tokens for the page around the area (ui.c's header, drive.c's icons) */
enum { TV_C_BG, TV_C_SURFACE, TV_C_LINE, TV_C_TEXT, TV_C_SUB, TV_C_DIM, TV_C_BLUE, TV_C_FOCUS };
uint16_t tv_colour(int theme, int token);

typedef struct {
    int theme;          /* TV_DARK .. TV_CYBER */
    int vol;            /* the panel's speaker, 0..100 */
    bool audio_on;      /* the radio's sound card streams to the panel */
    int key_down;       /* a key held (index into the keys), -1 none */
    int card_down;      /* a slot's card held, -1 none */
    bool have_state;    /* st below is the radio's state record */
    hc_state_t st;
    /* frequency entry, typed on the panel (drive.c: Ferrite's rules, then tuned through the link) */
    bool entry;
    int entry_slot;
    char typed[16];     /* "146.52" */
    char note[64];      /* why not, amber; "" none */
    bool status_in_header; /* the Touch view: the status goes in the header (tv_draw_status), the cards fill the area */
    char alert[48];     /* the panel's top health alert (health.c), "" none: the hint bar, amber (not in entry) */
} tv_in_t;

/* what the radio area shows, from the Live View lines */
enum { TV_HOME, TV_ENTRY, TV_LIVE, TV_MIRROR };
int tv_kind(bool live_ok, bool have_state);

void tv_area_at(int x, int y);                  /* the area's top left (default TV_AREA_X, TV_AREA_Y) */
void tv_draw_area(const tv_in_t *in, int kind); /* TV_HOME and TV_ENTRY: drawn here; the others are the caller's */
void tv_draw_status(const tv_in_t *in);         /* the header's status (TV_STATUS_*); tv_draw_area does it too */
int tv_power_at(int x, int y);                  /* the big card's power chip there: its slot; -1 none */
int tv_card_at(int x, int y);                   /* a slot (0..2) whose card is there, as last drawn; -1 none */

/* the keys: the radio's (code >= 0, its link KEY code) and the panel's speaker (TV_VOL_*) */
enum { TV_VOL_DOWN = -10, TV_VOL_MUTE = -11, TV_VOL_UP = -12, TV_OK = -13 };
typedef struct { short x, y, w, h; signed char code; const char *label; } tv_key_t;
int tv_keys(const tv_key_t **keys);
int tv_key_at(int x, int y);
void tv_draw_key(const tv_in_t *in, int i);
void tv_draw_keys(const tv_in_t *in);

void tv_draw_theme_icon(int mode, int theme, bool down); /* the header's theme button (TV_NIGHT_X/Y/S) */
uint16_t tv_bg(int theme);

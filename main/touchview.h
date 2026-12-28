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
#define TV_RMENU_X (TV_NIGHT_X - 72) /* the header's Radio menu button (the panel's pages), left of the theme's */
#define TV_STATUS_X1 (TV_RMENU_X - 16)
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
void tv_draw_rmenu_icon(int theme, bool down, bool open); /* the Radio menu button (TV_RMENU_X, TV_NIGHT_Y/S) */
uint16_t tv_bg(int theme);

/* ---- the panel's own pages over the radio area (Dec 22): a menu, a slot's VFO settings, the radio's settings, the
 * crossband repeater. Drawn here from what the radio's line commands answered (drive.c sends them); pure drawing and
 * parsing, so tools/host renders them. ---- */
enum { TVP_NONE, TVP_MENU, TVP_VFO, TVP_SETTINGS, TVP_XB, TVP_CHOICES, TVP_SCOPE };
enum { TVP_H_BACK = 1, TVP_H_SLOT = 10 /* +0..2 */, TVP_H_SET = 13, TVP_H_XB = 14, TVP_H_MODE = 20 /* +0..4 */,
       TVP_H_POWER = 30 /* +0..2 */, TVP_H_TONE_OFF = 40, TVP_H_TONE_TX, TVP_H_TONE_SQL, TVP_H_TONE_DN, TVP_H_TONE_UP,
       TVP_H_OFF_SIMPLEX = 50, TVP_H_OFF_MINUS, TVP_H_OFF_PLUS, TVP_H_OFF_DN, TVP_H_OFF_UP, TVP_H_ACTIVE = 56,
       TVP_H_REFRESH = 60, TVP_H_PG_UP, TVP_H_PG_DN, TVP_H_XB_GO = 70, TVP_H_SCOPE = 15,
       TVP_H_SQL_DN = 80, TVP_H_SQL_UP, TVP_H_STEP_DN, TVP_H_STEP_UP,
       TVP_H_SC_GO = 84, TVP_H_SC_LEFT, TVP_H_SC_RIGHT, TVP_H_SC_STEP_DN, TVP_H_SC_STEP_UP, TVP_H_SC_BARS_DN,
       TVP_H_SC_BARS_UP, TVP_H_SC_GRAPH,
       TVP_H_ROW = 100 /* + the setting's index */, TVP_H_CHOICE = 1000 /* + the value's index */ };
#define TVP_MODES 5 /* FM NFM AM NAM WFM, as the slot command's words */
typedef struct {
    int page, slot;
    /* the slot's line (`slot A`): "A* vfo 146.52000 mode=NFM power=high tone=100.0 offset=+0.60000" */
    bool have, active, on_vfo, scanning, split;
    char where[40];     /* "VFO", "ch 12 Club", "APRS" */
    char freq[16];      /* "146.52000" */
    int mode, power;    /* index into the words; -1 unknown */
    char tx[8], rx[8];  /* "off", "100.0", "D023N" */
    char offset[16];    /* "simplex", "+0.60000", or the split's TX frequency */
    int tone_i, off_i;  /* the steppers' picks (CTCSS list, offset list) */
    int sql;            /* sql=: 0-9; -1 not said (Ferrite 0.9.18 and older) */
    int step_i;         /* step=: index into tvp_step_*; -1 not said (a channel, an older Ferrite) */
    /* the radio's settings: `dump`'s text (the settings part), the first row shown */
    const char *dump;
    int first;
    /* a setting's values: `choices PATH`'s text (first line the setting, then "* now" / "  other", or "typed: ..."),
     * for the setting tapped (path, name) */
    const char *choices;
    char cpath[16], cname[48];
    /* the band scope (radio.c radio_scope_t, copied): 10 Hz units; the levels are dBm + 160, 0 not reachable */
    struct {
        bool known, unsupported, running, yours, listening, open;
        uint32_t centre10, listen10;
        uint16_t step10;
        int bars, nlevels, per;
        const uint8_t *levels;
        unsigned sweeps;
    } sc;
    /* crossband: `xb`'s line */
    char xb[96];
    bool xb_running;
    char msg[96];       /* the radio's last word, or ours */
    int msg_kind;       /* 0 plain, 1 amber (refused), 2 working */
    int down;           /* the hit held, 0 none */
    int hold_pct;       /* the crossband start's hold, 0-100 */
} tvp_t;
void tvp_parse_slot(tvp_t *p, const char *text); /* from `slot X`'s answer */
void tvp_parse_xb(tvp_t *p, const char *text);
void tvp_draw(const tvp_t *p, int theme);
int tvp_hit(int x, int y); /* TVP_H_*, 0 none (as last drawn) */
int tvp_rows_shown(void);  /* settings rows on a page */
/* the settings in `dump`'s text: count, and row i's path ("0 7 1"), name and value; note: changes only on the radio */
int tvp_setting_count(const char *dump);
bool tvp_setting(const char *dump, int i, char *path, size_t pn, char *name, size_t nn, char *val, size_t vn, bool *note);
bool tvp_setting_blocked(const char *path); /* the panel leaves it to the radio (radio.c's set allowlist) */
const char *tvp_ctcss(int i); /* the 50 CTCSS tones, "67.0" .. "254.1" */
int tvp_ctcss_count(void);
const char *tvp_offset(int i); /* the offset steps in MHz, "0.100" .. */
const char *tvp_step_word(int i);  /* a VFO's steps as the slot command spells them, "10Hz" .. "100kHz" */
int tvp_step_count(void);
/* `choices`' values: count, and value i (true: it's the one in use); typed: the setting takes a typed value (what) */
int tvp_choice_count(const char *text);
bool tvp_choice(const char *text, int i, char *val, size_t vn, bool *now);
bool tvp_choice_typed(const char *text, char *what, size_t wn);
/* the band scope's steps (10 Hz) and bar counts, as the radio takes them (LINK-84.1); the bar under x */
extern const uint16_t TVP_SCOPE_STEPS[8];
extern const uint8_t TVP_SCOPE_BARS[4];
int tvp_scope_bar(int x, int bars);
int tvp_offset_count(void);
extern const char *const TVP_MODE_WORDS[TVP_MODES];

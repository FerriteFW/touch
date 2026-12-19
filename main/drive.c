/* The Touch view ("drive" in code and NVS): a screen of the panel's own in Ferrite's look (touchview.c), drawn from
 * the radio's state record (the RM-08 sends pixels, not Live View lines), with a keypad beside it. Digits type a
 * frequency here, by the radio's rules (VFO-11 to VFO-24: the point after three MHz digits, * the point, * again or
 * OK enters, in by itself once whole, 18-630 and 756-1300 MHz), tuned to the active slot's VFO through the link.
 * V/M, A/B, BAND, #, UP / DOWN and EXIT (outside entry; in entry it is Back: a tap deletes a digit, then leaves,
 * held it clears) are the radio's keys; holding one is its long press. A
 * slot's card makes it active; holding the active one is "Hold A/B"; its power chip steps Low, Mid, High. Plus the panel's speaker, the theme (the radio's
 * own, 0 7 1, read over the link; or night red, or daylight, the panel's choice), dimming.
 * Called from the UI task; draws with the display locked. */
#include "drive.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "buttons.h"
#include "display.h"
#include "esp_timer.h"
#include "health.h"
#include "live.h"
#include "nvs.h"
#include "radio.h"
#include "touchview.h"

static int s_mode;               /* TV_MODE_*: the radio's theme, night red or daylight (NVS "theme") */
static int s_radio_last = TV_DARK; /* the radio's theme as last read (kept while it can't be read) */
static int s_theme_shown = -1;     /* the theme the page was drawn in */

/* the theme Touch draws in now */
static int theme(void) {
    if (s_mode == TV_MODE_NIGHT) return TV_NIGHT;
    if (s_mode == TV_MODE_DAY) return TV_DAY;
    int r = radio_theme();
    if (r >= 0 && r <= 3) s_radio_last = r;
    return s_radio_last;
}
#define s_night (theme() == TV_NIGHT)

/* brightness caps: awake and idle (no touch, nothing heard, for IDLE_US) */
#define IDLE_US 60000000LL
#define DAY_IDLE 30
#define NIGHT_AWAKE 25
#define NIGHT_IDLE 6
static int64_t s_awake_at;

#define HOLD_US 600000      /* a press this long is the radio's long press */
#define REPEAT_AFTER 450000 /* UP / DOWN / VOL repeat while held */
#define REPEAT_US 150000

/* the header's view icon (both views, left of the network icon): Radio <-> Touch */
#define BACK_X VIEW_ICON_X
#define BACK_Y 16
#define BACK_W 60
#define BACK_H 60

enum { DOWN_NONE = -1, DOWN_BACK = 100, DOWN_NIGHT = 101, DOWN_CARD = 102, DOWN_POWER = 103 };
static int s_down = DOWN_NONE; /* a key index, or DOWN_* */
static int s_card = -1;        /* the slot whose card is held */
static bool s_long_sent;       /* the held key's long press went */
static int64_t s_down_at, s_repeat_at;

/* frequency entry */
static bool s_entry, s_wide, s_auto_point; /* typing; 4 MHz digits (100-130 then * *); the point came by itself */
static char s_typed[16];
static char s_note[64];
static int s_entry_slot;
static int64_t s_entry_at;
#define ENTRY_IDLE_US 15000000

static int s_premute = 60; /* the volume the mute key puts back (NVS "premute") */

/* what is on screen */
static int s_kind = -1;
static bool s_have_state;
static hc_state_t s_state;
static int s_shown_vol = -1;
static bool s_shown_audio;
static int s_message = -1; /* "No radio" (0) or "Waiting" (1) shown */

static bool in(int x, int y, int bx, int by, int bw, int bh) { return x >= bx && x < bx + bw && y >= by && y < by + bh; }

static void save_u8(const char *k, uint8_t v) {
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, k, v); nvs_commit(h); nvs_close(h); }
}

static void inputs(tv_in_t *t) {
    memset(t, 0, sizeof *t);
    t->theme = theme();
    t->vol = audio_get_volume();
    t->audio_on = radio_audio_enabled();
    t->key_down = s_down >= 0 && s_down < DOWN_BACK ? s_down : -1;
    t->card_down = s_down == DOWN_CARD ? s_card : -1;
    t->have_state = s_have_state;
    t->st = s_state;
    t->entry = s_entry;
    t->entry_slot = s_entry_slot;
    strlcpy(t->typed, s_typed, sizeof t->typed);
    strlcpy(t->note, s_note, sizeof t->note);
    t->status_in_header = true;
    strlcpy(t->alert, health_alert(), sizeof t->alert);
}

/* the header's status alone (no radio to draw the area from); the caller holds the live lock */
static char s_alert_drawn[48] = "-";
static void draw_status(void) {
    tv_in_t t;
    inputs(&t);
    strlcpy(s_alert_drawn, t.alert, sizeof s_alert_drawn);
    tv_draw_status(&t);
}

/* ---- the view icon (shared with the Radio view) and the night icon ---- */
static const uint16_t ICON_BG = RGB565(0x1E, 0x24, 0x2C), ICON_DOWN = RGB565(0x34, 0x3E, 0x4A);
static void view_icon(int th, bool down, bool to_touch) {
    int x = BACK_X, y = BACK_Y;
    bool night = th == TV_NIGHT;
    uint16_t c = night ? (down ? 0xF800 : 0) : th == TV_DARK ? (down ? ICON_DOWN : ICON_BG)
                                             : tv_colour(th, down ? TV_C_FOCUS : TV_C_SURFACE);
    uint16_t fg = night ? (down ? 0 : 0xF800) : tv_colour(th, TV_C_SUB);
    display_fill(x, y, BACK_W, BACK_H, tv_bg(th));
    display_round_rect(x, y, BACK_W, BACK_H, 12, c);
    if (to_touch) { /* to Touch: a keypad */
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++) display_round_rect(x + 13 + k * 12, y + 13 + r * 12, 10, 10, 2, fg);
    } else { /* back to Radio: the radio's screen */
        display_round_rect(x + 10, y + 14, 40, 32, 5, fg);
        display_fill(x + 14, y + 18, 32, 24, c);
        display_fill(x + 18, y + 23, 18, 4, fg);
        display_fill(x + 18, y + 32, 24, 4, fg);
    }
}
static void draw_back(void) { view_icon(theme(), s_down == DOWN_BACK, false); }
static void draw_night(void) { tv_draw_theme_icon(s_mode, theme(), s_down == DOWN_NIGHT); }

/* ---- the radio area ---- */
static void message(int which) {
    if (s_message == which && !strcmp(health_alert(), s_alert_drawn)) return;
    s_message = which;
    uint16_t bg = tv_bg(theme());
    display_fill(TV_AREA_X, TV_AREA_Y, TV_AREA_W, TV_AREA_H, bg);
    draw_status(); /* the radio's part of the header goes */
    const char *m = which ? "Waiting for the radio" : "No radio";
    int w = display_text_width_f(FONT_TB, m);
    display_text_f(FONT_TB, TV_AREA_X + (TV_AREA_W - w) / 2, TV_AREA_Y + 200, m,
                   tv_colour(theme(), TV_C_SUB), bg, 0);
    if (s_alert_drawn[0]) { /* the panel's alert (draw_status took it), amber, where the hint bar would be */
        w = display_text_width_f(FONT_T, s_alert_drawn);
        display_text_f(FONT_T, TV_AREA_X + (TV_AREA_W - w) / 2, TV_AREA_Y + 260, s_alert_drawn,
                       RGB565(0xF5, 0xC5, 0x42), bg, TV_AREA_W);
    }
}

/* the area to the radio now; force: whatever changed or not */
static void draw_area(bool force) {
    if (!radio_connected()) { radio_live_lock(); message(0); radio_live_unlock(); s_kind = -1; return; }
    hc_state_t st;
    bool have = radio_state(&st);
    bool st_changed = have != s_have_state || (have && memcmp(&st, &s_state, sizeof st));
    s_have_state = have;
    if (have) s_state = st;
    bool live_ok = radio_live_ok();
    bool fresh = live_ok && radio_live_take();
    radio_live_lock();
    int kind = tv_kind(live_ok, have);
    bool redraw = force || kind != s_kind || fresh || (st_changed && kind == TV_HOME);
    if (redraw) {
        if (kind == TV_HOME) {
            s_message = -1;
            tv_in_t t;
            inputs(&t);
            strlcpy(s_alert_drawn, t.alert, sizeof s_alert_drawn);
            tv_draw_area(&t, kind);
        } else if (kind == TV_LIVE) { /* lines but no state yet: the Radio view's native drawing, here */
            s_message = -1;
            live_area(TV_AREA_X, TV_AREA_Y, TV_AREA_W, TV_AREA_H);
            live_draw();
            live_area(MIRROR_X, MIRROR_Y, 640, 480);
            draw_status();
        } else message(1);
    }
    radio_live_unlock();
    s_kind = kind;
    /* something heard or sent keeps the screen awake */
    if (have)
        for (int i = 0; i < 3; i++)
            if (st.slots[i].flags & (HC_OPEN | HC_TRANSMITTING)) s_awake_at = esp_timer_get_time();
}

static void draw_key(int i) {
    tv_in_t t;
    inputs(&t);
    tv_draw_key(&t, i);
}

static int vol_key(void) {
    const tv_key_t *k;
    int n = tv_keys(&k);
    for (int i = 0; i < n; i++)
        if (k[i].code == TV_VOL_MUTE) return i;
    return 0;
}

/* ---- brightness ---- */
void drive_brightness(int64_t now) {
    bool idle = now - s_awake_at > IDLE_US;
    display_backlight_cap(s_night ? (idle ? NIGHT_IDLE : NIGHT_AWAKE) : (idle ? DAY_IDLE : 100));
}

/* ---- the page ---- */
void drive_init(void) {
    nvs_handle_t h;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) {
        uint8_t n = 0, m = 0xFF, p = 60;
        nvs_get_u8(h, "night", &n); /* before "theme": night on or off */
        nvs_get_u8(h, "theme", &m);
        nvs_get_u8(h, "premute", &p);
        s_mode = m <= TV_MODE_DAY ? m : n ? TV_MODE_NIGHT : TV_MODE_RADIO;
        s_premute = p ? p : 60;
        nvs_close(h);
    }
    s_awake_at = esp_timer_get_time();
    drive_brightness(s_awake_at);
}

bool drive_night(void) { return s_night; }
int drive_theme(void) { return theme(); }
int drive_theme_mode(void) { return s_mode; }
void drive_set_theme_mode(int m) {
    if (m < TV_MODE_RADIO || m > TV_MODE_DAY || m == s_mode) return;
    s_mode = m;
    save_u8("theme", s_mode);
    drive_wake();
}
void drive_set_night(bool on) { drive_set_theme_mode(on ? TV_MODE_NIGHT : TV_MODE_RADIO); }
bool drive_theme_stale(void) { return s_theme_shown >= 0 && theme() != s_theme_shown; }
uint16_t drive_bg(void) { return tv_bg(theme()); }
uint16_t drive_colour(int token) { return tv_colour(theme(), token); }

void drive_open(void) {
    s_down = DOWN_NONE;
    s_theme_shown = theme();
    display_fill(0, 0, DISP_W, DISP_H, tv_bg(s_theme_shown));
    s_kind = -1;
    s_message = -1;
    draw_back();
    draw_night();
}

void drive_draw_body(void) {
    draw_area(true);
    tv_in_t t;
    inputs(&t);
    tv_draw_keys(&t);
    s_shown_vol = audio_get_volume();
    s_shown_audio = radio_audio_enabled();
}

/* the Radio view's header icon into Touch */
void drive_header_button(bool down) { view_icon(TV_DARK, down, true); }
bool drive_header_hit(int x, int y) { return in(x, y, BACK_X, BACK_Y, BACK_W, BACK_H); }

void drive_wake(void) {
    s_awake_at = esp_timer_get_time();
    drive_brightness(s_awake_at);
}

static void entry_end(void);
void drive_tick(int64_t now) {
    if (s_entry && now - s_entry_at > ENTRY_IDLE_US) entry_end();
    draw_area(false);
    if (strcmp(health_alert(), s_alert_drawn)) draw_area(true); /* the alert lives in the area's hint bar */
    if (audio_get_volume() != s_shown_vol || radio_audio_enabled() != s_shown_audio) {
        s_shown_vol = audio_get_volume();
        s_shown_audio = radio_audio_enabled();
        draw_key(vol_key());
    }
}

/* ---- frequency entry ---- */
static const char *dot(void) { return strchr(s_typed, '.'); }
static int decimals(void) { return dot() ? (int)strlen(dot() + 1) : 0; }

static void entry_changed(void) {
    s_entry_at = esp_timer_get_time();
    draw_area(true);
    const tv_key_t *k;
    int n = tv_keys(&k);
    for (int i = 0; i < n; i++)
        if (k[i].code == TV_OK) draw_key(i); /* lit while there's something to enter */
}

static void entry_end(void) {
    s_entry = false;
    s_typed[0] = s_note[0] = 0;
    entry_changed();
}

/* the typed value in Hz (10 Hz resolution, as the radio keeps it) */
static uint32_t typed_hz(void) {
    unsigned mhz = 0, frac = 0, scale = 1000000;
    const char *p = s_typed;
    for (; *p && *p != '.'; p++) mhz = mhz * 10 + (*p - '0');
    if (*p == '.')
        for (p++; *p && scale > 10; p++) { scale /= 10; frac += (*p - '0') * scale; }
    return mhz * 1000000u + frac;
}

/* OK (or * after a decimal, or a whole frequency by itself): tune it, or say why not and stay */
static void entry_commit(void) {
    if (!s_typed[0]) return;
    uint32_t hz = typed_hz(), m = hz / 1000000;
    if (hz < 18000000) snprintf(s_note, sizeof s_note, "< 18 MHz: HF mode, MENU 0 3 3");
    else if (!((hz <= 630000000) || (m >= 756 && hz <= 1300000000))) snprintf(s_note, sizeof s_note, "Can't tune: 18-630, 756-1300 MHz");
    else if (!radio_tune(s_entry_slot, hz, -1, false)) snprintf(s_note, sizeof s_note, "No radio");
    else { entry_end(); return; }
    entry_changed();
}

/* whole: in by itself, as VFO-17 (three decimals on a 5 kHz grid, four on 2.5 kHz, always at five) */
static bool whole(void) {
    int d = decimals();
    if (!dot() || !d) return false;
    const char *f = dot() + 1;
    if (d >= 5) return true;
    if (d == 3) return f[2] == '0' || f[2] == '5';
    if (d == 4) return !strcmp(f + 2, "25") || !strcmp(f + 2, "50") || !strcmp(f + 2, "75") || !strcmp(f + 2, "00");
    return false;
}

static void entry_key(char c) {
    if (!s_entry) {
        if (c == '*') return; /* the point needs a digit first */
        s_entry = true;
        s_wide = s_auto_point = false;
        s_typed[0] = s_note[0] = 0;
        s_entry_slot = s_have_state && s_state.active < 3 ? s_state.active : 0;
    }
    s_note[0] = 0;
    size_t n = strlen(s_typed);
    if (c == '*') {
        if (!n) return;
        if (!dot()) { strcat(s_typed, "."); s_auto_point = false; }
        else if (!decimals()) { /* "129." then * again: a fourth MHz digit (100-130 only, VFO-21) */
            unsigned mhz = typed_hz() / 1000000;
            if (!s_wide && mhz >= 100 && mhz <= 130) { s_typed[n - 1] = 0; s_wide = true; }
        } else { entry_commit(); return; }
    } else if (n < sizeof s_typed - 2) {
        if (dot() && decimals() >= 5) return;
        s_typed[n] = c;
        s_typed[n + 1] = 0;
        if (!dot() && strlen(s_typed) == (s_wide ? 4u : 3u)) { strcat(s_typed, "."); s_auto_point = true; }
        if (whole()) { entry_commit(); return; }
    }
    entry_changed();
}

static void entry_delete(void) {
    size_t n = strlen(s_typed);
    if (!n) { entry_end(); return; }
    if (s_typed[n - 1] == '.' && s_auto_point && n >= 2) n--; /* the automatic point goes with the digit before it */
    s_typed[n - 1] = 0;
    if (!dot()) s_auto_point = false;
    s_note[0] = 0;
    if (!s_typed[0]) { entry_end(); return; }
    entry_changed();
}

static char digit_of(int code) {
    static const struct { signed char code; char c; } D[] = {{10, '1'}, {11, '2'}, {12, '3'}, {14, '4'}, {15, '5'},
        {16, '6'}, {18, '7'}, {19, '8'}, {20, '9'}, {17, '0'}, {13, '*'}};
    for (size_t i = 0; i < sizeof D / sizeof D[0]; i++)
        if (D[i].code == code) return D[i].c;
    return 0;
}

/* ---- touches ---- */
static void vol_step(int d) {
    int v = audio_get_volume() + d;
    audio_volume(v < 0 ? 0 : v > 100 ? 100 : v);
}

static void mute(void) {
    if (!radio_audio_enabled()) { /* the radio's sound off at the panel: the key turns it on */
        radio_audio_enable(true);
        if (!audio_get_volume()) audio_volume(s_premute);
        return;
    }
    if (audio_get_volume()) {
        s_premute = audio_get_volume();
        save_u8("premute", s_premute);
        audio_volume(0);
    } else audio_volume(s_premute);
}

static bool repeats(int code) { return code == 7 || code == 8 || code == TV_VOL_DOWN || code == TV_VOL_UP; }

/* a repeating key's step (UP / DOWN: the radio's keys, one press a step) */
static void step(int code) {
    if (code == TV_VOL_DOWN) vol_step(-5);
    else if (code == TV_VOL_UP) vol_step(5);
    else radio_key(code, false);
}

int drive_touch(bool t, int x, int y, bool fresh, int64_t now) {
    const tv_key_t *keys;
    tv_keys(&keys);
    if (t) s_awake_at = now;
    if (t && fresh) {
        s_long_sent = false;
        s_down_at = s_repeat_at = now;
        if (in(x, y, BACK_X, BACK_Y, BACK_W, BACK_H)) { s_down = DOWN_BACK; draw_back(); return 0; }
        if (in(x, y, TV_NIGHT_X, TV_NIGHT_Y, TV_NIGHT_S, TV_NIGHT_S)) { s_down = DOWN_NIGHT; draw_night(); return 0; }
        int k = tv_key_at(x, y);
        if (k >= 0) {
            s_down = k;
            draw_key(k);
            if (repeats(keys[k].code)) { /* at once, then again while held */
                if (s_entry && (keys[k].code == 7 || keys[k].code == 8)) entry_end();
                step(keys[k].code);
            }
            return 0;
        }
        if (s_kind == TV_HOME && !s_entry && tv_power_at(x, y) >= 0) { /* the active card's power chip */
            s_down = DOWN_POWER;
            s_card = tv_power_at(x, y);
            return 0;
        }
        if (s_kind == TV_HOME && !s_entry) {
            int sl = tv_card_at(x, y);
            if (sl >= 0) {
                s_down = DOWN_CARD;
                s_card = sl;
                draw_area(true);
            }
        }
        return 0;
    }
    if (t && s_down >= 0 && s_down < DOWN_BACK) { /* a key held */
        int code = keys[s_down].code;
        if (repeats(code)) {
            if (now - s_down_at > REPEAT_AFTER && now - s_repeat_at > REPEAT_US) { step(code); s_repeat_at = now; }
        } else if (!s_long_sent && now - s_down_at > HOLD_US && code == 31 && s_entry) {
            entry_end(); /* EXIT held while typing: the whole entry goes (a tap deletes one digit) */
            s_long_sent = true;
            draw_area(true);
        } else if (!s_long_sent && now - s_down_at > HOLD_US && code >= 0 && !s_entry) {
            radio_key(code, true); /* the radio's long press, while still held (as on the radio) */
            s_long_sent = true;
        }
        return 0;
    }
    if (t && s_down == DOWN_CARD && !s_long_sent && now - s_down_at > HOLD_US) {
        if (s_have_state && s_state.active == s_card) radio_key(3, true); /* Hold A/B: edit the active slot */
        s_long_sent = true;
        return 0;
    }
    if (!t && s_down != DOWN_NONE) { /* released */
        int d = s_down;
        s_down = DOWN_NONE;
        if (d == DOWN_BACK) { draw_back(); return DRIVE_LEAVE; }
        if (d == DOWN_NIGHT) {
            drive_set_theme_mode((s_mode + 1) % 3); /* the radio's, night red, daylight */
            return DRIVE_THEME;
        }
        if (d == DOWN_POWER) { /* Low, Mid, High, round again: the radio says what it took in its next state */
            if (s_have_state) radio_set_power(s_card, (s_state.slots[s_card].power + 1) % 3);
            return 0;
        }
        if (d == DOWN_CARD) {
            if (!s_long_sent && !(s_have_state && s_state.active == s_card))
                radio_tune(s_card, 0, -1, true); /* that slot active; its channel stays */
            draw_area(true);
            return 0;
        }
        int code = keys[d].code;
        char c = digit_of(code);
        if (code == TV_VOL_MUTE) mute();
        else if (s_long_sent || repeats(code)) ;
        else if (c) entry_key(c);                                /* digits and the point: typed here */
        else if (code == TV_OK) { if (s_entry) entry_commit(); }
        else if (code == 31 && s_entry) entry_delete();          /* EXIT deletes a digit, then leaves */
        else if (code == 21 && s_entry) ;                        /* # does nothing in entry (VFO-19) */
        else if (code >= 0) { if (s_entry) entry_end(); radio_key(code, false); } /* the radio's key */
        draw_key(d);
        draw_key(vol_key());
    }
    return 0;
}

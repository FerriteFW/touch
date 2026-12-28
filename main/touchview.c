/* The Touch view's drawing: see touchview.h. The look is the radio's own (Ferrite's UI rules: one radio, one look):
 * its theme tokens (ferrite-ui gfx.rs), its fonts, home's cards as the radio draws them (the active slot large with
 * its letter filled, the others compact, outlined letters, chips for mode / tone / shift / power, the 20-segment
 * S-meter), frequency entry as the radio's Entry screen, and keycaps in the hint bar. Night is the radio's night
 * red: red or black only; filled highlights solid red with black text; dim fills drawn as red outlines. */
#include "touchview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "display.h"
#include "live.h"

/* where the radio area is: the Touch view's (TV_AREA_X/Y), or the Radio view's when it draws the same screens */
static int AX = TV_AREA_X, AY = TV_AREA_Y;
void tv_area_at(int x, int y) { AX = x; AY = y; }

/* ---- the theme (ferrite-ui gfx.rs's tokens; night red per theme.rs) ---- */
#define C_BG RGB565(0x0B, 0x0D, 0x10)
#define C_SURFACE RGB565(0x11, 0x14, 0x18)
#define C_LINE RGB565(0x2A, 0x2F, 0x36)
#define C_TEXT RGB565(0xF0, 0xF3, 0xF6)
#define C_SUB RGB565(0x9A, 0xA3, 0xAE)
#define C_DIM RGB565(0x5A, 0x61, 0x6B)
#define C_BLUE RGB565(0x4D, 0xA3, 0xFF)
#define C_BLUE_FG RGB565(0x08, 0x12, 0x1F)
#define C_GREEN RGB565(0x7C, 0xE3, 0x8B)
#define C_AMBER RGB565(0xF5, 0xC5, 0x42)
#define C_RED RGB565(0xE5, 0x48, 0x4D)
#define C_VIOLET RGB565(0xB5, 0x9C, 0xFF)
#define C_FOCUS RGB565(0x0F, 0x1B, 0x2A)
#define C_TOAST RGB565(0x1B, 0x2A, 0x3D)
#define NIGHT_INK 0xF800

/* The theme for this draw (Ferrite's 0 7 1, ferrite-ui theme.rs): dark is the tokens above as they are; daylight and
 * cyberpunk swap each token for theirs; night red puts grounds to black and every other token to full red. A colour
 * that isn't a token passes through. */
static int T;
#define N (T == TV_NIGHT)
static const uint16_t TOKENS[] = {C_BG,   C_SURFACE, C_LINE, C_TEXT, C_SUB,    C_DIM,   C_BLUE,
                                  C_BLUE_FG, C_GREEN, C_AMBER, C_RED, C_VIOLET, C_FOCUS, C_TOAST};
static const uint16_t DAY[] = {
    RGB565(0xFF, 0xFF, 0xFF), RGB565(0xEE, 0xF1, 0xF4), RGB565(0xB3, 0xBC, 0xC7), RGB565(0x0B, 0x0D, 0x10),
    RGB565(0x3D, 0x46, 0x52), RGB565(0x7A, 0x83, 0x8E), RGB565(0x00, 0x57, 0xC2), 0xFFFF,
    RGB565(0x0E, 0x7A, 0x2A), RGB565(0x9A, 0x67, 0x00), RGB565(0xC2, 0x1A, 0x1F), RGB565(0x6A, 0x3F, 0xD1),
    RGB565(0xE1, 0xEC, 0xFA), RGB565(0xDC, 0xE7, 0xF5)};
#define CY_GROUND RGB565(0x0A, 0x04, 0x14)
#define CY_CYAN RGB565(0x00, 0xF0, 0xFF)
#define CY_MAGENTA RGB565(0xFF, 0x2B, 0xD6)
static const uint16_t CYBER[] = {
    CY_GROUND, RGB565(0x12, 0x08, 0x26), RGB565(0x3A, 0x24, 0x66), RGB565(0xF2, 0xE9, 0xFF),
    RGB565(0xB9, 0xA6, 0xD9), RGB565(0x6C, 0x5A, 0x8E), CY_CYAN, CY_GROUND,
    CY_MAGENTA, CY_MAGENTA, RGB565(0xFF, 0x3B, 0x5C), RGB565(0xFF, 0xE6, 0x00),
    RGB565(0x24, 0x10, 0x48), RGB565(0x1E, 0x0E, 0x3A)};
#define N_TOKENS (int)(sizeof TOKENS / sizeof TOKENS[0])

static uint16_t map_in(int theme, uint16_t c) {
    if (theme == TV_DARK) return c;
    for (int i = 0; i < N_TOKENS; i++)
        if (TOKENS[i] == c) {
            if (theme == TV_DAY) return DAY[i];
            if (theme == TV_CYBER) return CYBER[i];
            return i == 0 || i == 1 || i == 7 || i == 13 ? 0 : NIGHT_INK; /* BG SURFACE BLUE_FG TOAST: black */
        }
    return c;
}
static uint16_t ink(uint16_t c) { return map_in(T, c); }                 /* text, lines, meters */
static uint16_t gnd(uint16_t c) { return N ? 0 : map_in(T, c); }          /* grounds, surfaces, card fills */
static uint16_t on_fill(void) { return N ? 0 : map_in(T, C_BLUE_FG); }    /* text on a filled highlight */
static uint16_t freq_ink(void) { return T == TV_CYBER ? CY_CYAN : ink(C_TEXT); } /* the frequency (FREQ's role) */

static const uint16_t TOKEN_OF[] = {C_BG, C_SURFACE, C_LINE, C_TEXT, C_SUB, C_DIM, C_BLUE, C_FOCUS};
uint16_t tv_colour(int theme, int token) {
    if (token < 0 || token >= (int)(sizeof TOKEN_OF / sizeof TOKEN_OF[0])) return 0;
    if (theme == TV_NIGHT) return token == TV_C_BG || token == TV_C_SURFACE ? 0 : NIGHT_INK;
    return map_in(theme, TOKEN_OF[token]);
}
uint16_t tv_bg(int theme) { return tv_colour(theme, TV_C_BG); }

static const uint16_t SLOT_COLOUR[3] = {C_BLUE, C_AMBER, C_VIOLET};

/* a box: a border of `t` px in `edge`, filled with `fill` */
static void box(int x, int y, int w, int h, int r, int t, uint16_t edge, uint16_t fill) {
    display_round_rect(x, y, w, h, r, edge);
    display_round_rect(x + t, y + t, w - 2 * t, h - 2 * t, r > t ? r - t : 0, fill);
}

/* how far in a rounded corner's row starts: row d (1..r) from the corner's flat edge, as display_round_rect */
static int corner_inset(int r, int d) {
    if (d <= 0 || r <= 0) return 0;
    int dx = 0;
    while (dx * dx + d * d <= r * r) dx++;
    int i = r - dx + 1;
    return i < 0 ? 0 : i;
}

/* only a box's border (drawn last, over the edges of text boxes inside it) */
static void frame(int x, int y, int w, int h, int r, int t, uint16_t c) {
    int ri = r > t ? r - t : 0;
    for (int row = 0; row < h; row++) {
        int d = row < r ? r - row : row >= h - r ? row - (h - r - 1) : 0;
        int out = corner_inset(r, d);
        if (row < t || row >= h - t) { display_fill(x + out, y + row, w - 2 * out, 1, c); continue; }
        int ir = row - t, ih = h - 2 * t;
        int di = ir < ri ? ri - ir : ir >= ih - ri ? ir - (ih - ri - 1) : 0;
        int in = t + corner_inset(ri, di);
        display_fill(x + out, y + row, in - out, 1, c);
        display_fill(x + w - in, y + row, in - out, 1, c);
    }
}

/* a dim fill (an empty meter segment, a track): night red draws it as an outline */
static void dim_fill(int x, int y, int w, int h, int r, uint16_t c, uint16_t bg) {
    if (N) box(x, y, w, h, r, 1, NIGHT_INK, 0);
    else display_round_rect(x, y, w, h, r, c);
    (void)bg;
}

/* text placed by the top of a digit's ink (so sizes line up) */
static int ink_top(int f) {
    int t, b;
    display_font_ink(f, &t, &b);
    return t;
}
static int ink_bottom(int f) {
    int t, b;
    display_font_ink(f, &t, &b);
    return b;
}
static const char *fit(int f, const char *s, int max_w, char *buf, size_t cap);
static int text_at_ink(int f, int x, int y, const char *s, uint16_t fg, uint16_t bg, int max_w) {
    char buf[128];
    return display_text_f(f, x, y - ink_top(f), fit(f, s, max_w, buf, sizeof buf), fg, bg, max_w);
}
/* what fits in max_w: the text, or as much as fits and "..." (Dec 27: no more words cut mid-letter) */
static const char *fit(int f, const char *s, int max_w, char *buf, size_t cap) {
    if (max_w <= 0 || display_text_width_f(f, s) <= max_w) return s;
    size_t n = strlen(s);
    if (n + 4 > cap) n = cap - 4;
    for (; n > 0; n--) {
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--; /* not inside a UTF-8 letter */
        size_t k = n;
        while (k > 0 && s[k - 1] == ' ') k--;
        memcpy(buf, s, k);
        strcpy(buf + k, "...");
        if (display_text_width_f(f, buf) <= max_w) return buf;
    }
    return "";
}
/* text whose ink is centred on cy */
static int text_mid(int f, int x, int cy, const char *s, uint16_t fg, uint16_t bg, int max_w) {
    int t, b;
    char buf[128];
    display_font_ink(f, &t, &b);
    return display_text_f(f, x, cy - (t + b + 1) / 2, fit(f, s, max_w, buf, sizeof buf), fg, bg, max_w);
}
static int text_right(int f, int xr, int cy, const char *s, uint16_t fg, uint16_t bg) {
    int w = display_text_width_f(f, s);
    text_mid(f, xr - w, cy, s, fg, bg, 0);
    return xr - w;
}

/* ---- the Live View lines ---- */
static int val(int line, const char *key, char *out, int cap) {
    int n = hc_lv_value(line, key, out, cap);
    if (n < 0) out[0] = 0;
    return n;
}
static int ival(int line, const char *key, int dflt) {
    char b[16];
    return val(line, key, b, sizeof b) > 0 ? atoi(b) : dflt;
}
static void tok(int line, int t, char *out, int cap) {
    if (hc_lv_token(line, t, out, cap) < 0) out[0] = 0;
}

/* ---- a slot's card, from the Live View's card line or the state record ---- */
typedef struct {
    int slot;
    char head[40], state[16], freq[16], name[24], mode[8], tone[12], shift[12], power[12], s[8];
    int meter, active;
} card_t;

static void card_from_line(int i, card_t *c) {
    char l[4];
    tok(i, 1, l, sizeof l);
    c->slot = l[0] >= 'A' && l[0] <= 'C' ? l[0] - 'A' : 0;
    val(i, "head", c->head, sizeof c->head);
    val(i, "state", c->state, sizeof c->state);
    val(i, "freq", c->freq, sizeof c->freq);
    val(i, "name", c->name, sizeof c->name);
    val(i, "mode", c->mode, sizeof c->mode);
    val(i, "tone", c->tone, sizeof c->tone);
    val(i, "shift", c->shift, sizeof c->shift);
    val(i, "power", c->power, sizeof c->power);
    val(i, "s", c->s, sizeof c->s);
    c->meter = ival(i, "meter", 0);
    c->active = ival(i, "active", 0);
}

/* ferrite-ui widgets.rs: meter_level and s_text */
static int meter_level(int d) {
    if (d <= -127) return 0;
    if (d <= -73) return (d + 127) * 17 / 54;
    int l = 17 + (d + 73) / 20;
    return l > 20 ? 20 : l;
}
static void s_text(int d, char *b, size_t n) {
    if (d < -63) {
        int s = (d + 127) / 6;
        snprintf(b, n, "S%d", s < 0 ? 0 : s > 9 ? 9 : s);
    } else {
        int p = (d + 73) / 10 * 10;
        snprintf(b, n, "+%d", p > 60 ? 60 : p);
    }
}

static const char *mode_name(const hc_slot_t *sl) {
    if (sl->flags & HC_BROADCAST) return "WFM";
    static const char *M[] = {"FM", "NFM", "AM", "", "", "", "WFM", "NAM"};
    return sl->mode < 8 ? M[sl->mode] : "";
}

/* the band a frequency is in, as the radio's card heads name them */
static const char *band_of(uint32_t hz) {
    unsigned m = hz / 1000000;
    if (m < 30) return "HF";
    if (m < 64) return "6 m";
    if (m < 108) return "Broadcast";
    if (m < 137) return "Airband";
    if (m < 174) return "VHF";
    if (m >= 216 && m < 226) return "1.25 m";
    if (m >= 400 && m < 520) return "UHF";
    if (m >= 902 && m < 929) return "33 cm";
    if (m >= 1240) return "23 cm";
    return "";
}

static void card_from_state(const hc_state_t *st, int i, card_t *c) {
    const hc_slot_t *sl = &st->slots[i];
    memset(c, 0, sizeof *c);
    c->slot = i;
    c->active = st->active == i;
    if (sl->channel > 0) {
        if (sl->zone >= 0) snprintf(c->head, sizeof c->head, "%03d \xC2\xB7 Zone %d", (int)sl->channel, (int)sl->zone + 1);
        else snprintf(c->head, sizeof c->head, "%03d \xC2\xB7 Local", (int)sl->channel);
    } else if (band_of(sl->hz)[0]) snprintf(c->head, sizeof c->head, "VFO \xC2\xB7 %s", band_of(sl->hz));
    else snprintf(c->head, sizeof c->head, "VFO");
    snprintf(c->freq, sizeof c->freq, "%u.%05u", (unsigned)(sl->hz / 1000000), (unsigned)(sl->hz % 1000000 / 10));
    strlcpy(c->name, sl->name, sizeof c->name);
    strlcpy(c->mode, mode_name(sl), sizeof c->mode);
    /* the slot's transmit power (LINK-67: 0 low, 1 mid, 2 high), as the radio's card; not on receive-only modes */
    if (!(sl->flags & HC_BROADCAST) && (sl->mode == 0 || sl->mode == 1) && sl->power < 3)
        strlcpy(c->power, (const char *[]){"Low", "Mid", "High"}[sl->power], sizeof c->power);
    const char *w = sl->flags & HC_OFF ? "off" : sl->flags & HC_TRANSMITTING ? "tx" : sl->flags & HC_OPEN ? "rx"
                  : sl->flags & HC_SCANNING ? "scanning" : sl->flags & HC_MUTED ? "muted"
                  : (sl->flags & HC_BROADCAST) && sl->has_signal ? "rx" /* broadcast has no squelch: a signal is playing */
                  : "idle";
    strlcpy(c->state, w, sizeof c->state);
    if (sl->has_signal) {
        c->meter = meter_level(sl->dbm);
        s_text(sl->dbm, c->s, sizeof c->s);
    }
}

static bool is_rx(const card_t *c) { return !strcmp(c->state, "rx") || !strcmp(c->state, "open") || !strcmp(c->state, "busy"); }
static bool is_tx(const card_t *c) { return !strcmp(c->state, "tx"); }

/* the frequency split as the radio shows it: MHz and three decimals, then the 10 Hz digits small */
static void split_freq(const char *f, char *big, char *small) {
    const char *dot = strchr(f, '.');
    size_t cut = dot && strlen(dot) > 4 ? (size_t)(dot - f) + 4 : strlen(f);
    if (cut > 15) cut = 15;
    memcpy(big, f, cut);
    big[cut] = 0;
    strlcpy(small, f + cut, 8);
}

/* ---- pieces ---- */
static void badge(int x, int y, int sz, int slot, bool filled, uint16_t bg) {
    uint16_t c = ink(SLOT_COLOUR[slot % 3]);
    if (filled) display_round_rect(x, y, sz, sz, 6, c);
    else box(x, y, sz, sz, 6, 2, c, bg);
    char l[2] = {(char)('A' + slot % 3), 0};
    int w = display_text_width_f(FONT_TB, l);
    text_mid(FONT_TB, x + (sz - w) / 2, y + sz / 2, l, filled ? on_fill() : c, filled ? c : bg, 0);
}

/* the radio's 20-segment S-meter */
static void meter(int x, int y, int seg, int gap, int h, int lit, uint16_t on, uint16_t bg) {
    for (int i = 0; i < 20; i++) {
        int sx = x + i * (seg + gap);
        if (i < lit) display_round_rect(sx, y, seg, h, 2, ink(on));
        else dim_fill(sx, y, seg, h, 2, C_LINE, bg);
    }
}

/* chips: mode, tone, shift, power, outlined, from x; returns the x after */
static struct { short x, y, w, h; signed char slot; } s_power_chip = {.slot = -1}; /* the big card's, a button */

static int chips(int x, int y, int h, int xmax, const card_t *c, uint16_t bg) {
    const char *v[] = {c->mode, c->tone, c->shift, c->power};
    for (int i = 0; i < 4; i++) {
        if (!v[i][0]) continue;
        int w = display_text_width_f(FONT_T, v[i]) + 24;
        if (x + w > xmax) break;
        if (i == 3) s_power_chip = (typeof(s_power_chip)){.x = x, .y = y, .w = w, .h = h, .slot = c->slot};
        box(x, y, w, h, 4, 2, ink(C_LINE), bg);
        text_mid(FONT_T, x + 12, y + h / 2, v[i], ink(C_SUB), bg, 0);
        x += w + 10;
    }
    return x;
}

/* the state on the card's top right: RX in a green box, TX solid red, the rest as words */
static void state_tag(int xr, int cy, const card_t *c, uint16_t bg) {
    if (!c->state[0]) return;
    char up[16];
    if (is_rx(c) || is_tx(c)) {
        snprintf(up, sizeof up, "%s", is_tx(c) ? "TX" : "RX");
        int w = display_text_width_f(FONT_TB, up) + 22, h = 40;
        if (is_tx(c)) {
            display_round_rect(xr - w, cy - h / 2, w, h, 4, ink(C_RED));
            text_mid(FONT_TB, xr - w + 11, cy, up, N ? 0 : T == TV_DAY ? 0xFFFF : ink(C_TEXT), ink(C_RED), 0);
        } else {
            box(xr - w, cy - h / 2, w, h, 4, 2, ink(C_GREEN), bg);
            text_mid(FONT_TB, xr - w + 11, cy, up, ink(C_GREEN), bg, 0);
        }
        return;
    }
    text_right(FONT_T, xr, cy, c->state, ink(!strcmp(c->state, "scanning") ? C_GREEN : C_SUB), bg);
}

static struct { short x, y, w, h; signed char slot; } s_cards[3];
static int s_ncards;

int tv_power_at(int x, int y) {
    int pad = 12; /* a finger's slack round the chip */
    if (s_power_chip.slot < 0 || x < s_power_chip.x - pad || x >= s_power_chip.x + s_power_chip.w + pad ||
        y < s_power_chip.y - pad || y >= s_power_chip.y + s_power_chip.h + pad)
        return -1;
    return s_power_chip.slot;
}

int tv_card_at(int x, int y) {
    for (int i = 0; i < s_ncards; i++)
        if (x >= s_cards[i].x && x < s_cards[i].x + s_cards[i].w && y >= s_cards[i].y && y < s_cards[i].y + s_cards[i].h)
            return s_cards[i].slot;
    return -1;
}

static void big_card(int x, int y, int w, int h, const card_t *c, bool down) {
    uint16_t edge = is_tx(c) ? C_RED : is_rx(c) ? C_GREEN : C_BLUE;
    uint16_t bg = gnd(down ? C_TOAST : C_FOCUS);
    box(x, y, w, h, 10, 3, ink(edge), bg);
    /* the frequency first: its glyph box is taller than its digits, and what's drawn after it goes over the box */
    char big[16], small[8];
    split_freq(c->freq, big, small);
    if (c->name[0]) { /* a named channel: the name large, its frequency under it (HomeChannel) */
        int fy = y + 108;
        int ex = text_at_ink(FONT_DM, x + 20, fy, big, ink(C_SUB), bg, 0);
        int base = fy + ink_bottom(FONT_DM) - ink_top(FONT_DM);
        display_text_f(FONT_TB, ex + 6, base - ink_bottom(FONT_TB), small, ink(C_SUB), bg, 0);
        text_at_ink(FONT_N, x + 20, y + 66, c->name, ink(C_TEXT), bg, w - 40);
    } else { /* a VFO: the frequency as big as the radio draws it */
        int fy = y + 70;
        int ex = text_at_ink(FONT_DL, x + 16, fy, big, freq_ink(), bg, w - 120);
        int base = fy + ink_bottom(FONT_DL) - ink_top(FONT_DL); /* the digits' bottom row */
        display_text_f(FONT_DM, ex + 8, base - ink_bottom(FONT_DM), small, ink(C_SUB), bg, 0);
    }
    text_mid(FONT_T, x + 76, y + 36, c->head, ink(C_SUB), bg, w - 200);
    badge(x + 18, y + 16, 40, c->slot, true, bg);
    state_tag(x + w - 18, y + 36, c, bg);
    chips(x + 20, y + h - 78, 38, x + w - 20, c, bg);
    int segs = (w - 150) / 20;
    meter(x + 20, y + h - 28, segs - 5, 5, 14, c->meter, is_rx(c) ? C_GREEN : C_SUB, bg);
    text_right(FONT_TB, x + w - 18, y + h - 21, c->s, ink(C_SUB), bg);
    frame(x, y, w, h, 10, 3, ink(edge));
}

/* a compact card, as the radio's: the letter outlined, the frequency, what the slot is, its state (no meter) */
static void small_card(int x, int y, int w, int h, const card_t *c, bool down) {
    uint16_t edge = is_tx(c) ? C_RED : is_rx(c) ? C_GREEN : C_LINE;
    uint16_t bg = gnd(down ? C_TOAST : C_SURFACE);
    box(x, y, w, h, 10, 2, ink(edge), bg);
    char big[16], small[8];
    split_freq(c->freq, big, small);
    bool off = !strcmp(c->state, "off");
    int fy = y + (h - (ink_bottom(FONT_DM) - ink_top(FONT_DM))) / 2;
    int ex = text_at_ink(FONT_DM, x + 64, fy, big, off ? ink(C_DIM) : freq_ink(), bg, 0);
    int base = fy + ink_bottom(FONT_DM) - ink_top(FONT_DM);
    ex = display_text_f(FONT_T, ex + 4, base - ink_bottom(FONT_T), small, ink(C_SUB), bg, 0);
    badge(x + 14, y + (h - 36) / 2, 36, c->slot, false, bg);
    int tx = ex + 24, xr = x + w - 16;
    int sw = c->state[0] ? display_text_width_f(is_rx(c) || is_tx(c) ? FONT_TB : FONT_T, c->state) + 36 : 0;
    state_tag(xr, y + h / 2, c, bg);
    const char *l1 = c->name[0] ? c->name : c->head;
    char l2[40];
    if (c->name[0]) snprintf(l2, sizeof l2, "%s", c->head);
    else snprintf(l2, sizeof l2, "%s%s%s%s%s", c->mode, c->tone[0] ? "  " : "", c->tone, c->power[0] ? "  " : "",
                  c->power);
    text_mid(FONT_T, tx, y + h / 2 - 15, l1, ink(c->name[0] ? C_TEXT : C_SUB), bg, xr - sw - tx);
    text_mid(FONT_T, tx, y + h / 2 + 16, l2, ink(C_DIM), bg, xr - sw - tx);
    frame(x, y, w, h, 10, 2, ink(edge));
}

/* ---- the status (a strip over the cards in the Radio view; the header in the Touch view) and the hint bar ---- */
/* a flag as a small outlined tag (the header); returns the x after it */
static int tag(int x, int cy, const char *s, uint16_t c, uint16_t bg) {
    int w = display_text_width_f(FONT_T, s) + 20, h = 32;
    box(x, cy - h / 2, w, h, 6, 1, c, bg);
    text_mid(FONT_T, x + 10, cy, s, c, bg, 0);
    return x + w + 10;
}

/* the radio's flags from x (tags in the header, words in the strip), GPS, supply and clock to the left of xr;
 * returns where the right-hand group starts */
static void status(int x, int xr, int cy, const hc_state_t *st, const char *alert, bool header) {
    uint16_t bg = gnd(C_BG);
    int bar = hc_lv_find("bar", 0);
    char b[32];
    int x0 = x;
    /* the right-hand group first, so the left one knows its room */
    if (bar >= 0) {
        if (header && val(bar, "clock", b, sizeof b) > 0) xr = text_right(FONT_TB, xr, cy, b, ink(C_TEXT), bg) - 22;
        int mv = ival(bar, "supply", -1), tier = ival(bar, "tier", 0);
        if (mv >= 0) {
            snprintf(b, sizeof b, "%d.%d V", mv / 1000, mv % 1000 / 100);
            xr = text_right(FONT_TB, xr, cy, b, ink(tier == 2 ? C_RED : tier == 1 ? C_AMBER : C_GREEN), bg) - 22;
        }
        if (val(bar, "gps", b, sizeof b) > 0 && strcmp(b, "off"))
            xr = text_right(FONT_TB, xr, cy, "GPS", ink(!strcmp(b, "fix") ? C_GREEN : C_DIM), bg) - 22;
    } else if (st) { /* the state record: the supply and GPS */
        /* as the radio's own bar (SBAR-9.3): an icon while the supply is fine, the volts only below 11.7 V (amber)
         * or 10.6 V (red); held while keyed, since the RM-08's sense sags under TX current and the supply doesn't */
        static uint16_t held_mv;
        bool keyed = st->flags & HC_TX;
        for (int i = 0; i < 3; i++) keyed |= (st->slots[i].flags & HC_TRANSMITTING) != 0;
        if (!keyed || !held_mv) held_mv = st->battery_mv;
        unsigned mv = held_mv;
        if (mv && (mv < 11700 || (st->flags & HC_BATTERY_LOW))) {
            snprintf(b, sizeof b, "%u.%u V", mv / 1000, mv % 1000 / 100);
            xr = text_right(FONT_TB, xr, cy, b, ink(mv < 10600 ? C_RED : C_AMBER), bg) - 22;
        } else if (mv) { /* a battery outline, full: 26 x 13, with its nub */
            uint16_t c = ink(C_GREEN);
            int w = 26, h = 13, x1 = xr - 4 - w, y1 = cy - h / 2;
            display_fill(x1, y1, w, 2, c);
            display_fill(x1, y1 + h - 2, w, 2, c);
            display_fill(x1, y1, 2, h, c);
            display_fill(x1 + w - 2, y1, 2, h, c);
            display_fill(x1 + 4, y1 + 4, w - 8, h - 8, c);
            display_fill(x1 + w, y1 + 4, 3, h - 8, c);
            xr = x1 - 22;
        }
        if (st->gps) {
            if (st->sats) snprintf(b, sizeof b, "GPS %u", st->sats);
            else snprintf(b, sizeof b, "GPS");
            xr = text_right(FONT_TB, xr, cy, b, ink(st->sats ? C_GREEN : C_DIM), bg) - 22;
        }
    }
    (void)alert; /* the alert goes in the hint bar (hint_bar), where it fits */
    bool dry = bar >= 0 ? ival(bar, "dry", 0) : st && (st->flags & HC_DRY);
    if (header) {
        if (dry && xr - x > 100) x = tag(x, cy, "Dry TX", ink(C_AMBER), bg);
    }
    if (bar >= 0) {
        static const struct { const char *key, *label; } F[] = {{"lock", "LOCK"}, {"scan", "SCAN"}, {"watch", "WATCH"},
                                                               {"vox", "VOX"}, {"lpm", "LPM"}};
        for (size_t i = 0; i < sizeof F / sizeof F[0]; i++) {
            if (!ival(bar, F[i].key, 0)) continue;
            if (header) { if (xr - x > 90) x = tag(x, cy, F[i].label, ink(C_BLUE), bg); }
            else x = text_mid(FONT_TB, x, cy, F[i].label, ink(C_BLUE), bg, 0) + 18;
        }
        int inbox = ival(bar, "inbox", 0);
        if (inbox) {
            snprintf(b, sizeof b, "MSG %d", inbox);
            if (header) { if (xr - x > 100) x = tag(x, cy, b, ink(C_TEXT), bg); }
            else text_mid(FONT_TB, x, cy, b, ink(C_TEXT), bg, 0);
        }
        if (!header) {
            if (val(bar, "clock", b, sizeof b) > 0) {
                int w = display_text_width_f(FONT_TB, b);
                text_mid(FONT_TB, AX + (TV_AREA_W - w) / 2, cy, b, ink(C_TEXT), bg, 0);
            }
            if (dry) text_mid(FONT_T, x + (inbox ? 120 : 0), cy, "Dry TX", ink(C_AMBER), bg, 0);
        }
    } else if (!header && dry) text_mid(FONT_T, x, cy, "Dry TX", ink(C_AMBER), bg, 0);
    (void)x0;
}

static void strip(int y, const hc_state_t *st) {
    status(AX + 6, AX + TV_AREA_W - 6, y + 17, st, NULL, false);
    display_fill(AX, y + 36, TV_AREA_W, 1, ink(C_LINE));
}

void tv_draw_status(const tv_in_t *in) {
    T = in->theme;
    display_offscreen_begin();
    display_fill(TV_STATUS_X0, TV_STATUS_Y, TV_STATUS_X1 - TV_STATUS_X0, TV_STATUS_H, gnd(C_BG));
    status(TV_STATUS_X0, TV_STATUS_X1, TV_STATUS_Y + TV_STATUS_H / 2, in->have_state ? &in->st : NULL, in->alert, true);
    display_offscreen_end(TV_STATUS_X0, TV_STATUS_Y, TV_STATUS_X1 - TV_STATUS_X0, TV_STATUS_H);
}

/* the hint bar (keycaps: the key bold, its label) or the radio's toast over it */
static void hint_bar(int y, const tv_in_t *in) {
    uint16_t bg = gnd(C_BG);
    display_fill(AX, y - 4, TV_AREA_W, 1, ink(C_LINE));
    int cy = y + 16;
    int t = hc_lv_find("toast", 0);
    if (t >= 0) {
        char head[48], body[96];
        tok(t, 1, head, sizeof head);
        tok(t, 2, body, sizeof body);
        uint16_t tb = gnd(C_TOAST);
        if (N) box(AX, y, TV_AREA_W, 34, 4, 1, NIGHT_INK, 0);
        else display_round_rect(AX, y, TV_AREA_W, 34, 4, tb);
        int x = text_mid(FONT_TB, AX + 12, cy, head, ink(C_TEXT), tb, 0);
        text_mid(FONT_T, x + 14, cy, body, ink(C_SUB), tb, AX + TV_AREA_W - 12 - x - 14);
        return;
    }
    if (in->alert[0] && !in->entry) { /* the panel's alert (health.c) in the hints' place; entry keeps its keys */
        text_mid(FONT_T, AX + 6, cy, in->alert, ink(C_AMBER), bg, TV_AREA_W - 12);
        return;
    }
    static const char *ENTRY[] = {"*", "Point", "OK", "Go", "EXIT", "Back", NULL};
    static const char *HOME[] = {"0-9", "Frequency", "Hold card", "Edit", "A/B", "Slot", NULL};
    int h = in->entry ? -1 : hc_lv_find("hints", 0);
    const char **own = in->entry ? ENTRY : HOME;
    char k[16], l[32];
    int x = AX + 6;
    for (int i = 1;; i += 2) {
        if (h >= 0) {
            if (hc_lv_token(h, i, k, sizeof k) < 0 || hc_lv_token(h, i + 1, l, sizeof l) < 0) break;
        } else {
            if (!own[i - 1]) break;
            strlcpy(k, own[i - 1], sizeof k);
            strlcpy(l, own[i], sizeof l);
        }
        if (!strcmp(k, "^v")) strcpy(k, "\xC2\xB7"); /* no arrow glyph: the keys are beside it */
        int w = display_text_width_f(FONT_TB, k) + 10 + display_text_width_f(FONT_T, l);
        if (x + w > AX + TV_AREA_W - 6) break;
        x = text_mid(FONT_TB, x, cy, k, ink(C_TEXT), bg, 0) + 10;
        x = text_mid(FONT_T, x, cy, l, ink(C_SUB), bg, 0) + 30;
    }
}

/* the radio's popup, over the cards */
static void popup(void) {
    int i = hc_lv_find("popup", 0);
    if (i < 0) return;
    char head[48], body[96];
    tok(i, 1, head, sizeof head);
    tok(i, 2, body, sizeof body);
    int w = TV_AREA_W - 80, h = 150, x = AX + 40, y = AY + (TV_AREA_H - h) / 2;
    uint16_t bg = gnd(C_TOAST);
    box(x, y, w, h, 10, 3, ink(C_BLUE), bg);
    text_mid(FONT_N, x + 24, y + 48, head, ink(C_TEXT), bg, w - 48);
    text_mid(FONT_T, x + 24, y + 108, body, ink(C_SUB), bg, w - 48);
}

/* ---- the screens ---- */
#define STRIP_H 40
#define HINT_H 36

static int s_top; /* the cards' top: under the strip, or the area's top when the status is in the header */

static void home(const tv_in_t *in) {
    card_t cards[3];
    int n = 0;
    for (int i = hc_lv_find("card", 0); i >= 0 && n < 3; i = hc_lv_find("card", i + 1)) card_from_line(i, &cards[n++]);
    if (!n && in->have_state) /* the radio on another screen (transmitting): its state record */
        for (n = 0; n < 3; n++) card_from_state(&in->st, n, &cards[n]);
    int act = 0;
    for (int i = 0; i < n; i++)
        if (cards[i].active) act = i;
    int top = s_top, bottom = AY + TV_AREA_H - HINT_H - 8;
    int gap = 8, small_h = 72;
    int big_h = bottom - top - (n - 1) * (small_h + gap);
    s_ncards = 0;
    s_power_chip.slot = -1;
    int y = top;
    /* in the radio's order, A B C, the active one large (as the radio's home: the slots don't move) */
    for (int i = 0; i < n; i++) {
        bool big = i == act;
        int h = big ? big_h : small_h;
        bool down = in->card_down == cards[i].slot;
        if (big) big_card(AX, y, TV_AREA_W, h, &cards[i], down);
        else small_card(AX, y, TV_AREA_W, h, &cards[i], down);
        s_cards[s_ncards].x = AX;
        s_cards[s_ncards].y = y;
        s_cards[s_ncards].w = TV_AREA_W;
        s_cards[s_ncards].h = h;
        s_cards[s_ncards++].slot = cards[i].slot;
        y += h + gap;
    }
}

/* frequency entry, as the radio's Entry screen: what's typed big with a block cursor, its rows, the note, the tip */
static void entry(const tv_in_t *in) {
    char typed[24], what[48] = "Frequency, MHz", note[96];
    strlcpy(typed, in->typed, sizeof typed);
    strlcpy(note, in->note, sizeof note);
    int sl = in->entry_slot % 3;
    int x = AX, y = s_top, w = TV_AREA_W, h = AY + TV_AREA_H - HINT_H - 8 - y;
    uint16_t bg = gnd(C_FOCUS);
    box(x, y, w, h, 10, 3, ink(C_BLUE), bg);
    /* MHz and three decimals big, the 10 Hz digits small, as on the card: a digit lands in its final size */
    char big[24], small[8];
    bool freq = strstr(what, "MHz") != NULL;
    if (freq) split_freq(typed, big, small);
    else { strlcpy(big, typed, sizeof big); small[0] = 0; }
    int fy = y + 70;
    int ex = text_at_ink(FONT_DL, x + 16, fy, big, freq_ink(), bg, 0);
    int base = fy + ink_bottom(FONT_DL) - ink_top(FONT_DL);
    if (small[0]) ex = display_text_f(FONT_DM, ex + 8, base - ink_bottom(FONT_DM), small, freq_ink(), bg, 0);
    display_fill(ex + 6, base - 8, 34, 9, ink(C_BLUE)); /* the cursor */
    badge(x + 18, y + 16, 40, sl, true, bg);
    text_mid(FONT_T, x + 76, y + 36, what, ink(C_SUB), bg, w - 100);
    int ry = y + 168, nrows = 0;
    display_fill(x + 20, ry - 8, w - 40, 1, ink(C_LINE));
    if (in->have_state) {
        const hc_slot_t *cur = &in->st.slots[sl];
        char now[32], b[48];
        snprintf(now, sizeof now, "%u.%05u", (unsigned)(cur->hz / 1000000), (unsigned)(cur->hz % 1000000 / 10));
        const char *rows[3][2] = {{"Now", now}, {"Slot", b}, {NULL, NULL}};
        snprintf(b, sizeof b, "%c %s", 'A' + sl, cur->channel > 0 ? "on a channel: goes to its VFO" : "VFO");
        for (int k = 0; rows[k][0]; k++) {
            text_mid(FONT_T, x + 24, ry + 18, rows[k][0], ink(C_SUB), bg, 0);
            text_mid(FONT_T, x + 190, ry + 18, rows[k][1], ink(C_TEXT), bg, w - 214);
            ry += 36;
            nrows++;
        }
    }
    /* the note (amber: why not, or the range), then the radio's tip, word-wrapped */
    int tip_lines = nrows < 4 ? 3 : 2;
    int ty = y + h - 16 - tip_lines * 32;
    if (note[0]) text_mid(FONT_T, x + 24, ty - 18, note, ink(C_AMBER), bg, w - 48);
    char tip[160] = "After three digits the point comes by itself; * types it, and * again enters (52*525*).";
    const char *p = tip;
    for (int line = 0; line < tip_lines && *p; line++) {
        char b[64];
        int n = 0, cut = 0;
        while (p[n] && n < (int)sizeof b - 1) {
            b[n] = p[n];
            b[n + 1] = 0;
            if (display_text_width_f(FONT_T, b) > w - 48) break;
            if (p[n] == ' ') cut = n;
            n++;
        }
        if (!p[n]) cut = n;
        if (!cut) cut = n;
        b[cut] = 0;
        text_mid(FONT_T, x + 24, ty + 16 + line * 32, b, ink(C_SUB), bg, w - 48);
        p += cut;
        while (*p == ' ') p++;
    }
    frame(x, y, w, h, 10, 3, ink(C_BLUE));
}

int tv_kind(bool live_ok, bool have_state) {
    if (live_ok && hc_lv_find("card", 0) >= 0) return TV_HOME;
    if (have_state) return TV_HOME;
    if (live_ok && live_can_show()) return TV_LIVE;
    return TV_MIRROR; /* nothing yet: the caller says it's waiting */
}

void tv_draw_area(const tv_in_t *in, int kind) {
    T = in->theme;
    display_offscreen_begin();
    display_fill(AX, AY, TV_AREA_W, TV_AREA_H, gnd(C_BG));
    if (in->status_in_header) s_top = AY;
    else { strip(AY, in->have_state ? &in->st : NULL); s_top = AY + STRIP_H + 4; }
    if (in->entry) {
        s_ncards = 0;
        s_power_chip.slot = -1;
        entry(in);
    } else home(in);
    hint_bar(AY + TV_AREA_H - HINT_H + 2, in);
    popup();
    display_offscreen_end(AX, AY, TV_AREA_W, TV_AREA_H);
    if (in->status_in_header) tv_draw_status(in);
}

/* ---- the keys: the radio's own (its RM-08 names and link codes, as the Radio view's), then the panel's speaker ---- */
#define KR(r) (TV_AREA_Y + (r) * 69)
#define KH 61
#define C3(c) (TV_KEYS_X + (c) * 109)
#define C4(c) (TV_KEYS_X + (c) * 82)
static const tv_key_t KEYS[] = {
    {C3(0), KR(0), 101, KH, 2, "V/M"},  {C3(1), KR(0), 101, KH, 3, "A/B"},   {C3(2), KR(0), 102, KH, 28, "BAND"},
    {C3(0), KR(1), 101, KH, 10, "1"},   {C3(1), KR(1), 101, KH, 11, "2"},    {C3(2), KR(1), 102, KH, 12, "3"},
    {C3(0), KR(2), 101, KH, 14, "4"},   {C3(1), KR(2), 101, KH, 15, "5"},    {C3(2), KR(2), 102, KH, 16, "6"},
    {C3(0), KR(3), 101, KH, 18, "7"},   {C3(1), KR(3), 101, KH, 19, "8"},    {C3(2), KR(3), 102, KH, 20, "9"},
    {C3(0), KR(4), 101, KH, 13, "*"},   {C3(1), KR(4), 101, KH, 17, "0"},    {C3(2), KR(4), 102, KH, 21, "#"},
    {C4(0), KR(5), 74, KH, 31, "EXIT"}, {C4(1), KR(5), 74, KH, 7, "UP"},     {C4(2), KR(5), 74, KH, 8, "DOWN"},
    {C4(3), KR(5), 74, KH, TV_OK, "OK"},
    {C3(0), KR(6), 101, KH, TV_VOL_DOWN, "VOL -"}, {C3(1), KR(6), 101, KH, TV_VOL_MUTE, ""},
    {C3(2), KR(6), 102, KH, TV_VOL_UP, "VOL +"},
};
#define N_KEYS (int)(sizeof KEYS / sizeof KEYS[0])

int tv_keys(const tv_key_t **k) {
    *k = KEYS;
    return N_KEYS;
}

int tv_key_at(int x, int y) {
    for (int i = 0; i < N_KEYS; i++) /* the gaps count to the nearest key: a finger is wide */
        if (x >= KEYS[i].x - 4 && x < KEYS[i].x + KEYS[i].w + 4 && y >= KEYS[i].y - 4 && y < KEYS[i].y + KEYS[i].h + 4)
            return i;
    return -1;
}

static void triangle(int cx, int cy, int s, bool up, uint16_t c) {
    for (int r = 0; r < s; r++) {
        int half = (up ? r : s - 1 - r) * 6 / 10 + 1;
        display_fill(cx - half, cy - s / 2 + r, 2 * half, 1, c);
    }
}

void tv_draw_key(const tv_in_t *in, int i) {
    T = in->theme;
    const tv_key_t *k = &KEYS[i];
    bool down = in->key_down == i;
    bool muted = k->code == TV_VOL_MUTE && (in->vol == 0 || !in->audio_on);
    bool idle = k->code == TV_OK && !in->entry; /* OK enters a typed frequency; nothing to enter: dimmed */
    uint16_t fill = down ? (N ? NIGHT_INK : gnd(C_FOCUS)) : gnd(C_SURFACE);
    uint16_t edge = ink(down ? C_BLUE : muted ? C_AMBER : C_LINE);
    uint16_t fg = down && N ? 0 : ink(muted ? C_AMBER : idle ? C_DIM : C_TEXT);
    display_fill(k->x - 4, k->y - 4, k->w + 8, k->h + 8, gnd(C_BG));
    box(k->x, k->y, k->w, k->h, 6, 2, edge, fill);
    int cx = k->x + k->w / 2, cy = k->y + k->h / 2;
    if (k->code == 7 || k->code == 8) {
        triangle(cx, cy, 22, k->code == 7, fg);
        return;
    }
    char b[16];
    const char *l = k->label;
    if (k->code == TV_VOL_MUTE) {
        if (!in->audio_on) l = "NO AUDIO";
        else if (!in->vol) l = "MUTED";
        else { snprintf(b, sizeof b, "%d%%", in->vol); l = b; }
    }
    int f = l[0] >= '0' && l[0] <= '9' && !l[1] ? FONT_N : l[0] == '*' || l[0] == '#' ? FONT_N : FONT_TB;
    if (display_text_width_f(f, l) > k->w - 8) f = FONT_T;
    int w = display_text_width_f(f, l);
    text_mid(f, cx - w / 2, cy, l, fg, fill, 0);
}

void tv_draw_keys(const tv_in_t *in) {
    for (int i = 0; i < N_KEYS; i++) tv_draw_key(in, i);
}

/* the header's theme button: what Touch draws in. Radio: the radio's own theme (a half-filled disc, "as the radio");
 * Night: a crescent; Day: a sun. */
void tv_draw_theme_icon(int mode, int theme, bool down) {
    T = theme;
    int x = TV_NIGHT_X, y = TV_NIGHT_Y, s = TV_NIGHT_S, cx = x + s / 2, cy = y + s / 2;
    uint16_t c = down ? (N ? NIGHT_INK : gnd(C_FOCUS)) : gnd(C_SURFACE);
    uint16_t fg = down && N ? 0 : ink(C_SUB);
    display_fill(x, y, s, s, gnd(C_BG));
    display_round_rect(x, y, s, s, 12, c);
    if (!N && !down) frame(x, y, s, s, 12, 1, ink(C_LINE));
    if (mode == TV_MODE_NIGHT) {
        display_round_rect(x + 14, y + 14, 32, 32, 16, fg);
        display_round_rect(x + 24, y + 8, 30, 30, 15, c);
    } else if (mode == TV_MODE_DAY) {
        display_round_rect(cx - 9, cy - 9, 18, 18, 9, fg);
        static const signed char R[8][2] = {{0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}};
        for (int k = 0; k < 8; k++) {
            int d = R[k][0] && R[k][1] ? 13 : 17;
            display_round_rect(cx + R[k][0] * d - 3, cy + R[k][1] * d - 3, 6, 6, 3, fg);
        }
    } else { /* as the radio: a disc, its left half filled */
        display_round_rect(cx - 16, cy - 16, 32, 32, 16, fg);
        display_round_rect(cx - 13, cy - 13, 26, 26, 13, c);
        for (int r = -13; r <= 13; r++) {
            int half = 0;
            while ((half + 1) * (half + 1) + r * r <= 13 * 13) half++;
            display_fill(cx - half, cy + r, half, 1, fg);
        }
    }
}

/* ---- the panel's own pages (touchview.h's TVP_*) ---- */
const char *const TVP_MODE_WORDS[TVP_MODES] = {"fm", "nfm", "am", "nam", "wfm"};
static const char *const MODE_LABEL[TVP_MODES] = {"FM", "NFM", "AM", "NAM", "WFM"};
static const char *const POWER_WORD[3] = {"low", "mid", "high"};
static const char *const CTCSS[] = {"67.0", "69.3", "71.9", "74.4", "77.0", "79.7", "82.5", "85.4", "88.5", "91.5",
    "94.8", "97.4", "100.0", "103.5", "107.2", "110.9", "114.8", "118.8", "123.0", "127.3", "131.8", "136.5", "141.3",
    "146.2", "150.0", "151.4", "156.7", "159.8", "162.2", "165.5", "167.9", "171.3", "173.8", "177.3", "179.9", "183.5",
    "186.2", "189.9", "192.8", "196.6", "199.5", "203.5", "206.5", "210.7", "218.1", "225.7", "229.1", "233.6", "241.8",
    "250.3", "254.1"};
static const char *const OFFSETS[] = {"0.100", "0.500", "0.600", "1.000", "1.600", "2.000", "3.000", "5.000", "7.600",
    "9.000", "10.000", "12.000", "20.000"};
const char *tvp_ctcss(int i) { return i >= 0 && i < (int)(sizeof CTCSS / sizeof *CTCSS) ? CTCSS[i] : "100.0"; }
int tvp_ctcss_count(void) { return sizeof CTCSS / sizeof *CTCSS; }
const char *tvp_offset(int i) { return i >= 0 && i < (int)(sizeof OFFSETS / sizeof *OFFSETS) ? OFFSETS[i] : "0.600"; }
int tvp_offset_count(void) { return sizeof OFFSETS / sizeof *OFFSETS; }
static const char *const STEP_WORDS[] = {"10Hz", "50Hz", "100Hz", "500Hz", "1kHz", "2.5kHz", "5kHz", "6.25kHz",
                                         "8.33kHz", "10kHz", "12.5kHz", "25kHz", "50kHz", "100kHz"};
const char *tvp_step_word(int i) { return i >= 0 && i < tvp_step_count() ? STEP_WORDS[i] : "12.5kHz"; }
int tvp_step_count(void) { return sizeof STEP_WORDS / sizeof *STEP_WORDS; }
/* "12.5kHz" as "12.5k" (kHz), "500Hz" as it is */
static void step_label(const char *w, char *out, size_t cap) {
    size_t n = strspn(w, "0123456789.");
    snprintf(out, cap, "%.*s%s", (int)n, w, !strcmp(w + n, "kHz") ? "k" : w + n);
}

static void copy_trim(char *out, size_t cap, const char *s, size_t n);
/* key=value in a slot line, "" none */
static void kv(const char *l, const char *key, char *out, size_t cap) {
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *p = l; (p = strstr(p, key)); p++) {
        if ((p != l && p[-1] != ' ') || p[kl] != '=') continue;
        p += kl + 1;
        size_t n = strcspn(p, " \n");
        if (n >= cap) n = cap - 1;
        memcpy(out, p, n);
        out[n] = 0;
        return;
    }
}

void tvp_parse_slot(tvp_t *p, const char *text) {
    const char *l = text;
    while (l && *l && !(l[0] == 'A' + p->slot && (l[1] == '*' || l[1] == ' '))) { l = strchr(l, '\n'); if (l) l++; }
    if (!l || !*l) return;
    char line[160];
    size_t n = strcspn(l, "\n");
    if (n >= sizeof line) n = sizeof line - 1;
    memcpy(line, l, n);
    line[n] = 0;
    p->have = true;
    p->active = line[1] == '*';
    p->scanning = strstr(line, " scanning") != NULL;
    const char *r = line + 3;
    const char *mhz = r; /* the frequency: the first word with a point and digits only */
    for (const char *q = r; *q; q++)
        if ((q == r || q[-1] == ' ') && *q >= '0' && *q <= '9') {
            size_t k = strspn(q, "0123456789.");
            if (memchr(q, '.', k) && (q[k] == ' ' || !q[k])) { mhz = q; break; }
        }
    size_t wl = mhz > r ? (size_t)(mhz - r) : 0;
    while (wl && r[wl - 1] == ' ') wl--;
    if (wl >= sizeof p->where) wl = sizeof p->where - 1;
    memcpy(p->where, r, wl);
    p->where[wl] = 0;
    p->on_vfo = !strncmp(p->where, "vfo", 3);
    if (p->on_vfo) strcpy(p->where, "VFO");
    else if (!strncmp(p->where, "aprs", 4)) strcpy(p->where, "APRS");
    size_t fl = strspn(mhz, "0123456789.");
    if (fl >= sizeof p->freq) fl = sizeof p->freq - 1;
    memcpy(p->freq, mhz, fl);
    p->freq[fl] = 0;
    char v[24];
    kv(line, "mode", v, sizeof v);
    p->mode = -1;
    for (int i = 0; i < TVP_MODES; i++) if (!strcasecmp(v, MODE_LABEL[i])) p->mode = i;
    kv(line, "power", v, sizeof v);
    p->power = -1;
    for (int i = 0; i < 3; i++) if (!strcasecmp(v, POWER_WORD[i])) p->power = i;
    kv(line, "tone", p->tx, sizeof p->tx);
    if (p->tx[0]) strcpy(p->rx, p->tx);
    else { kv(line, "txtone", p->tx, sizeof p->tx); kv(line, "rxtone", p->rx, sizeof p->rx); }
    if (!p->tx[0]) strcpy(p->tx, "off");
    if (!p->rx[0]) strcpy(p->rx, "off");
    kv(line, "offset", p->offset, sizeof p->offset);
    p->split = false;
    if (!p->offset[0]) { kv(line, "tx", p->offset, sizeof p->offset); p->split = p->offset[0] != 0; }
    if (!p->offset[0]) strcpy(p->offset, "simplex");
    kv(line, "sql", v, sizeof v);
    p->sql = v[0] >= '0' && v[0] <= '9' && !v[1] ? v[0] - '0' : -1;
    kv(line, "step", v, sizeof v);
    p->step_i = -1;
    for (int i = 0; i < tvp_step_count(); i++) if (!strcasecmp(v, STEP_WORDS[i])) p->step_i = i;
    /* the steppers start at what the radio has */
    const char *t = strcmp(p->tx, "off") ? p->tx : p->rx;
    for (int i = 0; i < tvp_ctcss_count(); i++) if (!strcmp(t, CTCSS[i])) p->tone_i = i;
    if (!p->split && (p->offset[0] == '+' || p->offset[0] == '-')) {
        double o = atof(p->offset + 1);
        for (int i = 0; i < tvp_offset_count(); i++) if (o > atof(OFFSETS[i]) - 0.0005 && o < atof(OFFSETS[i]) + 0.0005) p->off_i = i;
    }
}

void tvp_parse_xb(tvp_t *p, const char *text) {
    size_t n = strcspn(text, "\n");
    if (n >= sizeof p->xb) n = sizeof p->xb - 1;
    memcpy(p->xb, text, n);
    p->xb[n] = 0;
    p->xb_running = strstr(p->xb, "running") != NULL || strstr(p->xb, "started") != NULL;
}

/* `choices`' lines: "0 7 1 1 Theme: Dark", then "* Dark", "  Daylight" ..., or "typed: a capcode ..." */
static const char *choice_line(const char *text, int i, size_t *len) {
    const char *l = text ? strchr(text, '\n') : NULL; /* past the setting's line */
    int k = 0;
    while (l && *l) {
        if (*l == '\n') l++;
        size_t n = strcspn(l, "\n");
        if (n >= 3 && (l[0] == '*' || l[0] == ' ') && l[1] == ' ') {
            if (k++ == i) { *len = n; return l; }
        }
        l += n;
    }
    return NULL;
}
int tvp_choice_count(const char *text) {
    int n = 0;
    size_t len;
    while (choice_line(text, n, &len)) n++;
    return n;
}
bool tvp_choice(const char *text, int i, char *val, size_t vn, bool *now) {
    size_t n;
    const char *l = choice_line(text, i, &n);
    if (!l) return false;
    *now = l[0] == '*';
    copy_trim(val, vn, l + 2, n - 2);
    return true;
}
bool tvp_choice_typed(const char *text, char *what, size_t wn) {
    const char *t = text ? strstr(text, "\ntyped: ") : NULL;
    if (!t) return false;
    copy_trim(what, wn, t + 8, strcspn(t + 8, "\n"));
    return true;
}

/* `dump`'s setting lines: "set 0 7 1 Dark                    # Theme" and "# 0 9 4 Region: X (changes only on the radio)" */
static const char *setting_line(const char *dump, int i, size_t *len, bool *note) {
    int k = 0;
    for (const char *l = dump; l && *l;) {
        size_t n = strcspn(l, "\n");
        if (!strncmp(l, "# Zones", 7) || !strncmp(l, "end", 3)) break;
        bool set = !strncmp(l, "set 0 ", 6);
        bool radio = !strncmp(l, "# 0 ", 4) && memchr(l, ':', n);
        if (set || radio) {
            if (k++ == i) { *len = n; *note = radio; return l; }
        }
        l += n;
        if (*l) l++;
    }
    return NULL;
}
int tvp_setting_count(const char *dump) {
    int n = 0;
    size_t len;
    bool note;
    while (dump && setting_line(dump, n, &len, &note)) n++;
    return n;
}
static void copy_trim(char *out, size_t cap, const char *s, size_t n) {
    while (n && s[0] == ' ') { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}
/* The radio's menu pages that hold others (0 A B's children 1..max), from Ferrite's settings.golden (b1d752a7): a
 * dump line's path is 0 A B, and C after it only on these; what follows is the value ("set 0 1 2 5 s": Resume, "5 s";
 * "set 0 7 1 1 Dark": Theme). */
static const struct { unsigned char a, b, max; } PARENTS[] = {{1, 6, 4}, {2, 6, 4}, {3, 1, 6}, {4, 2, 6}, {4, 5, 2},
    {5, 5, 7}, {5, 6, 5}, {5, 7, 3}, {5, 9, 9}, {7, 1, 2}, {7, 3, 5}, {7, 4, 5}, {7, 5, 6}, {7, 7, 3}, {8, 2, 3},
    {8, 5, 5}, {8, 6, 2}, {8, 8, 5}, {9, 1, 3}, {9, 2, 3}, {9, 3, 3}, {9, 7, 2}, {9, 9, 4}};
static int parent_max(int a, int b) {
    for (size_t i = 0; i < sizeof PARENTS / sizeof *PARENTS; i++)
        if (PARENTS[i].a == a && PARENTS[i].b == b) return PARENTS[i].max;
    return 0;
}
bool tvp_setting(const char *dump, int i, char *path, size_t pn, char *name, size_t nn, char *val, size_t vn, bool *note) {
    size_t n;
    const char *l = dump ? setting_line(dump, i, &n, note) : NULL;
    if (!l) return false;
    const char *e = l + n, *p = l + (*note ? 2 : 4), *q = p;
    int num[4], k = 0;
    while (q < e && k < 4) { /* 0, A, B, then C if 0 A B is a page of pages */
        const char *w = q;
        int v = 0;
        while (w < e && *w >= '0' && *w <= '9') v = v * 10 + (*w++ - '0');
        if (w == q || w - q > 2 || (w < e && *w != ' ' && *w != ':')) break;
        if (k == 3 && !(v >= 1 && v <= parent_max(num[1], num[2]))) break;
        num[k++] = v;
        q = w;
        if (k == 3 && !parent_max(num[1], num[2])) break;
        if (q < e && *q == ' ' && k < 4) q++;
        else break;
    }
    while (q > p && q[-1] == ' ') q--;
    if (q < e && *q == ' ') q++;
    copy_trim(path, pn, p, q - p);
    if (path[0] && path[strlen(path) - 1] == ':') path[strlen(path) - 1] = 0;
    if (*note) { /* "Region: X (changes only on the radio)" */
        const char *c = memchr(q, ':', e - q);
        copy_trim(name, nn, q, c ? (size_t)(c - q) : (size_t)(e - q));
        const char *v = c ? c + 1 : e, *paren = v;
        while (paren < e && *paren != '(') paren++;
        copy_trim(val, vn, v, paren - v);
    } else {
        const char *h = q;
        while (h + 3 <= e && strncmp(h, "  #", 3)) h++;
        if (h + 3 > e) h = e;
        copy_trim(val, vn, q, h - q);
        copy_trim(name, nn, h + 3 < e ? h + 3 : e, h + 3 < e ? (size_t)(e - h - 3) : 0);
    }
    return true;
}
bool tvp_setting_blocked(const char *path) {
    int a = -1, b = -1, c = -1;
    sscanf(path, "%d %d %d", &a, &b, &c);
    if (a != 0) return true;
    if (b == 9) return true;
    if (b == 8 && (c == 2 || c == 8)) return true;
    if (b == 5 && (c == 3 || c == 6 || c == 7)) return true;
    return false;
}

/* the section names of the radio's menu (0 1 .. 0 9) */
static const char *section(const char *path) {
    static const char *const S[] = {"", "Scan", "Channels", "Tools", "Decode", "APRS", "GPS", "Display", "Transmit",
                                    "System"};
    int a = -1, b = -1;
    sscanf(path, "%d %d", &a, &b);
    return b >= 1 && b <= 9 ? S[b] : "";
}

/* hits, as last drawn */
static struct { short x, y, w, h; int id; } s_hits[96];
static int s_nhits;
static void hit_add(int x, int y, int w, int h, int id) {
    if (s_nhits < (int)(sizeof s_hits / sizeof *s_hits)) {
        s_hits[s_nhits].x = x; s_hits[s_nhits].y = y; s_hits[s_nhits].w = w; s_hits[s_nhits].h = h;
        s_hits[s_nhits++].id = id;
    }
}
int tvp_hit(int x, int y) {
    for (int i = 0; i < s_nhits; i++)
        if (x >= s_hits[i].x - 3 && x < s_hits[i].x + s_hits[i].w + 3 && y >= s_hits[i].y - 3 && y < s_hits[i].y + s_hits[i].h + 3)
            return s_hits[i].id;
    return 0;
}

static int s_pdown; /* the hit held, while drawing */
/* a button: on = selected (filled), dim = can't now */
static void pbtn(int x, int y, int w, int h, int id, const char *label, bool on, bool dim, int f) {
    bool down = s_pdown == id && id;
    uint16_t fill = on ? (N ? NIGHT_INK : ink(C_BLUE)) : down ? (N ? NIGHT_INK : gnd(C_FOCUS)) : gnd(C_SURFACE);
    uint16_t edge = on ? ink(C_BLUE) : ink(down ? C_BLUE : C_LINE);
    uint16_t fg = on || (down && N) ? on_fill() : ink(dim ? C_DIM : C_TEXT);
    box(x, y, w, h, 6, 2, edge, fill);
    if (display_text_width_f(f, label) > w - 10) f = FONT_TB;
    if (display_text_width_f(f, label) > w - 10) f = FONT_T;
    int tw = display_text_width_f(f, label);
    text_mid(f, x + (w - tw) / 2, y + h / 2, label, fg, fill, w - 8);
    frame(x, y, w, h, 6, 2, edge); /* over the text's ground */
    if (id && !dim) hit_add(x, y, w, h, id);
}
static void val_box(int x, int y, int w, int h, const char *v, uint16_t c);
static void row_label(int y, int h, const char *s) { text_mid(FONT_T, AX, y + h / 2, s, ink(C_SUB), gnd(C_BG), 120); }

/* right: where the head's buttons on the right start (AX + TV_AREA_W when none) */
static void page_head(const tvp_t *p, const char *title, const char *sub, int right) {
    uint16_t bg = gnd(C_BG);
    int w = right - (AX + 128) - 10;
    pbtn(AX, AY, 112, 52, TVP_H_BACK, "Back", false, false, FONT_TB);
    if (sub && sub[0]) text_mid(FONT_T, AX + 128, AY + 44, sub, ink(C_SUB), bg, w);
    text_mid(FONT_TB, AX + 128, AY + 12, title, ink(C_TEXT), bg, w); /* over the line under it */
    (void)p;
}
static void page_msg(const tvp_t *p) {
    int y = AY + TV_AREA_H - HINT_H + 2;
    display_fill(AX, y - 4, TV_AREA_W, 1, ink(C_LINE));
    uint16_t c = p->msg_kind == 1 ? ink(C_AMBER) : p->msg_kind == 2 ? ink(C_BLUE) : ink(C_SUB);
    text_mid(FONT_T, AX + 6, y + 16, p->msg, c, gnd(C_BG), TV_AREA_W - 12);
}

static void menu_page(const tvp_t *p) {
    page_head(p, "Radio", "From the panel", AX + TV_AREA_W);
    int y = AY + 76, w = (TV_AREA_W - 2 * 12) / 3;
    static const char *const SL[3] = {"Slot A", "Slot B", "Slot C"};
    for (int i = 0; i < 3; i++) {
        pbtn(AX + i * (w + 12), y, w, 96, TVP_H_SLOT + i, SL[i], false, false, FONT_N);
    }
    text_mid(FONT_T, AX, y + 116, "A slot's mode, power, tones, offset", ink(C_SUB), gnd(C_BG), TV_AREA_W);
    y += 150;
    pbtn(AX, y, w, 96, TVP_H_SET, "Settings", false, false, FONT_TB);
    pbtn(AX + w + 12, y, w, 96, TVP_H_XB, "Crossband", false, false, FONT_TB);
    pbtn(AX + 2 * (w + 12), y, w, 96, TVP_H_SCOPE, "Band scope", false, false, FONT_TB);
    text_mid(FONT_T, AX, y + 116, "Settings, the repeater, the band", ink(C_SUB), gnd(C_BG), TV_AREA_W);
}

static void vfo_page(const tvp_t *p) {
    char title[64], sub[96];
    snprintf(title, sizeof title, "Slot %c%s", 'A' + p->slot, p->have && p->active ? "  (active)" : "");
    if (p->have) snprintf(sub, sizeof sub, "%s  %s%s", p->freq, p->where, p->scanning ? "  scanning" : ""); /* the frequency first: a long name is what's cut */
    else strcpy(sub, "Reading the slot...");
    page_head(p, title, sub, p->have && !p->active ? AX + TV_AREA_W - 150 : AX + TV_AREA_W);
    if (p->have && !p->active) pbtn(AX + TV_AREA_W - 150, AY, 150, 52, TVP_H_ACTIVE, "Activate", false, false, FONT_TB);
    bool can = p->have;
    int x0 = AX + 128, w = TV_AREA_W - 128, y = AY + 66, h = 52, gap = 10; /* the labels' column: "Squelch" fits */
    row_label(y, h, "Mode");
    int bw = (w - 4 * 8) / 5;
    for (int i = 0; i < TVP_MODES; i++)
        pbtn(x0 + i * (bw + 8), y, bw, h, TVP_H_MODE + i, MODE_LABEL[i], can && p->mode == i, !can, FONT_TB);
    y += h + gap;
    row_label(y, h, "Power");
    static const char *const PL[3] = {"Low", "Mid", "High"};
    bw = (w - 2 * 8) / 3;
    for (int i = 0; i < 3; i++) pbtn(x0 + i * (bw + 8), y, bw, h, TVP_H_POWER + i, PL[i], can && p->power == i, !can, FONT_TB);
    y += h + gap;
    /* tone: off, on TX (to open a repeater), on TX and RX (tone squelch) */
    bool dcs = p->tx[0] == 'D' || p->rx[0] == 'D';
    bool tx = strcmp(p->tx, "off") != 0, rx = strcmp(p->rx, "off") != 0;
    int tmode = !tx && !rx ? 0 : tx && rx && !strcmp(p->tx, p->rx) ? 2 : tx && !rx ? 1 : -1;
    row_label(y, h, "Tone");
    bw = (w - 12 - 208) / 3;
    pbtn(x0, y, bw, h, TVP_H_TONE_OFF, "Off", can && tmode == 0, !can, FONT_TB);
    pbtn(x0 + bw + 4, y, bw, h, TVP_H_TONE_TX, "TX", can && tmode == 1, !can, FONT_TB);
    pbtn(x0 + 2 * (bw + 4), y, bw, h, TVP_H_TONE_SQL, "TX+RX", can && tmode == 2, !can, FONT_TB);
    int sx = x0 + w - 208;
    pbtn(sx, y, 52, h, TVP_H_TONE_DN, "<", false, !can || dcs, FONT_TB);
    char tv[24];
    if (dcs || tmode < 0) snprintf(tv, sizeof tv, "%s/%s", p->tx, p->rx);
    else snprintf(tv, sizeof tv, "%s", tvp_ctcss(p->tone_i));
    int tw = display_text_width_f(FONT_TB, tv);
    display_fill(sx + 54, y, 100, h, gnd(C_BG));
    text_mid(FONT_TB, sx + 54 + (100 - tw) / 2, y + h / 2, tv, ink(tmode > 0 ? C_TEXT : C_SUB), gnd(C_BG), 100);
    pbtn(sx + 156, y, 52, h, TVP_H_TONE_UP, ">", false, !can || dcs, FONT_TB);
    y += h + gap;
    row_label(y, h, "Offset");
    int omode = p->split ? -1 : p->offset[0] == '-' ? 1 : p->offset[0] == '+' ? 2 : 0;
    pbtn(x0, y, bw, h, TVP_H_OFF_SIMPLEX, "Off", can && omode == 0, !can, FONT_TB);
    pbtn(x0 + bw + 4, y, bw, h, TVP_H_OFF_MINUS, "-", can && omode == 1, !can, FONT_TB);
    pbtn(x0 + 2 * (bw + 4), y, bw, h, TVP_H_OFF_PLUS, "+", can && omode == 2, !can, FONT_TB);
    pbtn(sx, y, 52, h, TVP_H_OFF_DN, "<", false, !can, FONT_TB);
    char ov[24];
    if (p->split) snprintf(ov, sizeof ov, "TX %s", p->offset);
    else snprintf(ov, sizeof ov, "%s", tvp_offset(p->off_i));
    tw = display_text_width_f(FONT_TB, ov);
    display_fill(sx + 54, y, 100, h, gnd(C_BG));
    text_mid(FONT_TB, sx + 54 + (100 - tw) / 2, y + h / 2, ov, ink(omode > 0 ? C_TEXT : C_SUB), gnd(C_BG), 100);
    pbtn(sx + 156, y, 52, h, TVP_H_OFF_UP, ">", false, !can, FONT_TB);
    y += h + gap;
    /* squelch (any slot) and a VFO's step: Ferrite after 0.9.18 says them in the slot's line (ferrite#816) */
    row_label(y, h, "Squelch");
    bool sq = can && p->sql >= 0, st = can && p->step_i >= 0;
    pbtn(x0, y, 52, h, TVP_H_SQL_DN, "<", false, !sq || p->sql <= 0, FONT_TB);
    char qv[8] = "-";
    if (sq) snprintf(qv, sizeof qv, "%d", p->sql);
    display_fill(x0 + 54, y, 64, h, gnd(C_BG));
    tw = display_text_width_f(FONT_TB, qv);
    text_mid(FONT_TB, x0 + 54 + (64 - tw) / 2, y + h / 2, qv, ink(sq ? C_TEXT : C_DIM), gnd(C_BG), 64);
    pbtn(x0 + 120, y, 52, h, TVP_H_SQL_UP, ">", false, !sq || p->sql >= 9, FONT_TB);
    text_mid(FONT_T, x0 + 190, y + h / 2, "Step", ink(C_SUB), gnd(C_BG), 80);
    pbtn(sx, y, 52, h, TVP_H_STEP_DN, "<", false, !st || p->step_i <= 0, FONT_TB);
    char sv[16] = "-";
    if (st) step_label(STEP_WORDS[p->step_i], sv, sizeof sv);
    val_box(sx + 54, y, 100, h, sv, ink(st ? C_TEXT : C_DIM));
    pbtn(sx + 156, y, 52, h, TVP_H_STEP_UP, ">", false, !st || p->step_i >= tvp_step_count() - 1, FONT_TB);
    y += h + gap + 4;
    const char *foot = !p->have ? "" : !p->on_vfo ? "On a channel: no step here"
                     : p->sql < 0 ? "Squelch and step need Ferrite after 0.9.18" : "";
    text_mid(FONT_T, AX, y + 10, foot, ink(C_DIM), gnd(C_BG), TV_AREA_W);
}

int tvp_rows_shown(void) { return 9; }
#define ROW_H 41
static void settings_page(const tvp_t *p) {
    int n = tvp_setting_count(p->dump);
    char sub[48];
    if (!p->dump) strcpy(sub, "Reading the radio's settings...");
    else snprintf(sub, sizeof sub, "%d settings", n);
    int bx = AX + TV_AREA_W - 3 * 72 - 16;
    page_head(p, "Radio settings", sub, bx);
    pbtn(bx, AY, 72, 52, TVP_H_PG_UP, "Up", false, p->first <= 0, FONT_TB);
    pbtn(bx + 80, AY, 72, 52, TVP_H_PG_DN, "Down", false, p->first + tvp_rows_shown() >= n, FONT_TB);
    pbtn(bx + 160, AY, 72, 52, TVP_H_REFRESH, "Read", false, false, FONT_TB);
    uint16_t bg = gnd(C_BG);
    int y = AY + 64;
    for (int r = 0; r < tvp_rows_shown(); r++, y += ROW_H) {
        char path[16], name[48], val[48];
        bool note;
        int i = p->first + r;
        if (!tvp_setting(p->dump, i, path, sizeof path, name, sizeof name, val, sizeof val, &note)) break;
        bool toggle = !note && !tvp_setting_blocked(path) && (!strcmp(val, "On") || !strcmp(val, "Off"));
        bool down = s_pdown == TVP_H_ROW + i;
        uint16_t rb = down ? (N ? NIGHT_INK : gnd(C_FOCUS)) : bg;
        display_fill(AX, y, TV_AREA_W, ROW_H - 1, rb);
        display_fill(AX, y + ROW_H - 1, TV_AREA_W, 1, ink(C_LINE));
        const char *where = section(path);
        uint16_t fg = down && N ? 0 : ink(C_TEXT), sb = down && N ? 0 : ink(C_DIM);
        text_mid(FONT_T, AX + 4, y + ROW_H / 2, where, sb, rb, 140);
        int vw = display_text_width_f(FONT_TB, val);
        text_mid(FONT_TB, AX + 152, y + ROW_H / 2, name, fg, rb, TV_AREA_W - 152 - vw - 24);
        uint16_t vc = down && N ? 0 : toggle ? ink(!strcmp(val, "On") ? C_GREEN : C_SUB) : ink(note || tvp_setting_blocked(path) ? C_DIM : C_SUB);
        text_right(FONT_TB, AX + TV_AREA_W - 8, y + ROW_H / 2, val, vc, rb);
        display_fill(AX, y + ROW_H - 1, TV_AREA_W, 1, ink(C_LINE)); /* over the texts' ground */
        hit_add(AX, y, TV_AREA_W, ROW_H - 1, TVP_H_ROW + i);
    }
}

static void xb_page(const tvp_t *p) {
    page_head(p, "Crossband", p->xb[0] ? "" : "Reading...", AX + TV_AREA_W);
    uint16_t bg = gnd(C_BG);
    int y = AY + 90;
    text_mid(FONT_TB, AX, y, p->xb_running ? "Running" : p->xb[0] ? "Off" : "", ink(p->xb_running ? C_GREEN : C_SUB), bg, 0);
    const char *s = strchr(p->xb, '(');
    char sides[64] = "";
    if (s) { copy_trim(sides, sizeof sides, s + 1, strcspn(s + 1, ")")); }
    else if ((s = strstr(p->xb, "running, "))) copy_trim(sides, sizeof sides, s + 9, strcspn(s + 9, ","));
    int sf = display_text_width_f(FONT_N, sides) <= TV_AREA_W ? FONT_N : FONT_TB; /* "A 146.52000 <-> B 443.47500" whole */
    text_mid(sf, AX, y + 60, sides, ink(C_TEXT), bg, TV_AREA_W);
    y += 120;
    char lbl[40];
    if (p->xb_running) strcpy(lbl, "Stop");
    else if (p->hold_pct > 0) snprintf(lbl, sizeof lbl, "Keep holding... %d%%", p->hold_pct);
    else strcpy(lbl, "Hold to start");
    pbtn(AX, y, TV_AREA_W, 96, TVP_H_XB_GO, lbl, p->xb_running, !p->xb[0], FONT_N);
    if (!p->xb_running && p->hold_pct > 0) display_fill(AX + 6, y + 88, (TV_AREA_W - 12) * p->hold_pct / 100, 4, ink(C_AMBER));
    text_mid(FONT_T, AX, y + 126, "It transmits what the other slot hears.",
             ink(C_DIM), bg, TV_AREA_W);
    text_mid(FONT_T, AX, y + 152, "Sides and timeouts: radio menu 0 3 4", ink(C_DIM), bg, TV_AREA_W);
}

/* a stepper's value, centred in its box (the small font when it doesn't fit) */
static void val_box(int x, int y, int w, int h, const char *v, uint16_t c) {
    uint16_t bg = gnd(C_BG);
    display_fill(x, y, w, h, bg);
    int f = display_text_width_f(FONT_TB, v) <= w - 4 ? FONT_TB : FONT_T;
    int tw = display_text_width_f(f, v);
    text_mid(f, x + (w - tw) / 2, y + h / 2, v, c, bg, w);
}

/* a setting's values (`choices`): one a row, the one in use marked; a tap sets it */
static void choices_page(const tvp_t *p) {
    int n = tvp_choice_count(p->choices);
    char sub[64], typed[96];
    bool is_typed = tvp_choice_typed(p->choices, typed, sizeof typed);
    if (!p->choices) strcpy(sub, "Reading its values...");
    else if (is_typed) snprintf(sub, sizeof sub, "MENU %s", p->cpath);
    else snprintf(sub, sizeof sub, "MENU %s", p->cpath);
    int bx = AX + TV_AREA_W - 2 * 72 - 8;
    page_head(p, p->cname, sub, bx);
    pbtn(bx, AY, 72, 52, TVP_H_PG_UP, "Up", false, p->first <= 0, FONT_TB);
    pbtn(bx + 80, AY, 72, 52, TVP_H_PG_DN, "Down", false, p->first + tvp_rows_shown() >= n, FONT_TB);
    uint16_t bg = gnd(C_BG);
    int y = AY + 64;
    if (is_typed) {
        text_mid(FONT_TB, AX, y + 40, typed, ink(C_TEXT), bg, TV_AREA_W);
        text_mid(FONT_T, AX, y + 80, "No keyboard here: type it on the radio.", ink(C_DIM), bg, TV_AREA_W);
        return;
    }
    for (int r = 0; r < tvp_rows_shown(); r++, y += ROW_H) {
        char val[64];
        bool now;
        int i = p->first + r;
        if (!tvp_choice(p->choices, i, val, sizeof val, &now)) break;
        bool down = s_pdown == TVP_H_CHOICE + i;
        uint16_t rb = down ? (N ? NIGHT_INK : gnd(C_FOCUS)) : bg;
        display_fill(AX, y, TV_AREA_W, ROW_H - 1, rb);
        uint16_t fg = down && N ? 0 : ink(now ? C_GREEN : C_TEXT);
        if (now) text_mid(FONT_TB, AX + 8, y + ROW_H / 2, "*", fg, rb, 20);
        text_mid(FONT_TB, AX + 36, y + ROW_H / 2, val, fg, rb, TV_AREA_W - 120);
        if (now) text_right(FONT_T, AX + TV_AREA_W - 8, y + ROW_H / 2, "in use", down && N ? 0 : ink(C_SUB), rb);
        display_fill(AX, y + ROW_H - 1, TV_AREA_W, 1, ink(C_LINE));
        hit_add(AX, y, TV_AREA_W, ROW_H - 1, TVP_H_CHOICE + i);
    }
}

/* ---- the band scope (LINK-84) ---- */
const uint16_t TVP_SCOPE_STEPS[8] = {500, 625, 833, 1000, 1250, 2500, 5000, 10000}; /* 5 kHz on (the radio's STEP_MIN) */
const uint8_t TVP_SCOPE_BARS[4] = {30, 60, 120, 240};
#define SC_Y (AY + 64)
#define SC_H 226
#define SC_W (TV_AREA_W - 52) /* the levels' labels to its right */
int tvp_scope_bar(int x, int bars) {
    if (bars <= 0) return 0;
    int b = (x - AX) * bars / SC_W;
    return b < 0 ? 0 : b >= bars ? bars - 1 : b;
}
static void mhz4(uint32_t f10, char *out, size_t cap) { snprintf(out, cap, "%lu.%04lu", (unsigned long)(f10 / 100000), (unsigned long)(f10 % 100000 / 10)); }
static void khz(uint16_t s10, char *out, size_t cap) { /* "12.5k" */
    if (s10 % 100 == 0) snprintf(out, cap, "%uk", s10 / 100);
    else if (s10 % 10 == 0) snprintf(out, cap, "%u.%uk", s10 / 100, s10 % 100 / 10);
    else snprintf(out, cap, "%u.%02uk", s10 / 100, s10 % 100);
}
/* dBm on the graph: -130 at the floor, -40 at the top */
static int sc_y(int dbm) {
    int v = (dbm + 130) * SC_H / 90;
    return v < 0 ? 0 : v > SC_H ? SC_H : v;
}
static void scope_page(const tvp_t *p) {
    char title[48], sub[96], a[24], b[24];
    const typeof(p->sc) *s = &p->sc;
    khz(s->step10, a, sizeof a);
    if (!s->known) strcpy(sub, s->unsupported ? "Not in this radio's Ferrite" : "Asking the radio...");
    else if (s->running) snprintf(sub, sizeof sub, "%s%d x %s", s->listening ? "Listening, " : s->yours ? "On: " : "Radio's: ",
                                  s->bars, a);
    else snprintf(sub, sizeof sub, "Off: %d x %s", s->bars, a);
    strcpy(title, "Band scope");
    page_head(p, title, sub, AX + TV_AREA_W - 150);
    bool can = s->known && !s->unsupported;
    pbtn(AX + TV_AREA_W - 150, AY, 150, 52, TVP_H_SC_GO, s->running && s->yours ? "Stop" : "Start", s->running && s->yours,
         !can || (s->running && !s->yours), FONT_TB);
    uint16_t bg = gnd(C_BG), line = ink(C_LINE);
    int gy = SC_Y, x0 = AX, gw = SC_W;
    /* the grid: -120, -100, -80, -60 dBm */
    for (int d = -120; d <= -60; d += 20) {
        int yy = gy + SC_H - sc_y(d);
        for (int x = x0; x < x0 + gw; x += 8) display_fill(x, yy, 4, 1, line);
    }
    int n = s->nlevels, peak = -1;
    if (s->running && n > 0 && s->levels) {
        for (int i = 0; i < n; i++) {
            int xa = x0 + i * gw / n, xb = x0 + (i + 1) * gw / n;
            int w = xb - xa > 2 ? xb - xa - 1 : xb - xa;
            if (!s->levels[i]) { display_fill(xa, gy + SC_H - 2, w, 2, ink(C_DIM)); continue; }
            int h = sc_y(s->levels[i] - 160);
            if (h > 0) display_fill(xa, gy + SC_H - h, w, h, ink(C_BLUE));
            if (peak < 0 || s->levels[i] > s->levels[peak]) peak = i;
        }
        if (peak >= 0) { /* the strongest, green */
            int xa = x0 + peak * gw / n, xb = x0 + (peak + 1) * gw / n, h = sc_y(s->levels[peak] - 160);
            display_fill(xa, gy + SC_H - h, xb - xa > 2 ? xb - xa - 1 : xb - xa, h, ink(C_GREEN));
        }
    } else if (can) {
        text_mid(FONT_TB, x0, gy + SC_H / 2, s->running ? "Waiting for a sweep..." : "Start it to see the band",
                 ink(C_DIM), bg, gw);
    }
    for (int d = -120; d <= -60; d += 20) { /* the levels' labels, over the bars */
        char t[8];
        snprintf(t, sizeof t, "%d", d);
        text_right(FONT_T, AX + TV_AREA_W - 2, gy + SC_H - sc_y(d), t, ink(C_DIM), bg);
    }
    /* the centre, amber */
    for (int yy = gy; yy < gy + SC_H; yy += 6) display_fill(x0 + gw / 2, yy, 1, 3, ink(C_AMBER));
    /* the edges' frequencies and the centre's: bar i at centre + (i - bars / 2) x step */
    int y = gy + SC_H + 20;
    if (s->known && s->centre10) {
        uint32_t lo = s->centre10 - (uint32_t)(s->bars / 2) * s->step10, hi = s->centre10 + (uint32_t)(s->bars - 1 - s->bars / 2) * s->step10;
        mhz4(lo, a, sizeof a);
        text_mid(FONT_T, x0 + 2, y, a, ink(C_SUB), bg, 160);
        mhz4(hi, a, sizeof a);
        text_right(FONT_T, x0 + gw - 2, y, a, ink(C_SUB), bg);
        mhz4(s->centre10, a, sizeof a);
        int tw = display_text_width_f(FONT_TB, a);
        text_mid(FONT_TB, x0 + (gw - tw) / 2, y, a, ink(C_TEXT), bg, 160);
    } else if (s->known) text_mid(FONT_T, x0, y, "Centred on the active slot", ink(C_SUB), bg, gw);
    display_fill(x0, gy + SC_H, gw, 1, line); /* over the labels' ground */
    y += 32;
    if (peak >= 0 && s->centre10) {
        int per = s->per > 0 ? s->per : 1;
        int32_t bar = peak * per + (per - 1) / 2 - s->bars / 2;
        mhz4((uint32_t)((int32_t)s->centre10 + bar * (int32_t)s->step10), b, sizeof b);
        snprintf(sub, sizeof sub, "Strongest %d dBm at %s MHz", s->levels[peak] - 160, b);
        text_mid(FONT_T, x0, y, sub, ink(C_GREEN), bg, gw);
    } else if (s->listening) {
        mhz4(s->listen10, b, sizeof b);
        snprintf(sub, sizeof sub, "Listening on %s MHz (%s)", b, s->open ? "open" : "closed");
        text_mid(FONT_T, x0, y, sub, ink(C_SUB), bg, gw);
    }
    /* centre, step, bars */
    y += 22;
    int h = 52;
    bool mine = can && !(s->running && !s->yours);
    pbtn(x0, y, 56, h, TVP_H_SC_LEFT, "<<", false, !mine || !s->centre10, FONT_TB);
    pbtn(x0 + 62, y, 56, h, TVP_H_SC_RIGHT, ">>", false, !mine || !s->centre10, FONT_TB);
    int si = -1, bi = -1;
    for (int i = 0; i < 8; i++) if (TVP_SCOPE_STEPS[i] == s->step10) si = i;
    for (int i = 0; i < 4; i++) if (TVP_SCOPE_BARS[i] == s->bars) bi = i;
    int sx = x0 + 128; /* label, a gap, <, value, > */
    text_mid(FONT_T, sx, y + h / 2, "Step", ink(C_SUB), bg, 70);
    pbtn(sx + 72, y, 44, h, TVP_H_SC_STEP_DN, "<", false, !mine || si <= 0, FONT_TB);
    khz(s->step10, a, sizeof a);
    val_box(sx + 118, y, 104, h, s->known ? a : "-", ink(C_TEXT));
    pbtn(sx + 224, y, 44, h, TVP_H_SC_STEP_UP, ">", false, !mine || si < 0 || si >= 7, FONT_TB);
    int bx = x0 + 410;
    text_mid(FONT_T, bx, y + h / 2, "Bars", ink(C_SUB), bg, 70);
    pbtn(bx + 72, y, 44, h, TVP_H_SC_BARS_DN, "<", false, !mine || bi <= 0, FONT_TB);
    snprintf(a, sizeof a, "%d", s->bars);
    val_box(bx + 118, y, 60, h, s->known ? a : "-", ink(C_TEXT));
    pbtn(bx + 180, y, 44, h, TVP_H_SC_BARS_UP, ">", false, !mine || bi < 0 || bi >= 3, FONT_TB);
    if (mine && s->running && s->centre10) hit_add(x0, gy, gw, SC_H, TVP_H_SC_GRAPH);
}

void tvp_draw(const tvp_t *p, int theme) {
    T = theme;
    s_nhits = 0;
    s_pdown = p->down;
    display_offscreen_begin();
    display_fill(AX, AY, TV_AREA_W, TV_AREA_H, gnd(C_BG));
    if (p->page == TVP_MENU) menu_page(p);
    else if (p->page == TVP_VFO) vfo_page(p);
    else if (p->page == TVP_SETTINGS) settings_page(p);
    else if (p->page == TVP_XB) xb_page(p);
    else if (p->page == TVP_CHOICES) choices_page(p);
    else if (p->page == TVP_SCOPE) scope_page(p);
    page_msg(p);
    display_offscreen_end(AX, AY, TV_AREA_W, TV_AREA_H);
}

/* the header's Radio menu button: three sliders (open: drawn lit) */
void tv_draw_rmenu_icon(int theme, bool down, bool open) {
    T = theme;
    int x = TV_RMENU_X, y = TV_NIGHT_Y, s = TV_NIGHT_S;
    uint16_t c = down || open ? (N ? NIGHT_INK : gnd(C_FOCUS)) : gnd(C_SURFACE);
    uint16_t fg = (down || open) && N ? 0 : ink(open ? C_BLUE : C_SUB);
    display_fill(x, y, s, s, gnd(C_BG));
    display_round_rect(x, y, s, s, 12, c);
    if (!N && !down && !open) frame(x, y, s, s, 12, 1, ink(C_LINE));
    static const signed char KNOB[3] = {24, 10, 30};
    for (int i = 0; i < 3; i++) {
        int ly = y + 17 + i * 13;
        display_fill(x + 13, ly, s - 26, 3, fg);
        display_round_rect(x + 13 + KNOB[i] - 5, ly - 4, 11, 11, 5, fg);
    }
}

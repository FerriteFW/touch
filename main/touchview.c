/* The Touch view's drawing: see touchview.h. The look is the radio's own (Ferrite's UI rules: one radio, one look):
 * its theme tokens (ferrite-ui gfx.rs), its fonts, home's cards as the radio draws them (the active slot large with
 * its letter filled, the others compact, outlined letters, chips for mode / tone / shift / power, the 20-segment
 * S-meter), frequency entry as the radio's Entry screen, and keycaps in the hint bar. Night is the radio's night
 * red: red or black only; filled highlights solid red with black text; dim fills drawn as red outlines. */
#include "touchview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
static int text_at_ink(int f, int x, int y, const char *s, uint16_t fg, uint16_t bg, int max_w) {
    return display_text_f(f, x, y - ink_top(f), s, fg, bg, max_w);
}
/* text whose ink is centred on cy */
static int text_mid(int f, int x, int cy, const char *s, uint16_t fg, uint16_t bg, int max_w) {
    int t, b;
    display_font_ink(f, &t, &b);
    return display_text_f(f, x, cy - (t + b + 1) / 2, s, fg, bg, max_w);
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
                  : sl->flags & HC_SCANNING ? "scanning" : sl->flags & HC_MUTED ? "muted" : "idle";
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

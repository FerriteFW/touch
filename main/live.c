/* The radio drawn natively from its Live View (LINK-47): the readback's lines, decoded by rust/head-core
 * (Ferrite's liveview), laid out for the 7" panel in the mirror's place. Home: the active slot's card large (the
 * frequency in 112 pt), the other two smaller; lists: their rows, large; toasts and popups over them; the hint bar
 * under. Any other screen: the mirror (live_can_show false).
 *
 * Pure drawing (draw.c) and head-core only, so tools/host can render it on the PC from Ferrite's golden lines. */
#include "live.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "head_core.h"

#define BG RGB565(0x0B, 0x0D, 0x10)
#define CARD RGB565(0x14, 0x18, 0x1D)
#define CARD_ON RGB565(0x17, 0x22, 0x30)
#define EDGE RGB565(0x2C, 0x33, 0x3D)
#define TEXT RGB565(0xF0, 0xF3, 0xF6)
#define SUB RGB565(0x9A, 0xA3, 0xAE)
#define DIM RGB565(0x5C, 0x66, 0x70)
#define BLUE RGB565(0x4D, 0xA3, 0xFF)
#define BLUE_HI RGB565(0x9F, 0xD0, 0xFF)
#define GOOD RGB565(0x4C, 0xC3, 0x8A)
#define WARN RGB565(0xE8, 0xB4, 0x4C)
#define BAD RGB565(0xE5, 0x53, 0x4B)
#define SEG_OFF RGB565(0x23, 0x2A, 0x33)
#define SEL RGB565(0x1F, 0x4B, 0x7A)

static int RX, RY, RW, RH;

void live_area(int x, int y, int w, int h) { RX = x; RY = y; RW = w; RH = h; }

/* ---- reading the lines ---- */
static int val(int line, const char *key, char *out, int cap) {
    int n = hc_lv_value(line, key, out, cap);
    if (n < 0) out[0] = 0;
    return n;
}

static int ival(int line, const char *key, int dflt) {
    char b[16];
    return val(line, key, b, sizeof b) > 0 ? atoi(b) : dflt;
}

static bool has_word(int line, const char *w) {
    char b[24];
    for (int t = 1; hc_lv_token(line, t, b, sizeof b) >= 0; t++)
        if (!strcmp(b, w)) return true;
    return false;
}

bool live_can_show(void) { return hc_lv_find("card", 0) >= 0 || hc_lv_find("row", 0) >= 0; }

/* ---- pieces ---- */
static void text_s(int x, int y, const char *s, uint16_t c, uint16_t bg, int maxw) {
    display_text_f(FONT_T, x, y, s, c, bg, maxw);
}

static int right_s(int xr, int y, const char *s, uint16_t c, uint16_t bg) {
    int w = display_text_width_f(FONT_T, s);
    text_s(xr - w, y, s, c, bg, 0);
    return xr - w;
}

static void meter(int x, int y, int w, int h, int level, uint16_t on) {
    const int n = 20, gap = 3;
    int sw = (w - gap * (n - 1)) / n;
    for (int i = 0; i < n; i++) {
        uint16_t c = i < level ? (i >= 17 && on != DIM ? WARN : on) : SEG_OFF;
        display_fill(x + i * (sw + gap), y, sw, h, c);
    }
}

static uint16_t state_colour(const char *st) {
    if (!strcmp(st, "rx") || !strcmp(st, "open") || !strcmp(st, "busy")) return GOOD;
    if (!strcmp(st, "tx")) return BAD;
    if (!strcmp(st, "off") || !strcmp(st, "muted")) return DIM;
    return SUB;
}

/* the top strip: the screen's name or the clock, the supply, the flags */
static void strip(int bar) {
    char b[40];
    int y = RY + 2;
    int sc = hc_lv_find("screen", 0);
    char name[40] = "", title[40] = "";
    if (sc >= 0) {
        hc_lv_token(sc, 2, name, sizeof name);
        val(sc, "title", title, sizeof title);
    }
    int x = RX + 10;
    if (bar >= 0 && val(bar, "clock", b, sizeof b) > 0) {
        text_s(x, y, b, TEXT, BG, 0);
        x += display_text_width_f(FONT_T, b) + 18;
    }
    if (name[0] && strcmp(name, "Home")) {
        text_s(x, y, title[0] ? title : name, SUB, BG, 330);
    }
    int xr = RX + RW - 10;
    if (bar >= 0) {
        int mv = ival(bar, "supply", -1);
        if (mv >= 0) {
            snprintf(b, sizeof b, "%d.%d V", mv / 1000, mv % 1000 / 100);
            int tier = ival(bar, "tier", 0);
            xr = right_s(xr, y, b, tier == 2 ? BAD : tier == 1 ? WARN : SUB, BG) - 18;
        }
        static const struct { const char *key, *label; } F[] = {{"lock", "LOCK"}, {"scan", "SCAN"}, {"watch", "WATCH"},
                                                               {"inbox", "MSG"}};
        for (size_t i = 0; i < sizeof F / sizeof F[0]; i++)
            if (ival(bar, F[i].key, 0)) xr = right_s(xr, y, F[i].label, BLUE_HI, BG) - 14;
        if (val(bar, "gps", b, sizeof b) > 0 && !strcmp(b, "fix")) right_s(xr, y, "GPS", GOOD, BG);
    }
}

/* the hint bar: KEY label pairs */
static void hints(int y) {
    int h = hc_lv_find("hints", 0);
    if (h < 0) return;
    char k[16], l[24];
    int x = RX + 10;
    for (int t = 1; hc_lv_token(h, t, k, sizeof k) >= 0 && hc_lv_token(h, t + 1, l, sizeof l) >= 0; t += 2) {
        int w = display_text_width_f(FONT_T, k) + 10 + display_text_width_f(FONT_T, l);
        if (x + w > RX + RW - 10) break;
        x = display_text_f(FONT_T, x, y, k, BLUE_HI, BG, 0) + 10;
        x = display_text_f(FONT_T, x, y, l, SUB, BG, 0) + 24;
    }
}

/* ---- home's cards ---- */
typedef struct {
    int line;
    char letter[4], head[40], state[16], freq[16], name[24], mode[8], tone[12], shift[12], power[12], s[8];
    int meter, active;
} card_t;

static void read_card(int i, card_t *c) {
    c->line = i;
    hc_lv_token(i, 1, c->letter, sizeof c->letter);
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

static void badge(int x, int y, int sz, const char *letter, bool on) {
    display_round_rect(x, y, sz, sz, 10, on ? BLUE : EDGE);
    int w = display_text_width_f(FONT_T, letter);
    display_text_f(FONT_T, x + (sz - w) / 2, y + (sz - display_font_h(FONT_T)) / 2, letter, on ? BG : TEXT,
                   on ? BLUE : EDGE, 0);
}

/* the mode, tone, shift and power chips, right-aligned ending at xr; returns where they start */
static int chips_r(int xr, int y, const card_t *c, uint16_t bg, int minx) {
    const char *v[] = {c->power, c->shift, c->tone, c->mode};
    for (int i = 0; i < 4; i++) {
        if (!v[i][0]) continue;
        int w = display_text_width_f(FONT_T, v[i]) + 20;
        if (xr - w < minx) break;
        xr -= w;
        display_round_rect(xr, y, w, 40, 8, EDGE);
        display_round_rect(xr + 1, y + 1, w - 2, 38, 7, bg);
        text_s(xr + 10, y + 1, v[i], SUB, bg, 0);
        xr -= 10;
    }
    return xr;
}

static void big_card(int x, int y, int w, int h, const card_t *c) {
    display_round_rect(x, y, w, h, 16, BLUE);
    display_round_rect(x + 2, y + 2, w - 4, h - 4, 14, CARD_ON);
    /* the frequency first: its 112 pt box has room above the digits, which the header row sits in */
    int fx = x + 20, fy = y + (h - display_font_h(FONT_DL)) / 2 - 2;
    int ex = display_text_f(FONT_DL, fx, fy, c->freq, TEXT, CARD_ON, w - 120);
    text_s(ex + 10, fy + display_font_h(FONT_DL) - 62, "MHz", SUB, CARD_ON, 0);
    /* header: the slot, its name (or what it is), then the chips and its state on the right */
    badge(x + 14, y + 12, 44, c->letter, true);
    int sx = right_s(x + w - 18, y + 15, c->state, state_colour(c->state), CARD_ON);
    int cx = chips_r(sx - 16, y + 12, c, CARD_ON, x + 300);
    const char *title = c->name[0] ? c->name : c->head;
    text_s(x + 70, y + 15, title, c->name[0] ? TEXT : SUB, CARD_ON, cx - x - 80);
    meter(x + 20, y + h - 34, w - 140, 18, c->meter, GOOD);
    right_s(x + w - 18, y + h - 44, c->s, SUB, CARD_ON);
}

static void small_card(int x, int y, int w, int h, const card_t *c) {
    display_round_rect(x, y, w, h, 12, EDGE);
    display_round_rect(x + 1, y + 1, w - 2, h - 2, 11, CARD);
    badge(x + 10, y + (h - 40) / 2, 40, c->letter, false);
    int fy = y + (h - display_font_h(FONT_N)) / 2;
    int ex = display_text_f(FONT_N, x + 64, fy, c->freq, c->state[0] && !strcmp(c->state, "off") ? DIM : TEXT,
                            CARD, 260);
    int tx = ex + 18;
    text_s(tx, y + 4, c->name[0] ? c->name : c->head, SUB, CARD, x + w - 110 - tx);
    text_s(tx, y + h - 40, c->mode, DIM, CARD, 0);
    right_s(x + w - 12, y + 4, c->state, state_colour(c->state), CARD);
    meter(x + w - 132, y + h - 24, 120, 12, c->meter, strcmp(c->state, "off") ? GOOD : DIM);
}

static void home(int top, int bottom) {
    card_t cards[3];
    int n = 0;
    for (int i = hc_lv_find("card", 0); i >= 0 && n < 3; i = hc_lv_find("card", i + 1)) read_card(i, &cards[n++]);
    if (!n) return;
    int act = 0;
    for (int i = 0; i < n; i++)
        if (cards[i].active) act = i;
    int gap = 8, small_h = 76;
    int big_h = bottom - top - (n - 1) * (small_h + gap);
    big_card(RX + 6, top, RW - 12, big_h, &cards[act]);
    int y = top + big_h + gap;
    for (int i = 0; i < n; i++) {
        if (i == act) continue;
        small_card(RX + 6, y, RW - 12, small_h, &cards[i]);
        y += small_h + gap;
    }
}

/* ---- lists ---- */
static void list(int top, int bottom) {
    int rows[48], n = 0, sel = 0;
    for (int i = hc_lv_find("row", 0); i >= 0 && n < 48; i = hc_lv_find("row", i + 1)) {
        if (has_word(i, "sel")) sel = n;
        rows[n++] = i;
    }
    const int rh = 50;
    int fit = (bottom - top) / rh;
    int first = sel - fit / 2;
    if (first > n - fit) first = n - fit;
    if (first < 0) first = 0;
    for (int k = 0; k < fit && first + k < n; k++) {
        int i = rows[first + k], y = top + k * rh;
        bool s = first + k == sel, grey = has_word(i, "grey");
        uint16_t bg = s ? SEL : BG;
        if (s) {
            display_round_rect(RX + 6, y, RW - 12, rh - 4, 10, BLUE);
            display_round_rect(RX + 8, y + 2, RW - 16, rh - 8, 9, bg);
        }
        char num[8], name[48], value[40];
        hc_lv_token(i, 1, num, sizeof num);
        hc_lv_token(i, 2, name, sizeof name);
        hc_lv_token(i, 3, value, sizeof value);
        int ty = y + (rh - 4 - display_font_h(FONT_T)) / 2;
        int x = RX + 18;
        if (strcmp(num, "0")) { /* the numbers in their own column, right-aligned */
            int nw = display_text_width_f(FONT_T, num);
            display_text_f(FONT_T, x + 36 - nw, ty, num, DIM, bg, 0);
            x += 52;
        }
        int vx = value[0] ? RX + RW - 18 - display_text_width_f(FONT_T, value) : RX + RW - 18;
        display_text_f(FONT_T, x, ty, name, grey ? DIM : TEXT, bg, vx - x - 16);
        if (value[0]) display_text_f(FONT_T, vx, ty, value, s ? BLUE_HI : SUB, bg, 0);
    }
    if (n > fit) { /* where the window is */
        int bh = (bottom - top) * fit / n, by = top + (bottom - top - bh) * first / (n - fit > 0 ? n - fit : 1);
        display_fill(RX + RW - 4, top, 3, bottom - top, SEG_OFF);
        display_fill(RX + RW - 4, by, 3, bh, SUB);
    }
}

/* toasts and popups, over everything */
static void overlay(void) {
    int i = hc_lv_find("popup", 0);
    if (i < 0) i = hc_lv_find("toast", 0);
    if (i < 0) return;
    char head[48], body[96];
    hc_lv_token(i, 1, head, sizeof head);
    hc_lv_token(i, 2, body, sizeof body);
    int w = RW - 80, h = 150, x = RX + 40, y = RY + (RH - h) / 2;
    display_round_rect(x, y, w, h, 16, BLUE);
    display_round_rect(x + 2, y + 2, w - 4, h - 4, 14, CARD_ON);
    display_text_f(FONT_N, x + 24, y + 16, head, TEXT, CARD_ON, w - 48);
    text_s(x + 24, y + 86, body, SUB, CARD_ON, w - 48);
}

void live_draw(void) {
    display_offscreen_begin();
    display_fill(RX, RY, RW, RH, BG);
    int bar = hc_lv_find("bar", 0);
    strip(bar);
    int top = RY + 46, bottom = RY + RH - 46;
    if (hc_lv_find("card", 0) >= 0) home(top, bottom);
    else list(top, bottom);
    hints(RY + RH - 40);
    overlay();
    display_offscreen_end(RX, RY, RW, RH);
}

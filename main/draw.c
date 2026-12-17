/* Drawing into the frame buffer (g_fb, 1024x600 RGB565, turned 180 where board.h says so: coordinates here are as the user sees the
 * screen): fills, blits, rounded rectangles and text. No hardware: display.c points g_fb at the panel's buffer (or
 * its back buffer) and gives draw_sync; tools/host builds the same file on the PC to render pages to PNG. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "display.h"

uint16_t *g_fb;
void draw_sync(int y0, int y1); /* frame-buffer rows y0..y1 changed (display.c: cache write-back) */
/* rows top..bottom as the user sees them changed */
static void sync_user(int top, int bottom) {
    int a = FB_Y(top), b = FB_Y(bottom);
    draw_sync(a < b ? a : b, a < b ? b : a);
}

void display_fill(int x, int y, int w, int h, uint16_t c) {
    if (!g_fb) return;
    for (int r = 0; r < h; r++) {
        uint16_t *row = g_fb + FB_Y(y + r) * DISP_W;
        for (int k = 0; k < w; k++) row[FB_X(x + k)] = c;
    }
    if (h > 0) sync_user(y, y + h - 1);
}

/* images (the logo, icons) in the Touch view's theme. Night: red by their brightness, the near-black of their boxes to
 * black. Day: those boxes white and the greys turned over (light grey strokes go dark); colours kept. Ground: the boxes
 * in that colour (cyberpunk). */
static int s_tint;
static uint16_t s_tint_ground;
void display_tint(int mode, uint16_t ground) { s_tint = mode; s_tint_ground = ground; }
static uint16_t tint(uint16_t c) {
    int r = (c >> 11) << 3, g = (c >> 5 & 0x3F) << 2, b = (c & 0x1F) << 3;
    int l = (r * 2 + g * 5 + b) / 8;
    if (s_tint == TINT_NIGHT) {
        if (l < 28) return 0;
        return RGB565(l * 9 / 10, l / 5, l / 7);
    }
    if (l < 28) return s_tint_ground;
    if (s_tint == TINT_DAY) {
        int hi = r > g ? (r > b ? r : b) : (g > b ? g : b), lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
        if (hi - lo < 24) { int v = 255 - l; return RGB565(v, v, v); }
    }
    return c;
}

void display_blit_scaled(const uint16_t *src, int w, int sx, int sy, int sw, int sh, int dx, int dy, int scale) {
    if (!g_fb) return;
    for (int r = 0; r < sh; r++) {
        const uint16_t *in = src + (sy + r) * w + sx;
        for (int s = 0; s < scale; s++) {
            int y = dy + (sy + r) * scale + s;
            uint16_t *row = g_fb + FB_Y(y) * DISP_W;
            int x = FB_X(dx + sx * scale), step = BOARD_ROTATE_180 ? -1 : 1;
            for (int k = 0; k < sw; k++) {
                uint16_t c = s_tint ? tint(in[k]) : in[k];
                for (int t = 0; t < scale; t++, x += step) row[x] = c;
            }
        }
    }
    int top = dy + sy * scale, bottom = dy + (sy + sh) * scale - 1;
    if (bottom >= top) sync_user(top, bottom);
}

/* ---- text (main/font.bin: Barlow, FONT_H rows, chars FONT_FIRST..FONT_LAST) and icons ---- */
extern const uint8_t font_start[] asm("_binary_font_bin_start");
extern const uint8_t font_mid_start[] asm("_binary_font_mid_bin_start");
extern const uint8_t font_big_start[] asm("_binary_font_big_bin_start");
extern const uint8_t font_t_start[] asm("_binary_font_t_bin_start");
extern const uint8_t font_tb_start[] asm("_binary_font_tb_bin_start");
extern const uint8_t font_n_start[] asm("_binary_font_n_bin_start");
extern const uint8_t font_dm_start[] asm("_binary_font_dm_bin_start");
extern const uint8_t font_dl_start[] asm("_binary_font_dl_bin_start");

/* main/font*.bin (tools/mklayout.py): u8 height, u8 first, u8 last, then per char: u8 width, width*height alpha */
typedef struct { const uint8_t *data; int h, first, last; const uint8_t **glyph; } font_t;
#define N_FONTS 8
static const uint8_t *s_glyphs[N_FONTS][96];
static font_t s_fonts[N_FONTS] = {{font_start}, {font_mid_start}, {font_big_start}, {font_t_start}, {font_tb_start},
                                  {font_n_start}, {font_dm_start}, {font_dl_start}};

static font_t *font(int f) {
    font_t *ft = &s_fonts[f < 0 || f >= N_FONTS ? 0 : f];
    ft->glyph = s_glyphs[ft - s_fonts];
    if (!ft->h) {
        ft->h = ft->data[0];
        ft->first = ft->data[1];
        ft->last = ft->data[2];
        const uint8_t *p = ft->data + 3;
        for (int i = 0; i <= ft->last - ft->first; i++) {
            ft->glyph[i] = p;
            p += 1 + p[0] * ft->h;
        }
    }
    return ft;
}

static const uint8_t *glyph(font_t *ft, int c) {
    if (c < ft->first || c > ft->last) c = c >= '0' && c <= '9' ? c : ft->first; /* outside: a space */
    return ft->glyph[c - ft->first];
}

int display_font_h(int f) { return font(f)->h; }

/* the rows a '0' has ink in, from the glyph box's top: where digits sit, for lining up sizes on one baseline */
void display_font_ink(int f, int *top, int *bottom) {
    font_t *ft = font(f);
    const uint8_t *g = glyph(ft, '0');
    int w = g[0], t = -1, b = -1;
    for (int r = 0; r < ft->h; r++)
        for (int k = 0; k < w; k++)
            if (g[1 + r * w + k] > 96) { if (t < 0) t = r; b = r; break; }
    *top = t < 0 ? 0 : t;
    *bottom = b < 0 ? ft->h - 1 : b;
}

/* U+00B7, the middle dot of the radio's heads: its own glyph (127) in fonts that have one, else '.' */
static int middle_dot(font_t *ft) { return ft->last >= 127 ? 127 : '.'; }

static inline uint16_t blend(uint16_t fg, uint16_t bg, int a) {
    int r = ((fg >> 11) * a + (bg >> 11) * (255 - a)) / 255;
    int g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (255 - a)) / 255;
    int b = ((fg & 31) * a + (bg & 31) * (255 - a)) / 255;
    return r << 11 | g << 5 | b;
}

int display_text_width_f(int f, const char *s) {
    font_t *ft = font(f);
    int w = 0;
    for (; *s; s++) {
        int ch = (unsigned char)*s;
        if (ch == 0xC2 && (unsigned char)s[1] == 0xB7) { ch = middle_dot(ft); s++; }
        else if (ch >= 0x80) { while (((unsigned char)s[1] & 0xC0) == 0x80) s++; ch = '?'; }
        w += glyph(ft, ch)[0];
    }
    return w;
}

int display_text_width(const char *s, int scale) { return display_text_width_f(0, s) * scale; }

static int text_f(font_t *ft, int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale, int max_w) {
    if (!g_fb) return x;
    int x0 = x, H = ft->h;
    for (; *s; s++) {
        int ch = (unsigned char)*s;
        if (ch == 0xC2 && (unsigned char)s[1] == 0xB7) { ch = middle_dot(ft); s++; } /* U+00B7 middle dot (the radio's heads) */
        else if (ch >= 0x80) { /* other UTF-8: one '?' per character */
            while ((unsigned char)s[1] >= 0x80 && ((unsigned char)s[1] & 0xC0) == 0x80) s++;
            ch = '?';
        }
        const uint8_t *g = glyph(ft, ch);
        int w = g[0];
        if (max_w > 0 && x + w * scale - x0 > max_w) break;
        for (int r = 0; r < H * scale; r++) {
            int yy = y + r;
            if (yy < 0 || yy >= DISP_H) continue;
            uint16_t *row = g_fb + FB_Y(yy) * DISP_W;
            const uint8_t *a = g + 1 + (r / scale) * w;
            for (int k = 0; k < w * scale; k++) {
                int xx = x + k;
                if (xx < 0 || xx >= DISP_W) continue;
                uint8_t al = a[k / scale];
                if (al) row[FB_X(xx)] = al == 255 ? fg : blend(fg, bg, al);
                else row[FB_X(xx)] = bg;
            }
        }
        x += w * scale;
    }
    if (y < DISP_H) {
        int y1 = y + H * scale - 1;
        if (y1 >= DISP_H) y1 = DISP_H - 1;
        if (y < 0) y = 0;
        sync_user(y, y1);
    }
    return x;
}

int display_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale, int max_w) {
    return text_f(font(0), x, y, s, fg, bg, scale, max_w);
}

int display_text_f(int f, int x, int y, const char *s, uint16_t fg, uint16_t bg, int max_w) {
    return text_f(font(f), x, y, s, fg, bg, 1, max_w);
}


void display_clear(uint16_t c) {
    if (!g_fb) return;
    for (size_t i = 0; i < DISP_W * DISP_H; i++) g_fb[i] = c;
    draw_sync(0, DISP_H - 1);
}

void display_round_rect(int x, int y, int w, int h, int r, uint16_t c) {
    if (!g_fb) return;
    for (int row = 0; row < h; row++) {
        int inset = 0;
        int d = row < r ? r - row : row >= h - r ? row - (h - r - 1) : 0;
        if (d) { /* the corner's circle: how far in this row starts */
            int dy = d, dx = 0;
            while (dx * dx + dy * dy <= r * r) dx++;
            inset = r - dx + 1;
            if (inset < 0) inset = 0;
        }
        int yy = y + row;
        if (yy < 0 || yy >= DISP_H) continue;
        uint16_t *line = g_fb + FB_Y(yy) * DISP_W;
        for (int k = x + inset; k < x + w - inset; k++)
            if (k >= 0 && k < DISP_W) line[FB_X(k)] = c;
    }
    int y0 = y < 0 ? 0 : y, y1 = y + h - 1 < DISP_H ? y + h - 1 : DISP_H - 1;
    if (y1 >= y0) sync_user(y0, y1);
}

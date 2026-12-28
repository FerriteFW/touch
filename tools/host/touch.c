/* Renders the Touch view (main/touchview.c) on the PC from readback lines:
 *   tools/host/render.sh --touch LINES.txt OUT.png [dark|day|night|cyber|-] [typed|-] [alert] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "head_core.h"
#include "touchview.h"
#include "buttons.h"
#include "drive.h"

extern const uint8_t icons_start[] asm("_binary_icons_bin_start");
extern const uint8_t logo_anim_start[] asm("_binary_logo_anim_bin_start");
static void icon(int which, int x, int y) {
    display_blit_scaled((const uint16_t *)(icons_start + which * ICON_W * ICON_H * 2), ICON_W, 0, 0, ICON_W, ICON_H, x, y, 1);
}
/* drive.c's view_icon(th, false, false): back to the radio's screen */
static void view_icon(int th) {
    int x = VIEW_ICON_X, y = 16;
    bool night = th == TV_NIGHT;
    uint16_t c = night ? 0 : th == TV_DARK ? RGB565(0x1E, 0x24, 0x2C) : tv_colour(th, TV_C_SURFACE);
    uint16_t fg = night ? 0xF800 : tv_colour(th, TV_C_SUB);
    display_round_rect(x, y, 60, 60, 12, c);
    display_round_rect(x + 10, y + 14, 40, 32, 5, fg);
    display_fill(x + 14, y + 18, 32, 24, c);
    display_fill(x + 18, y + 23, 18, 4, fg);
    display_fill(x + 18, y + 32, 24, 4, fg);
}

extern uint16_t *g_fb;
void draw_sync(int y0, int y1) {}
void display_offscreen_begin(void) {}
void display_offscreen_end(int x, int y, int w, int h) {}

int main(int argc, char **argv) {
    static uint16_t fb[DISP_W * DISP_H];
    g_fb = fb;
    int th = TV_DARK;
    if (argc > 3 && !strcmp(argv[3], "night")) th = TV_NIGHT;
    if (argc > 3 && !strcmp(argv[3], "day")) th = TV_DAY;
    if (argc > 3 && !strcmp(argv[3], "cyber")) th = TV_CYBER;
    for (int i = 0; i < DISP_W * DISP_H; i++) fb[i] = tv_bg(th);
    FILE *f = fopen(argv[1], "r");
    char line[512];
    size_t n = 0;
    while (fgets(line, sizeof line, f)) {
        size_t k = strlen(line);
        while (k && (line[k - 1] == '\n' || line[k - 1] == '\r')) line[--k] = 0;
        char *p = line;
        while (*p == ' ' || *p == '|') p++;
        if (!*p || *p == '>') continue;
        hc_lv_test_set(n++, (const uint8_t *)p, strlen(p));
    }
    tv_in_t in = {.theme = th, .vol = 60, .audio_on = true, .key_down = -1, .card_down = -1};
    /* a state record, as the RM-08 gives (no readback lines there) */
    in.have_state = true;
    in.st = (hc_state_t){.active = 0, .flags = HC_TX | HC_DRY, .battery_mv = 13800, .gps = 1, .sats = 7,
                         .slots = {{.flags = HC_OPEN, .mode = 1, .power = 2, .hz = 146520000, .dbm = -85, .has_signal = 1},
                                   {.flags = HC_ON_CHANNEL, .mode = 0, .hz = 443475000, .channel = 12, .zone = 0, .name = "Club rptr"},
                                   {.flags = HC_SCANNING, .mode = 2, .hz = 118950000}}};
    if (argc > 4 && argv[4][0] && strcmp(argv[4], "-")) { in.entry = true; strlcpy(in.typed, argv[4], sizeof in.typed); }
    in.status_in_header = true; /* the Touch view, as the panel draws it */
    if (argc > 5) strlcpy(in.alert, argv[5], sizeof in.alert);
    int kind = tv_kind(n > 0, true);
    printf("lines %zu, kind %d\n", n, kind);
    if (kind == TV_HOME) tv_draw_area(&in, kind);
    tv_draw_keys(&in);
    tv_draw_theme_icon(th == TV_NIGHT ? TV_MODE_NIGHT : th == TV_DAY ? TV_MODE_DAY : TV_MODE_RADIO, th, false);
    tv_draw_rmenu_icon(th, false, false);
    /* the header as ui.c draws it: the logo, FERRITE, Radio view, Wi-Fi (full), the gear; images tinted as ui.c's go() */
    display_tint(th == TV_NIGHT ? TINT_NIGHT : th == TV_DAY ? TINT_DAY : th == TV_CYBER ? TINT_GROUND : TINT_OFF, tv_bg(th));
    display_blit_scaled((const uint16_t *)logo_anim_start, LOGO_SIZE, 0, 0, LOGO_SIZE, LOGO_SIZE, LOGO_X, LOGO_Y, 1);
    display_text_f(FONT_MID, LOGO_X + LOGO_SIZE + 14, LOGO_Y - 2, "FERRITE", tv_colour(th, TV_C_TEXT), tv_bg(th), 0);
    view_icon(th);
    icon(8, NET_X, NET_Y);
    icon(0, ICON_X, ICON_Y);
    display_fill(0, TV_HEADER_LINE_Y, DISP_W, 1, tv_colour(th, TV_C_LINE));
    FILE *o = fopen(argv[2], "wb");
    fprintf(o, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int y = 0; y < DISP_H; y++)
        for (int x = 0; x < DISP_W; x++) {
            uint16_t c = fb[FB_Y(y) * DISP_W + FB_X(x)];
            unsigned char px[3] = {(c >> 11) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31};
            fwrite(px, 1, 3, o);
        }
    fclose(o);
    return 0;
}

/* Renders the panel's pages (touchview.c's tvp_*) on the PC:
 *   tools/host/render.sh --pages menu|vfo|vfo2|settings|xb|xbhold OUT.png [dark|day|night|cyber] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "touchview.h"

extern uint16_t *g_fb;
void draw_sync(int y0, int y1) {}
void display_offscreen_begin(void) {}
void display_offscreen_end(int x, int y, int w, int h) {}

static char *slurp(const char *f) {
    FILE *h = fopen(f, "rb");
    if (!h) return NULL;
    static char b[16384];
    size_t n = fread(b, 1, sizeof b - 1, h);
    b[n] = 0;
    fclose(h);
    return b;
}

int main(int argc, char **argv) {
    static uint16_t fb[DISP_W * DISP_H];
    g_fb = fb;
    int th = TV_DARK;
    if (argc > 3 && !strcmp(argv[3], "night")) th = TV_NIGHT;
    if (argc > 3 && !strcmp(argv[3], "day")) th = TV_DAY;
    if (argc > 3 && !strcmp(argv[3], "cyber")) th = TV_CYBER;
    for (int i = 0; i < DISP_W * DISP_H; i++) fb[i] = tv_bg(th);
    tvp_t p = {0};
    const char *w = argv[1];
    if (!strcmp(w, "menu")) { p.page = TVP_MENU; strcpy(p.msg, "Tap a card on the Touch view to open its slot"); }
    if (!strncmp(w, "vfo", 3)) {
        p.page = TVP_VFO;
        p.slot = w[3] == '2' ? 1 : 0;
        tvp_parse_slot(&p, w[3] == '2' ? "B  ch 12 \"Club rptr\" 443.47500 mode=FM power=mid txtone=100.0 rxtone=off offset=+5.00000\n"
                                       : "A* vfo 146.52000 mode=NFM power=high tone=100.0 offset=-0.60000 sql=4 step=12.5kHz\n");
        strcpy(p.msg, w[3] == '2' ? "slot B: busy: the slot is transmitting" : "A* vfo 146.52000 mode=NFM power=high tone=100.0");
        p.msg_kind = w[3] == '2';
        p.down = w[3] == '2' ? 0 : TVP_H_POWER + 2;
    }
    if (!strcmp(w, "settings")) { p.page = TVP_SETTINGS; p.dump = slurp("tools/host/samples/dump.txt"); p.first = 9; strcpy(p.msg, "0 7 5 1 Key beep: On"); }
    if (!strcmp(w, "choices") || !strcmp(w, "typed")) {
        p.page = TVP_CHOICES;
        strcpy(p.cpath, w[0] == 'c' ? "0 7 1 1" : "0 4 2 4");
        strcpy(p.cname, w[0] == 'c' ? "Theme" : "Capcode");
        p.choices = w[0] == 'c' ? "0 7 1 1 Theme: Dark\n* Dark\n  Daylight\n  Night red\n  Cyberpunk\n  Colour\n"
                                : "0 4 2 4 Capcode: None\ntyped: a capcode up to 2097151, or None\n";
        strcpy(p.msg, "Tap a value to set it");
    }
    if (!strncmp(w, "scope", 5)) {
        p.page = TVP_SCOPE;
        static uint8_t lv[240];
        int n = w[5] == '2' ? 120 : 60;
        for (int i = 0; i < n; i++) lv[i] = 160 - 118 + (i * 7919 % 13);
        lv[n / 3] = 160 - 62; lv[n / 3 + 1] = 160 - 80; lv[n - 5] = 0;
        p.sc.known = true;
        p.sc.running = p.sc.yours = !!w[5];
        p.sc.centre10 = 14652000;
        p.sc.step10 = w[5] == '2' ? 1250 : 2500;
        p.sc.bars = n;
        p.sc.nlevels = w[5] ? n : 0;
        p.sc.per = 1;
        p.sc.levels = lv;
        strcpy(p.msg, w[5] ? "Running. Tap the graph to centre there" : "Starting it mutes the active slot until it stops");
    }
    if (!strncmp(w, "xb", 2)) {
        p.page = TVP_XB;
        tvp_parse_xb(&p, "Crossband: off (A 146.52000 <-> B 443.47500)\n");
        p.hold_pct = !strcmp(w, "xbhold") ? 60 : 0;
        if (!strcmp(w, "xbrun")) tvp_parse_xb(&p, "Crossband: running, A 146.52000 <-> B 443.47500, started by head\n");
    }
    tvp_draw(&p, th);
    for (int i = 0; i < 40; i++) printf("%s", "");
    FILE *o = fopen(argv[2], "wb");
    fprintf(o, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int y = 0; y < DISP_H; y++)
        for (int x = 0; x < DISP_W; x++) {
            uint16_t c = fb[FB_Y(y) * DISP_W + FB_X(x)];
            unsigned char px[3] = {(c >> 11) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31};
            fwrite(px, 1, 3, o);
        }
    fclose(o);
    /* the settings parse, printed */
    if (p.dump) {
        char a[16], b[48], c[48];
        bool note;
        for (int i = 0; tvp_setting(p.dump, i, a, sizeof a, b, sizeof b, c, sizeof c, &note); i++)
            printf("%2d [%s] %s = %s%s%s\n", i, a, b, c, note ? " (radio)" : "", tvp_setting_blocked(a) ? " (blocked)" : "");
    }
    if (p.page == TVP_VFO) printf("where=%s freq=%s mode=%d power=%d tx=%s rx=%s offset=%s split=%d tone_i=%d off_i=%d\n",
                                  p.where, p.freq, p.mode, p.power, p.tx, p.rx, p.offset, p.split, p.tone_i, p.off_i);
    return 0;
}

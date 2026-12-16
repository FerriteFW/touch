/* Renders the native radio view (main/live.c) on the PC from readback lines, to check its layout without the
 * radio:  tools/host/render.sh LINES.txt OUT.png */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "head_core.h"
#include "live.h"

extern uint16_t *g_fb;
void draw_sync(int y0, int y1) {}
void display_offscreen_begin(void) {}
void display_offscreen_end(int x, int y, int w, int h) {}
void abort(void);

int main(int argc, char **argv) {
    static uint16_t fb[DISP_W * DISP_H];
    g_fb = fb;
    for (int i = 0; i < DISP_W * DISP_H; i++) fb[i] = RGB565(0x0B, 0x0D, 0x10);
    FILE *f = fopen(argv[1], "r");
    char line[512];
    size_t n = 0;
    while (fgets(line, sizeof line, f)) {
        size_t k = strlen(line);
        while (k && (line[k - 1] == '\n' || line[k - 1] == '\r')) line[--k] = 0;
        char *p = line;
        while (*p == ' ' || *p == '|') p++; /* the golden files' "  | " */
        if (!*p) continue;
        hc_lv_test_set(n++, (const uint8_t *)p, strlen(p));
    }
    live_area(360, 92, 640, 480);
    printf("lines %zu, can show %d\n", n, live_can_show());
    live_draw();
    FILE *o = fopen(argv[2], "wb");
    fprintf(o, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int y = 0; y < DISP_H; y++)
        for (int x = 0; x < DISP_W; x++) { /* the buffer is rotated 180 */
            uint16_t c = fb[(DISP_H - 1 - y) * DISP_W + (DISP_W - 1 - x)];
            unsigned char px[3] = {(c >> 11) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31};
            fwrite(px, 1, 3, o);
        }
    fclose(o);
    return 0;
}

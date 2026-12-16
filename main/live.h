#pragma once
#include <stdbool.h>
/* The radio drawn natively from its Live View (live.c): the area it owns (the mirror's), whether the current screen
 * is one it draws (home, lists), and the drawing (the display locked; Live View read under radio_live_lock). */
void live_area(int x, int y, int w, int h);
bool live_can_show(void);
void live_draw(void);

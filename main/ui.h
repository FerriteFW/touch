#pragma once
#include <stdbool.h>
/* The remote head's screen. Pages: the main one (splash, or the radio's screen and the face buttons), settings and
 * info (the gear, top right), and the relay page while Ferrite Console has the radio (an update's progress). */
void ui_start(void);
void ui_show_layout(void);  /* the radio session started: draw the main page again */
void ui_main_changed(void); /* the main page's content changed (radio came or went): drawn again */
bool ui_main_page(void);    /* the main page is on screen (the radio may draw its mirror) */
void ui_activity(void);
void ui_request_page(int drive); /* 1: the driving page, 0: the full head (web /page); remembered */
int ui_page_name(void);
void ui_request_night(bool on);   /* night mode (web /night, MQTT): remembered */           /* 0 head, 1 drive, 2 settings, 3 relay */     /* data came from the radio: animate the logo */

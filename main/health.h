#pragma once
#include <stddef.h>
/* What's wrong right now, from the counters the Status tab shows: checked once a second (the UI task calls
 * health_tick), most important first. Shown on the main page's top bar and in /status. */
void health_tick(void);
const char *health_alert(void);        /* the most important one, "" when all is well */
void health_json(char *out, size_t n); /* "alerts":["...",...] */

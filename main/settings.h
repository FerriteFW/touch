#pragma once
/* The settings and info page: About, Connect (QR code), Settings (Wi-Fi, Ethernet, addresses, brightness).
 * Called from the UI task with the display locked. */
void settings_open(void);
void settings_tick(void);          /* once a second: live values */
void settings_press(int x, int y); /* a new touch */
void settings_release(void);       /* the touch ended: act on the button it began on */

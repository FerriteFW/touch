#pragma once
#include <stdbool.h>
/* The GT911 (I2C SDA 7, SCL 8, RST 22, INT 21). Coordinates as the user sees the screen (the panel is upside down). */
void touch_start(void);
bool touch_read(int *x, int *y); /* true while touched */
void *touch_i2c_bus(void); /* the shared I2C bus (the ES8311 is on it too) */

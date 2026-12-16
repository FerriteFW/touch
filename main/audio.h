#pragma once
#include <stddef.h>
#include <stdint.h>
/* The panel's speaker: ES8311 (I2C 0x18 on the touch bus) + I2S (MCLK 13, BCLK 12, LRCK 10, DOUT 9), amplifier
 * enable GPIO53 (the ESP32-P4 Function-EV wiring Guition copied). Plays 16 kHz mono 16-bit PCM. */
void audio_start(void *i2c_bus);
void audio_push(const uint8_t *pcm, size_t n); /* from the USB callback: never blocks */
void audio_volume(int pct);
int audio_get_volume(void);
void audio_stats(char *out, size_t n);
void audio_tone(int hz, int ms); /* a test tone to the speaker, in place of the radio */
typedef struct { unsigned in_bytes, played, dropped, underruns, buffered, steer_drop, steer_dup; int peak; } audio_counters_t;
void audio_counters(audio_counters_t *c);

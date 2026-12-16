#pragma once
#include <stdbool.h>
/* Network CAT: hamlib's rigctld protocol on TCP 4532 (hamlib's "NET rigctl" model 2, as WSJT-X, fldigi, gpredict and
 * others use), mapped onto the radio's slots: VFOA/B/C = slots A/B/C; frequency, mode (FM, AM; narrow FM as FM with a
 * 12.5 kHz passband), the active VFO, the S-meter, and PTT (remote PTT: radio.c's rules, Dry TX only unless real RF is on). rigctl has no way to send the access code, so
 * CAT is its own setting (Settings, Remote on the panel): when on, anyone on the network can tune and key. */
void cat_start(void);
bool cat_enabled(void);
void cat_set_enabled(bool on); /* saved; applies within half a second */

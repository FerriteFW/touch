#!/bin/bash
# The panel's line-command allowlist (main/radio.c cmd_allowed), cut out and run on the PC against lines that must
# pass and lines that must not.
set -e
cd "$(dirname "$0")/../.."
d=${TMPDIR:-/tmp}/rm08head-cmdtest; mkdir -p "$d"
{ echo '#include <stdbool.h>'; echo '#include <stddef.h>'; echo '#include <stdlib.h>'; echo '#include <string.h>'; echo '#include <strings.h>'
  echo '#define CMD_LINE_MAX 96'
  sed -n '/^static bool cmd_word_in/,/^static bool link_check/p' main/radio.c | sed '$d'
  cat <<'C'
#include <stdio.h>
static const char *YES[] = {"slot", "slot A", "slot b", "slot A nfm", "slot A high", "slot B tone 100.0", "slot C tone off",
  "slot A txtone 88.5 rxtone off", "slot A rxtone D023N", "slot A offset -0.600", "slot A offset +5.000", "slot A offset off",
  "slot A split 147.000", "slot A vfo 146.520 nfm", "slot A active", "xb", "xb start", "xb stop", "dump", "get 0 7 1",
  "get 0 7 1 1", "set 0 7 5 1 On", "set 0 7 1 1 Dark", "set 0 1 2 5 s", "set 0 8 3 8", "set 0 8 1 120 s",
  "slot A sql 3", "slot B sql 0", "slot A step 12.5kHz", "slot C step 100Hz", "slot A vfo step 25kHz sql 9",
  "choices 0 7 1", "choices 0 7 1 1", "choices 0 9 4", "set 0 7 1 1 Night red", "set 0 1 1 A.B first", NULL};
static const char *NO[] = {"", "slot D", "slot A sql 10", "slot A sql", "slot A sql x", "slot A step", "slot A step 12.5",
  "slot A step 7kHz", "choices", "choices 0", "choices 1 7 1", "choices 0 7 1 1 2", "choices 0 7 x", "choices 0 7 1 ?",
  "slot A tone", "slot A tone 1000.00", "slot A offset", "slot A ; reboot",
  "slot A nfm reboot", "xb go", "xb start now", "dump all", "dumps", "reboot", "bootloader", "mem 0 4", "mem32 0", "pin 1234",
  "txtest", "load", "sat del 1", "ch 1 name x", "zone 1 x", "preset 1 x", "key 24", "knob 3", "home 3",
  "set 0 8 2 On", "set 0 8 2 1 5", "set 0 8 8 5 Off", "set 0 8 8 4 On", "set 0 9 3 1 On", "set 0 9 2 1 On", "set 0 9 4 X",
  "set 0 5 3 On", "set 0 5 6 1 Timed", "set 0 5 7 On", "set 1 7 1 Dark", "set 0 7 1", "set 0", "get", "get x",
  "set 0 7 1 Dark\nreboot", "slot A\tnfm", NULL};
int main(void) {
  int bad = 0;
  for (int i = 0; YES[i]; i++) if (!cmd_allowed(YES[i], strlen(YES[i]))) { printf("FAIL should pass: \"%s\"\n", YES[i]); bad++; }
  for (int i = 0; NO[i]; i++) if (cmd_allowed(NO[i], strlen(NO[i]))) { printf("FAIL should refuse: \"%s\"\n", NO[i]); bad++; }
  printf(bad ? "%d FAILED\n" : "all allowlist checks pass\n", bad);
  return bad != 0;
}
C
} > "$d/t.c"
gcc -Wall -o "$d/t" "$d/t.c" && "$d/t"

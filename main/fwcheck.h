#pragma once
/* Newer panel firmware on the web loader (fwcheck.c): read, never installed. */
#include <stdbool.h>

void fwcheck_start(void);       /* once the network is up */
const char *fwcheck_latest(void); /* the latest release's version, "" until read */
bool fwcheck_newer(void);       /* a release build older than it */

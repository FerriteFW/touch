#pragma once
#include <stddef.h>
#include <stdint.h>

/* Every log line goes to the UART as usual and into a RAM ring that survives a software reset or panic.
 * TCP port 2323 streams it live (`nc rm08head.local 2323`); /log and /log/prev serve it over HTTP. */
void netlog_init(void);
void netlog_start_server(void);
/* Copy the current boot's log (prev = 0) or the boot before (prev = 1). Returns bytes; *out is malloc'd. */
size_t netlog_snapshot(int prev, char **out);

#pragma once
/* The panel's access code (access.c): what the web page, Console's relay, MCP and tools/head.py send (X-Token, or
 * ?token= on a WebSocket) to press keys, transmit, change settings or install firmware. Made at random on a new
 * install and kept in NVS; shown on the panel (Settings, Connect), never sent anywhere by the panel. Reading pages
 * (status, the screen, logs) needs no code. */
#include <stdbool.h>
#include <stddef.h>

void access_init(void);          /* after nvs_flash_init */
const char *access_code(void);   /* "K7MQ-29XD" */
bool access_required(void);      /* off only when turned off on the panel itself */
void access_set_required(bool on);
bool access_ok(const char *given); /* the code given (NULL or "" none) lets this through */

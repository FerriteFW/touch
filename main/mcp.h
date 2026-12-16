#pragma once
#include "esp_http_server.h"
/* MCP (Model Context Protocol, Streamable HTTP, JSON answers) at POST /mcp: tools to read the radio's state and
 * screen, press keys, turn the knob and tune a slot. No transmit tool: PTT stays with people (web page, CAT). */
void mcp_register(httpd_handle_t s);

#pragma once
#include <stddef.h>
#include <stdint.h>
/* HTTP on port 80:
 *   GET  /            status page        GET  /info      JSON status
 *   GET  /log         this boot's log    GET  /log/prev  the boot before (survives a crash)
 *   GET  /coredump    raw core-dump partition (404 if none)   POST /coredump/erase
 *   POST /ota         raw app .bin body; checks it is an rm08head image, then reboots into it
 *   POST /reboot      POST /wifi?ssid=..&pass=..
 *   GET  /status      what the page polls      GET /buttons.json  the face keys
 *   POST /key?code=N&long=0|1   POST /knob?steps=N   (the panel's allowlisted keys)
 *   GET  /mirror.bmp  the radio's screen       POST /backlight?pct=N
 *   WS   /bridge      the Ferrite Console relay (tools/bridge.py --hid's protocol): open Console with
 *                     ?bridge=ws://HEAD/bridge; its firmware update runs through it
 * /ota, /key, /knob, /reboot, /wifi and /coredump/erase need header X-Token when CONFIG_RM08HEAD_OTA_TOKEN is set. */
void web_start(void);
const char *web_bridge_client(void); /* the relay client's address, "" when none */
void web_listen_push(const uint8_t *pcm, size_t n); /* radio audio to /listen browsers; never waits */

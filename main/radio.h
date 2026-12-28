#pragma once
/* The RM-08 on the P4's high-speed USB port (we are the host): Ferrite's HID interface (2E3C:5745, interface 0,
 * 64-byte 0xF0 reports), the handshake, and the screen mirror (LINK-80) drawn 2x on the panel.
 * On its own the head sends only HANDSHAKE, SCREEN and the link's HELLO/KEY (allowlisted, never PTT). While Ferrite
 * Console holds the radio through the relay (web.c /bridge), Console's reports go through as they are: that is how
 * Console updates the radio's firmware from anywhere on the network. */
void radio_start(void);
const char *radio_status(void);
#include <stdint.h>
/* The decoded radio screen, RGB565 (NULL before radio_start). */
const uint16_t *radio_mirror(int *w, int *h);
#include <stdbool.h>
bool radio_connected(void);       /* a Ferrite session is open */
bool radio_via_ble(void);         /* TEST: that session is over Bluetooth (ble.c) */
void radio_ble_rx(const uint8_t *p, size_t n); /* ble.c: bytes from the radio over Bluetooth */
int radio_theme(void);            /* the radio's theme (0 7 1): 0 dark, 1 daylight, 2 night red, 3 cyberpunk; -1 unknown */
void radio_key(int code, bool long_press); /* a face key (buttons.h codes) */
void radio_knob(int steps);
/* debug: 0x100 = send the handshake again; 0..2 = send an 's' with that arg. */
void radio_debug(int what);
#include <stddef.h>
void radio_audio_stats(char *out, size_t n);
void radio_audio_enable(bool on); /* saved; applies at once */
bool radio_audio_enabled(void);

/* The Ferrite Console relay: whole 64-byte HID reports (ID 0xF0 first) both ways, as tools/bridge.py --hid. */
typedef void (*radio_bridge_rx_t)(const uint8_t *report, size_t n);
bool radio_bridge_start(radio_bridge_rx_t rx); /* false: no radio, or another client */
void radio_bridge_stop(void);
bool radio_bridge_send(const uint8_t *report, size_t n);
bool radio_bridge_active(void);
const char *radio_product(void); /* the USB product string, NULL without a radio */
void web_bridge_device_gone(void); /* web.c: the radio dropped under the relay */
unsigned radio_mirror_frame(void); /* counts redraws of the mirror */
void radio_mirror_redraw(void); /* the whole mirror again (the UI coming back to the main page; display locked) */

/* A firmware update Console runs through the relay, as the panel sees it pass */
enum { UPD_NONE, UPD_ENTERING, UPD_SENDING, UPD_FINISHING, UPD_DONE, UPD_STOPPED };
typedef struct { int phase; unsigned total, done; int64_t since_us; } radio_update_t;
void radio_update_state(radio_update_t *u);
bool radio_live_take(void); /* a new whole Live View or state record arrived since the last call */
bool radio_live_ok(void);   /* the radio agreed to Live View in a dictionary we read */
void radio_live_lock(void);   /* around any head-core Live View / state read (live.c) */
void radio_live_unlock(void);
void radio_live_untake(void); /* put the "new" flag back (not drawn yet) */

/* counters for the Status tab and /status (read without locking: each value is a single word) */
enum { MIRROR_OFF, MIRROR_HID, MIRROR_BULK };
typedef struct {
    int mirror;               /* MIRROR_*: how the screen comes now */
    int hid_interval_ms;      /* the HID IN endpoint's polling interval (bInterval), 0 = no radio */
    uint8_t ep_hid, ep_bulk;  /* ep_bulk 0: this radio has no bulk mirror interface */
    uint32_t hid_bytes, bulk_bytes;
    unsigned hid_ok, hid_bad, bulk_xfers, bulk_bad;
    unsigned reports, lost, repeats, restarts; /* the HID mirror's sequence */
    unsigned syncs, frames;   /* picture starts; redraws on the panel */
    unsigned audio_packets, audio_bad, audio_markers; /* the radio's sound card */
    bool audio_streaming;
    unsigned bulk_recoveries; /* the bulk endpoint cleared after a failed transfer */
} radio_stats_t;
void radio_stats(radio_stats_t *s);

/* the web live view: the mirror's changed areas since the last take (all: the whole picture), at most max of them.
 * The pixels are radio_mirror()'s. */
typedef struct { short x, y, w, h; } radio_rect_t;
int radio_mirror_take(radio_rect_t *out, int max, bool all);

/* CAT (net.c's rigctld, MCP): set a slot's VFO frequency (Hz, 0 = leave) and mode (0 FM, 1 NFM, 2 AM; -1 leave),
 * optionally make it the active slot. Queued; false if no radio. */
#include "head_core.h"
bool radio_tune(int slot, uint32_t hz, int mode, bool make_active);
bool radio_set_power(int slot, int power); /* a slot's transmit power: 0 low, 1 mid, 2 high (link SLOT) */
bool radio_state(hc_state_t *st); /* the latest state record (asked for faster for a while after) */
/* Remote PTT (LINK-20): keyed while refreshed (each call holds it hold_ms more, at most 3 s), dry only unless NVS
 * head/ptt_rf; off at once with on=false. False and why if refused. */
bool radio_ptt(bool on, int hold_ms, char *why, size_t n);
bool radio_ptt_keyed(void);
const char *radio_ptt_why(void); /* the radio's reason a key-up ended, "" none */
bool radio_fw_too_old(void); /* the radio's Ferrite is older than 0.9.15, the minimum (from HELLO) */
bool radio_ptt_rf(void);          /* real RF allowed (Settings, Remote); off: only while the radio says Dry TX */
void radio_set_ptt_rf(bool on);   /* saved; set only on the panel itself */

/* The radio's own speaker (link SPEAKER): off from the head, remembered by the panel and sent again while it's on;
 * the receive stream to the panel keeps running. state: 1 off, 0 on, -1 unknown (an older radio says nothing). */
void radio_speaker_off(bool off);
bool radio_speaker_off_wanted(void);
int radio_speaker_off_state(void);
/* The head's mic to the transmitter (the sound card's OUT): 16 kHz mono s16le, pushed by web.c's /talk. Streamed
 * while pushes keep coming (3 s); the radio plays it only during a remote key-up. */
void radio_talk_push(const uint8_t *pcm, size_t n);
bool radio_talk_ready(void);

/* The pages' line commands (LINK-34) through the panel's allowlist (radio.c cmd_allowed): slot, set, get, xb, dump.
 * One at a time: a new one ends the last. The whole answer, its MORE pages joined (until stop_at appears, if given).
 * radio_cmd: a ticket, 0 refused here or no radio. radio_cmd_result: RC_* and the text (the answer, or why not). */
enum { RC_PENDING = -1, RC_OK = 0, RC_REFUSED = 1, RC_GONE = 2 };
int radio_cmd(const char *line, const char *stop_at);
int radio_cmd_result(int ticket, char *out, size_t cap);

/* The band scope (LINK-84, Ferrite after 0.9.18): the radio's own scope screen opened, changed and closed from the
 * panel, its sweeps pushed here. Values in 10 Hz as on the link; 0 keeps one (a centre of 0 when it isn't running:
 * the active slot's). It mutes the active slot's receiver while it runs, and closes 10 s after the panel goes quiet. */
#define RADIO_SCOPE_MAX 255
enum { RADIO_SCOPE_RUNNING = 1, RADIO_SCOPE_LISTENING = 2, RADIO_SCOPE_OPEN = 4, RADIO_SCOPE_YOURS = 8 };
typedef struct {
    bool known;          /* the radio answered or pushed the head */
    bool unsupported;    /* its Ferrite has no SCOPE message */
    uint8_t flags;       /* RADIO_SCOPE_* */
    uint32_t centre10;   /* while it isn't running: what it would start with (0: the active slot's) */
    uint16_t step10;
    uint8_t bars, dwell; /* bars in a sweep; the time on each, 0.1 ms */
    uint32_t listen10;   /* the frequency listened to, 0 while sweeping */
    uint8_t levels[RADIO_SCOPE_MAX]; /* the last whole sweep: dBm + 160 a group, 0 not reachable */
    int nlevels;
    uint8_t per;         /* bars in a group (a thinned sweep keeps each group's strongest) */
    unsigned sweeps;     /* whole sweeps received */
    unsigned refusals;   /* bumps with each refusal (why says it) */
    char why[96];
    unsigned seq;        /* bumps on any change */
} radio_scope_t;
void radio_scope_start(uint32_t centre10, uint16_t step10, uint8_t bars); /* opens it, or changes the one we have */
void radio_scope_stop(void);
void radio_scope_read(void);
bool radio_scope_get(radio_scope_t *out); /* a copy; false: nothing known yet */

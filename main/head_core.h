#pragma once
/* rust/head-core: Ferrite's own code (ferrite-core) for what the radio pushes over the link. One task uses it (the
 * radio session). See rust/head-core/src/lib.rs. */
#include <stddef.h>
#include <stdint.h>

uint8_t hc_lv_dict_version(void);
void hc_lv_reset(void);
int hc_lv_apply(const uint8_t *ev, size_t n); /* 0 shown, 1 partial (more follows), 2 resync: subscribe again */
size_t hc_lv_count(void);
const uint8_t *hc_lv_line(size_t i, size_t *len);
int hc_lv_token(size_t i, size_t t, char *out, size_t cap);         /* unquoted; -1 none */
int hc_lv_value(size_t i, const char *key, char *out, size_t cap);  /* key=value, unquoted; -1 none */
int hc_lv_find(const char *word, size_t from);                      /* line whose first token is word; -1 */

/* the radio state record (LINK-67) */
enum { HC_ON_CHANNEL = 1, HC_SCANNING = 2, HC_OPEN = 4, HC_TRANSMITTING = 8, HC_APRS = 16, HC_BROADCAST = 32,
       HC_MUTED = 64, HC_OFF = 128 };
enum { HC_TX = 1, HC_DRY = 2, HC_LOCKED = 4, HC_BATTERY_LOW = 8 };
typedef struct {
    uint8_t flags, mode, power, has_signal;
    int32_t channel; /* 1-based, 0 none */
    int32_t zone;    /* 0-based, -1 Local, -2 none */
    uint32_t hz;
    int16_t dbm;
    char name[17];
} hc_slot_t;
typedef struct {
    uint8_t active, flags, battery_pct, gps;
    uint16_t battery_mv;
    uint8_t sats;
    hc_slot_t slots[3];
} hc_state_t;
int hc_state_merge(const uint8_t *body, size_t n); /* 1 merged; 0 ask STATE */
int hc_state_set(const uint8_t *rec, size_t n);
void hc_state_forget(void);
int hc_state_get(hc_state_t *out); /* 0: none yet */

uint8_t hc_msg_subscribe(void);
uint8_t hc_msg_event(void);
uint8_t hc_msg_state(void);
void hc_lv_test_set(size_t i, const uint8_t *t, size_t n); /* tools/host only */

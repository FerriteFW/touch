#include "ble.h"
#include "radio.h"

#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>

#include "audio.h"
#include "head_core.h"
#include "nvs.h"
#include "buttons.h"
#include "display.h"
#include "ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "usb/usb_host.h"

static const char *TAG = "radio";

#define VID 0x2E3C
#define PID 0x5745
#define REPORT 64
#define REPORT_ID 0xF0
#define CMD_HANDSHAKE 0x01
#define CMD_SCREEN 's'
#define CMD_CONSOLE 'c'
#define ACK 0x06
#define MW 320
#define MH 240
#define SCALE 2
#define MX MIRROR_X
#define MY MIRROR_Y

static char s_status[96] = "no radio";
static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static uint8_t s_ep_in, s_ep_out;
/* the radio's sound card (UAC1): receive audio on an isochronous IN endpoint of a streaming interface's alt setting */
static int s_as_if = -1, s_as_alt;
static int s_os_if = -1, s_os_alt; /* the sound card's OUT (the head's mic to the transmitter) */
static uint8_t s_ep_talk;
static uint16_t s_talk_mps;
static volatile bool s_talking;
static volatile bool s_streaming; /* the sound card interface is claimed and its alt setting asked for */
static uint8_t s_ep_audio;
static uint16_t s_audio_mps;
/* Each packet's slot in a transfer's buffer. ESP-IDF lays a transfer's packets end to end, num_bytes apart, and the
 * P4's USB DMA needs each one to start on a 4-byte boundary: with the radio's 34-byte packets every second one
 * didn't (Dec 27: ~420 samples/s lost, as 0x8000 left at the start and end of packets). num_bytes must be a
 * multiple of the max packet size, so a 34-byte endpoint gets 68-byte slots. */
static uint16_t s_audio_slot;
#define AUDIO_XFERS 16 /* Dec 27: one packet a transfer, so each starts its own (aligned) buffer at the endpoint's size */
#define AUDIO_PKTS 1
static usb_transfer_t *s_audio[AUDIO_XFERS];
static volatile unsigned s_audio_ok, s_audio_bad, s_audio_xfers, s_audio_empty, s_audio_submit_err;
static volatile int s_audio_last_err;
static usb_transfer_t *s_out;
#define HID_INS 4 /* interrupt IN transfers kept queued: the host polls every frame (1 ms) only with a next one waiting */
static usb_transfer_t *s_ins[HID_INS];
static SemaphoreHandle_t s_out_done;
static QueueHandle_t s_rx; /* 64-byte reports from the radio */
static volatile bool s_open, s_gone;
static uint8_t s_new_addr;
static volatile int s_dbg = -1; /* -1 none; 0x100 = handshake; else 's' arg */

void radio_debug(int what) { s_dbg = what; }

const char *radio_status(void) { return s_status; }

static uint16_t *s_px;
const uint16_t *radio_mirror(int *w, int *h) {
    *w = 320;
    *h = 240;
    return s_px;
}

/* the status goes into /status's and /info's JSON as it is, and USB product strings are the device's own: no double
 * quote, backslash or control character survives (a quote becomes ', the rest a space) */
static void set_status(const char *s) {
    strlcpy(s_status, s, sizeof s_status);
    for (char *c = s_status; *c; c++) {
        if (*c == '"') *c = '\'';
        else if (*c == '\\' || (unsigned char)*c < 0x20) *c = ' ';
    }
    ESP_LOGI(TAG, "%s", s_status);
}


/* ---- framing (drivers/at32-usbd/src/frame.rs) ---- */

static uint16_t crc16_xmodem(const uint8_t *p, size_t n) {
    uint16_t c = 0;
    while (n--) {
        c ^= (uint16_t)*p++ << 8;
        for (int i = 0; i < 8; i++) c = c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}

static void encode(uint8_t *r, uint8_t cmd, uint16_t arg, const void *data, size_t n) {
    memset(r, 0xFF, REPORT);
    r[0] = REPORT_ID;
    r[1] = n + 5;
    r[2] = cmd;
    r[3] = arg >> 8;
    r[4] = arg;
    memcpy(r + 5, data, n);
    uint16_t c = crc16_xmodem(r + 2, 3 + n);
    r[5 + n] = c >> 8;
    r[6 + n] = c;
}

/* -> data length, or -1 */
static int decode(const uint8_t *r, uint8_t *cmd, uint16_t *arg, const uint8_t **data) {
    if (r[0] != REPORT_ID) return -1;
    int len = r[1];
    if (len < 5 || len + 2 > REPORT) return -1;
    if (crc16_xmodem(r + 2, len - 2) != (uint16_t)(r[len] << 8 | r[len + 1])) return -1;
    *cmd = r[2];
    *arg = r[3] << 8 | r[4];
    *data = r + 5;
    return len - 5;
}

/* ---- USB ---- */

static int64_t s_lat_key, s_lat_bytes; /* latency trace: a key sent, the first mirror bytes after it */
/* the bulk mirror channel's state (below) */
#define MB_XFERS 4
#define MB_SIZE 1024
static int s_mb_if = -1;
static uint8_t s_ep_mb;
static usb_transfer_t *s_mb[MB_XFERS];
static QueueHandle_t s_mb_q;
static volatile uintptr_t s_mb_gen;
static volatile unsigned s_mb_xfers, s_mb_bad, s_mb_full, s_mb_submit_err;
static volatile uint32_t s_mb_bytes;

static volatile unsigned s_in_ok, s_in_bad, s_in_short, s_rx_full, s_resubmit_fail;
static volatile int s_in_last_status = -1;
static volatile uint32_t s_in_bytes;

static void in_cb(usb_transfer_t *t) {
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
        s_in_ok++;
        s_in_bytes += t->actual_num_bytes;
        if (t->actual_num_bytes < 7) s_in_short++;
        else if (xQueueSend(s_rx, t->data_buffer, 0) != pdTRUE) s_rx_full++;
    } else {
        s_in_bad++;
        s_in_last_status = t->status;
    }
    if (!s_open || t->status == USB_TRANSFER_STATUS_NO_DEVICE || t->status == USB_TRANSFER_STATUS_CANCELED) return;
    if (t->status == USB_TRANSFER_STATUS_STALL) usb_host_endpoint_clear(t->device_handle, t->bEndpointAddress);
    if (usb_host_transfer_submit(t) != ESP_OK) s_resubmit_fail++;
}

void radio_usb_stats(char *out, size_t n) {
    snprintf(out, n, "in ok %u, bad %u (last status %d), short %u, queue full %u, resubmit failed %u", s_in_ok,
             s_in_bad, s_in_last_status, s_in_short, s_rx_full, s_resubmit_fail);
    size_t k = strlen(out);
    if (k < n && s_mb_if >= 0)
        snprintf(out + k, n - k, "; bulk %u transfers, %lu bytes, %u bad, %u submit errors", s_mb_xfers,
                 (unsigned long)s_mb_bytes, s_mb_bad, s_mb_submit_err);
}

static void out_cb(usb_transfer_t *t) { xSemaphoreGive(s_out_done); }

/* ---- the bulk mirror channel (Ferrite: vendor interface, bulk IN; 's' arg 3 puts the op stream there) ----
 * Transfers are kept pending; a finished one goes to s_mb_q and the session feeds it, then submits it again, so a
 * slow decoder holds the radio back instead of losing bytes. A transfer from a device since closed (context: the
 * generation it was submitted in) is never submitted again. */

static volatile int s_mirror_mode, s_hid_interval;
static volatile unsigned s_m_reports, s_m_lost, s_m_dups, s_m_restarts;
static volatile bool s_mb_stay; /* test: stay on bulk, no fallback to the HID reports */
static void mb_cb(usb_transfer_t *t) {
    static unsigned logged;
    if (t->status != USB_TRANSFER_STATUS_COMPLETED || logged < 12) {
        if (logged < 12 || s_mb_bad < 50) ESP_LOGI(TAG, "bulk transfer done: status %d, %d bytes", t->status, t->actual_num_bytes);
        logged++;
    }
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) s_mb_xfers++;
    else s_mb_bad++;
    /* every transfer back goes to the session (mb_pump), failed ones too: it alone submits them again, so a
     * failure's recovery (the endpoint cleared both sides, then all of them again) never races a resubmit */
    if ((uintptr_t)t->context != s_mb_gen || t->status == USB_TRANSFER_STATUS_NO_DEVICE) return;
    if (xQueueSend(s_mb_q, &t, 0) != pdTRUE) s_mb_full++; /* never: the queue holds them all */
}

static void mb_submit(usb_transfer_t *t) {
    if (!s_open || (uintptr_t)t->context != s_mb_gen) return;
    t->num_bytes = MB_SIZE;
    esp_err_t e = usb_host_transfer_submit(t);
    if (e != ESP_OK) {
        s_mb_submit_err++;
        ESP_LOGW(TAG, "bulk submit on 0x%02X: %s", t->bEndpointAddress, esp_err_to_name(e));
    }
}

/* GET_STATUS(endpoint) on the bulk IN endpoint: bit 0 = halted */
static usb_transfer_t *s_mb_ctrl;
static void mb_status_cb(usb_transfer_t *c) {
    const uint8_t *d = c->data_buffer + sizeof(usb_setup_packet_t);
    ESP_LOGI(TAG, "bulk endpoint GET_STATUS: transfer status %d, %d bytes, value 0x%04X (%s)", c->status,
             c->actual_num_bytes, d[0] | d[1] << 8, (d[0] & 1) ? "HALTED" : "not halted");
}
static void mb_status(void) {
    if (!s_open || s_mb_if < 0) { ESP_LOGI(TAG, "bulk endpoint GET_STATUS: no bulk interface"); return; }
    if (!s_mb_ctrl) usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 64, 0, &s_mb_ctrl);
    usb_setup_packet_t *sp = (usb_setup_packet_t *)s_mb_ctrl->data_buffer;
    sp->bmRequestType = 0x82; /* device to host, standard, endpoint */
    sp->bRequest = 0x00;      /* GET_STATUS */
    sp->wValue = 0;
    sp->wIndex = s_ep_mb;
    sp->wLength = 2;
    memset(s_mb_ctrl->data_buffer + sizeof *sp, 0xEE, 2);
    s_mb_ctrl->num_bytes = sizeof *sp + 64; /* IN: a whole packet's room */
    s_mb_ctrl->device_handle = s_dev;
    s_mb_ctrl->bEndpointAddress = 0;
    s_mb_ctrl->callback = mb_status_cb;
    esp_err_t e = usb_host_transfer_submit_control(s_client, s_mb_ctrl);
    if (e != ESP_OK) ESP_LOGW(TAG, "bulk endpoint GET_STATUS: submit %s", esp_err_to_name(e));
}

static void feed(const uint8_t *p, int n);

/* the finished bulk transfers: fed to the decoder (or dropped), then queued again. Returns the bytes taken. */
/* A failed bulk transfer (Dec 10: one ERROR, the resubmit refused as the pipe was halted, the other three
 * cancelled: none left pending, the mirror dead while the radio thought it on) halts the endpoint. Then: wait for all
 * four back (halt and flush bring the rest), clear it on the host, CLEAR_FEATURE(ENDPOINT_HALT) on the radio (its
 * toggle back to DATA0, as the host's), and submit them all again. */
static usb_transfer_t *s_mb_parked[MB_XFERS];
static int s_mb_nparked;
static bool s_mb_recovering;
static unsigned s_mb_recoveries;
static bool s_mb_restart; /* after a recovery the radio's stream doesn't pick up by itself: the session restarts it */
static void mb_clear_cb(usb_transfer_t *c);
static void mb_clear_halt(void) {
    if (!s_mb_ctrl) usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 64, 0, &s_mb_ctrl);
    usb_setup_packet_t *sp = (usb_setup_packet_t *)s_mb_ctrl->data_buffer;
    sp->bmRequestType = 0x02; /* host to device, standard, endpoint */
    sp->bRequest = 0x01;      /* CLEAR_FEATURE */
    sp->wValue = 0;           /* ENDPOINT_HALT */
    sp->wIndex = s_ep_mb;
    sp->wLength = 0;
    s_mb_ctrl->num_bytes = sizeof *sp;
    s_mb_ctrl->device_handle = s_dev;
    s_mb_ctrl->bEndpointAddress = 0;
    s_mb_ctrl->callback = mb_clear_cb;
    esp_err_t e = usb_host_transfer_submit_control(s_client, s_mb_ctrl);
    if (e != ESP_OK) ESP_LOGW(TAG, "bulk endpoint CLEAR_FEATURE: submit %s", esp_err_to_name(e));
}

static void mb_clear_cb(usb_transfer_t *c) {
    ESP_LOGI(TAG, "bulk endpoint CLEAR_FEATURE(ENDPOINT_HALT): status %d", c->status);
}

static void mb_recover_start(int status) {
    if (s_mb_recovering || !s_open) return;
    s_mb_recovering = true;
    s_mb_recoveries++;
    ESP_LOGW(TAG, "bulk transfer failed (status %d): clearing the endpoint (%u so far)", status, s_mb_recoveries);
    usb_host_endpoint_halt(s_dev, s_ep_mb); /* the rest come back cancelled */
    usb_host_endpoint_flush(s_dev, s_ep_mb);
}

static int mb_pump(bool use) {
    usb_transfer_t *t, *batch[MB_XFERS];
    int got = 0, nb = 0;
    /* the whole batch first: a failure in it means none of it is submitted again before the clear (Dec 10: a good
     * one resubmitted ahead of the failed one was refused by the halted pipe, and lost) */
    while (s_mb_q && nb < MB_XFERS && xQueueReceive(s_mb_q, &t, 0) == pdTRUE) {
        if ((uintptr_t)t->context != s_mb_gen) continue;
        batch[nb++] = t;
        if (t->status != USB_TRANSFER_STATUS_COMPLETED) mb_recover_start(t->status);
    }
    for (int i = 0; i < nb; i++) {
        t = batch[i];
        if (t->status == USB_TRANSFER_STATUS_COMPLETED && t->actual_num_bytes > 0) {
            s_mb_bytes += t->actual_num_bytes;
            got += t->actual_num_bytes;
            if (use) feed(t->data_buffer, t->actual_num_bytes);
            if (s_lat_key && !s_lat_bytes) s_lat_bytes = esp_timer_get_time();
        }
        if (!s_mb_recovering && s_open && (uintptr_t)t->context == s_mb_gen) {
            t->num_bytes = MB_SIZE;
            esp_err_t e = usb_host_transfer_submit(t);
            if (e == ESP_OK) continue;
            s_mb_submit_err++;
            ESP_LOGW(TAG, "bulk submit on 0x%02X: %s", t->bEndpointAddress, esp_err_to_name(e));
            mb_recover_start(-1);
        }
        if (s_mb_recovering) s_mb_parked[s_mb_nparked++] = t;
    }
    if (s_mb_recovering && s_mb_nparked == MB_XFERS && s_open) {
        esp_err_t e = usb_host_endpoint_clear(s_dev, s_ep_mb);
        mb_clear_halt();
        vTaskDelay(pdMS_TO_TICKS(20)); /* the radio's clear before the first IN */
        s_mb_recovering = false;
        for (int i = 0; i < s_mb_nparked; i++) mb_submit(s_mb_parked[i]);
        ESP_LOGI(TAG, "bulk endpoint cleared (%s): %d transfers pending again", esp_err_to_name(e), s_mb_nparked);
        s_mb_nparked = 0;
        s_mb_restart = true;
    }
    return got;
}

static bool s_console_ok; /* set only by console_send(), after link_check() passed */
/* TEST (ble.c, the ble-test build): a Ferrite radio over Bluetooth LE, no USB radio on the head. The same link and
 * link_check() as the cable; its bytes go out through ble_link_write() instead of the console reports. No mirror,
 * no audio, no SPEAKER (the RM-08's, refused on Bluetooth). */
static volatile bool s_ble;
static StreamBufferHandle_t s_ble_rx;

/* ---- the Ferrite Console relay (web.c's /bridge): whole reports both ways, the head's own session stands aside ---- */
static volatile bool s_bridge;             /* a Console client holds the radio */
static volatile bool s_bridge_want;        /* one asked: the session stops the mirror, then hands over */
static volatile int64_t s_bridge_last;     /* when it last let go: the head waits before its own session */
static radio_bridge_rx_t s_bridge_rx;
static char s_product[40];
/* the RM-08's three faces on USB, by product string (seen Dec 16, 2026): Ferrite, the stock app ("Custm HID"),
 * the stock bootloader ("KD32 Custm HID": it refuses CPS commands with 0xE5) */
static bool product_is_bootloader(void) { return strncmp(s_product, "KD32", 4) == 0; }
static usb_transfer_t *s_ctrl_out;         /* SET_REPORT, for a device with no interrupt OUT endpoint */
static SemaphoreHandle_t s_ctrl_done;
static volatile unsigned s_bridge_in, s_bridge_out;
#define BRIDGE_HOLD_US 30000000            /* after a relay ends (or the radio restarts under it): 30 s hands off */

static void upd(int phase);
static volatile int s_upd_phase; /* radio_update_t's phase */
static volatile unsigned s_upd_total, s_upd_done;
static volatile int64_t s_upd_when;
static volatile bool s_have_picture;
static volatile bool s_unplugged; /* tells the session task to say what it sees again */

static void ctrl_cb(usb_transfer_t *t) { xSemaphoreGive(s_ctrl_done); }

/* one 64-byte report to the device, as it is: the interrupt OUT endpoint, or SET_REPORT(output, its ID) */
static bool send_report(const uint8_t *rep) {
    if (!s_open) return false;
    if (s_ep_out) {
        memcpy(s_out->data_buffer, rep, REPORT);
        s_out->num_bytes = REPORT;
        xSemaphoreTake(s_out_done, 0);
        if (usb_host_transfer_submit(s_out) != ESP_OK) return false;
        if (xSemaphoreTake(s_out_done, pdMS_TO_TICKS(500)) != pdTRUE) return false;
        return s_out->status == USB_TRANSFER_STATUS_COMPLETED;
    }
    usb_setup_packet_t *sp = (usb_setup_packet_t *)s_ctrl_out->data_buffer;
    sp->bmRequestType = 0x21; /* class, interface, host to device */
    sp->bRequest = 0x09;      /* SET_REPORT */
    sp->wValue = 0x0200 | rep[0];
    sp->wIndex = 0;
    sp->wLength = REPORT;
    memcpy(s_ctrl_out->data_buffer + sizeof *sp, rep, REPORT);
    s_ctrl_out->num_bytes = sizeof *sp + REPORT;
    s_ctrl_out->device_handle = s_dev;
    s_ctrl_out->bEndpointAddress = 0;
    s_ctrl_out->callback = ctrl_cb;
    xSemaphoreTake(s_ctrl_done, 0);
    if (usb_host_transfer_submit_control(s_client, s_ctrl_out) != ESP_OK) return false;
    if (xSemaphoreTake(s_ctrl_done, pdMS_TO_TICKS(500)) != pdTRUE) return false;
    return s_ctrl_out->status == USB_TRANSFER_STATUS_COMPLETED;
}

bool radio_bridge_start(radio_bridge_rx_t rx) {
    if (s_upd_phase == UPD_DONE || s_upd_phase == UPD_STOPPED) upd(UPD_NONE);
    if (s_bridge || s_bridge_want || !s_open) return false;
    s_bridge_rx = rx;
    s_bridge_in = s_bridge_out = 0;
    s_bridge_want = true; /* the session task stops the mirror and switches over */
    for (int i = 0; i < 40 && !s_bridge && s_open; i++) vTaskDelay(pdMS_TO_TICKS(50));
    if (!s_bridge) {
        s_bridge_want = false;
        s_bridge_rx = NULL;
        return false;
    }
    ESP_LOGI(TAG, "relay: Ferrite Console has the radio (\"%s\")", s_product);
    return true;
}

void radio_bridge_stop(void) {
    s_bridge_want = false;
    if (!s_bridge) return;
    if (s_upd_phase == UPD_SENDING) upd(UPD_STOPPED); /* Console let go mid-update: the radio waits in its bootloader */
    s_bridge = false;
    s_bridge_rx = NULL;
    s_bridge_last = esp_timer_get_time();
    ESP_LOGI(TAG, "relay ended: %u reports to the radio, %u back", s_bridge_out, s_bridge_in);
}

/* what Console is doing, read from its reports as they pass (for the panel's screen; nothing is changed):
 * 'U' to Ferrite = into the bootloader; to the bootloader: COUNT (0x04, u16 BE packets), DATA (0x03, arg = index),
 * FINISH (0x45) - tools/rm08.py flash. */

void radio_update_state(radio_update_t *u) {
    u->phase = s_upd_phase;
    u->total = s_upd_total;
    u->done = s_upd_done;
    u->since_us = s_upd_when ? esp_timer_get_time() - s_upd_when : 0;
}

static void upd(int phase) {
    if (phase != s_upd_phase) {
        if (s_upd_phase == UPD_SENDING && s_upd_when && s_upd_done)
            ESP_LOGI(TAG, "radio update: %u packets in %.1f s (%.1f ms each)", s_upd_done,
                     (esp_timer_get_time() - s_upd_when) / 1e6, (esp_timer_get_time() - s_upd_when) / 1e3 / s_upd_done);
        s_upd_phase = phase;
        s_upd_when = esp_timer_get_time();
        ESP_LOGI(TAG, "radio update: phase %d (%u/%u)", phase, s_upd_done, s_upd_total);
    }
}

static void watch_out(const uint8_t *r) {
    if (r[0] != 0xF0 || r[1] < 5) return;
    uint8_t cmd = r[2];
    uint16_t arg = r[3] << 8 | r[4];
    bool boot = product_is_bootloader(); /* COUNT/DATA/FINISH only mean that to the bootloader, not to stock's CPS */
    if (!boot && cmd == 0x55) { s_upd_total = s_upd_done = 0; upd(UPD_ENTERING); }
    else if (boot && cmd == 0x04 && r[1] >= 7) { s_upd_total = r[5] << 8 | r[6]; s_upd_done = 0; upd(UPD_SENDING); }
    else if (boot && cmd == 0x03) { s_upd_done = arg + 1; if (s_upd_phase != UPD_SENDING) upd(UPD_SENDING); }
    else if (boot && cmd == 0x45) upd(UPD_FINISHING);
}

bool radio_bridge_send(const uint8_t *rep, size_t n) {
    if (!s_bridge || n != REPORT) return false;
    s_bridge_out++;
    watch_out(rep);
    return send_report(rep);
}

bool radio_bridge_active(void) { return s_bridge; }
const char *radio_product(void) { return s_open ? s_product : NULL; }

static bool send(uint8_t cmd, uint16_t arg, const void *data, size_t n) {
    if (cmd != CMD_HANDSHAKE && cmd != CMD_SCREEN && !(cmd == CMD_CONSOLE && s_console_ok)) {
        ESP_LOGE(TAG, "refusing to send command 0x%02X", cmd);
        return false;
    }
    if (!s_open || s_bridge) return false; /* while Console holds the radio, the head sends nothing of its own */
    uint8_t rep[REPORT];
    encode(rep, cmd, arg, data, n);
    if (!send_report(rep)) {
        ESP_LOGW(TAG, "OUT report failed");
        return false;
    }
    return true;
}

static void client_cb(const usb_host_client_event_msg_t *m, void *arg) {
    if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) s_new_addr = m->new_dev.address;
    else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE) s_gone = true;
}

/* A failed enumeration (Dec 9: "ENUM: CHECK_CONFIG FAILED" once at boot) isn't retried by the host stack: the radio
 * sat there unseen until the next reboot. With no device on the port for 10 s, the port's power is cycled, which
 * starts enumeration over; harmless with nothing plugged in. Never while any device is there (the relay's bootloader
 * included: it is enumerated, so it's in the list). */
#define REENUM_US 10000000
static unsigned s_reenum;

static void lib_task(void *arg) {
    usb_host_config_t c = {.intr_flags = ESP_INTR_FLAG_LEVEL1};
    ESP_ERROR_CHECK(usb_host_install(&c));
    ESP_LOGI(TAG, "USB host up on the high-speed port");
    int64_t seen = esp_timer_get_time();
    for (;;) {
        uint32_t f = 0;
        usb_host_lib_handle_events(pdMS_TO_TICKS(1000), &f);
        if (f & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
        uint8_t addrs[4];
        int n = 0;
        usb_host_device_addr_list_fill(sizeof addrs, addrs, &n);
        int64_t now = esp_timer_get_time();
        if (n > 0) {
            seen = now;
        } else if (now - seen > REENUM_US) {
            s_reenum++;
            ESP_LOGW(TAG, "no device on the port for 10 s: cycling its power to enumerate again (%u)", s_reenum);
            usb_host_lib_set_root_port_power(false);
            vTaskDelay(pdMS_TO_TICKS(300));
            usb_host_lib_set_root_port_power(true);
            seen = now;
        }
    }
}

/* The radio sends 15, 16 or 17 samples a packet (uac.rs's Pacer); the P4's host reports the length rounded up (30 as
 * 32, 32 sometimes as 34). Each slot is filled with -32768 before it goes (the radio clamps to +-32767), and markers
 * at the end of the reported length are trimmed off. */
#define AUDIO_MARK 0x8000
static unsigned s_audio_len[3]; /* packets of 15, 16, 17 samples */
static unsigned s_audio_dup;    /* packets the same as one of the last three: counted, played (Dec 9: the radio
                                 * no longer sends copies; a repeat is real audio, silence or a steady tone) */
static unsigned s_audio_rep_full, s_audio_rep_other; /* the host's reported lengths: the full slot, or less */
static unsigned s_audio_mark_mid;                    /* marker words inside the received length (should be 0) */
static unsigned s_audio_hist[36];                    /* the host's reported lengths, in bytes (35: longer) */
static unsigned s_audio_trimmed;                     /* marker words trimmed off the reported length's end */
static unsigned s_audio_mid_at[18];                  /* where those inside markers sit (sample index) */
static uint8_t s_audio_mid_pkt[40];                  /* the last packet with one, as received */
static int s_audio_mid_len;
static uint8_t s_prev[3][40];
static uint8_t s_prev_n[3];
static int s_prev_i;

/* a packet the same as one of the last three, and not silence: a copy, not audio */
static bool audio_repeat(const uint8_t *d, int n) {
    bool quiet = true;
    for (int i = 0; i < n && quiet; i++) quiet = d[i] == 0;
    bool dup = false;
    for (int k = 0; k < 3 && !quiet && !dup; k++) dup = s_prev_n[k] == n && !memcmp(s_prev[k], d, n);
    s_prev_i = (s_prev_i + 1) % 3;
    memcpy(s_prev[s_prev_i], d, n > 40 ? 40 : n);
    s_prev_n[s_prev_i] = n;
    return dup;
}

static void audio_mark(usb_transfer_t *t) {
    uint16_t *w = (uint16_t *)t->data_buffer;
    for (int i = 0; i < s_audio_slot * AUDIO_PKTS / 2; i++) w[i] = AUDIO_MARK;
}

static void audio_cb(usb_transfer_t *t) {
    s_audio_xfers++;
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
        for (int i = 0; i < t->num_isoc_packets; i++) {
            usb_isoc_packet_desc_t *p = &t->isoc_packet_desc[i];
            if (p->status == USB_TRANSFER_STATUS_COMPLETED && p->actual_num_bytes) {
                const uint8_t *d = t->data_buffer + i * s_audio_slot;
                /* the host's received length (Dec 9: right, now that the radio sends 15-17 samples a packet) */
                int n = p->actual_num_bytes & ~1;
                s_audio_hist[p->actual_num_bytes > 34 ? 35 : p->actual_num_bytes]++;
                if (p->actual_num_bytes >= s_audio_mps) s_audio_rep_full++; else s_audio_rep_other++;
                /* ...but the P4's host rounds it up (30 reads 32, 32 sometimes 34): what's past the radio's samples
                 * is still the marker the slot was filled with, and the radio's audio (AGC'd, at most 23000) never
                 * is: trailing markers off */
                while (n >= 2 && ((const uint16_t *)d)[n / 2 - 1] == AUDIO_MARK) { n -= 2; s_audio_trimmed++; }
                if (n / 2 >= 15 && n / 2 <= 17) s_audio_len[n / 2 - 15]++;
                /* markers left inside (Dec 9: a run at the start of about 0.3% of packets: the P4's host lost the
                 * packet's first part) are taken out, not played: what's left closes up */
                uint16_t *w = (uint16_t *)d;
                int m = 0;
                for (int k = 0; k < n / 2; k++) {
                    if (w[k] == AUDIO_MARK) {
                        if (!m && k < 18) s_audio_mid_at[k]++;
                        s_audio_mark_mid++;
                        if (s_audio_mid_len == 0 || k == 0) {
                            s_audio_mid_len = p->actual_num_bytes > 40 ? 40 : p->actual_num_bytes;
                            memcpy(s_audio_mid_pkt, d, s_audio_mid_len);
                        }
                        continue;
                    }
                    w[m++] = w[k];
                }
                n = m * 2;
                if (n && audio_repeat(d, n)) s_audio_dup++;
                if (n) audio_push(d, n);
                s_audio_ok++;
            } else if (p->status == USB_TRANSFER_STATUS_COMPLETED) {
                s_audio_empty++;
            } else {
                s_audio_last_err = p->status;
            }
        }
    } else {
        s_audio_bad++;
    }
    if (s_open && s_streaming && t->status != USB_TRANSFER_STATUS_NO_DEVICE &&
        t->status != USB_TRANSFER_STATUS_CANCELED) {
        audio_mark(t);
        esp_err_t e = usb_host_transfer_submit(t);
        if (e != ESP_OK) { s_audio_submit_err++; s_audio_last_err = e; }
    }
}

static void audio_set_if_done(usb_transfer_t *c) {
    if (c->status != USB_TRANSFER_STATUS_COMPLETED || !s_open || !s_streaming) {
        ESP_LOGW(TAG, "SET_INTERFACE %d alt %d failed (status %d)", s_as_if, s_as_alt, c->status);
        return;
    }
    s_audio_slot = s_audio_mps; /* Dec 27: 2x MPS slots lost every 17-sample packet; one packet a transfer instead */
    for (int i = 0; i < AUDIO_XFERS; i++) {
        if (s_audio[i] && s_audio[i]->data_buffer_size < (size_t)s_audio_slot * AUDIO_PKTS) {
            usb_host_transfer_free(s_audio[i]);
            s_audio[i] = NULL;
        }
        if (!s_audio[i]) usb_host_transfer_alloc(s_audio_slot * AUDIO_PKTS, AUDIO_PKTS, &s_audio[i]);
        usb_transfer_t *t = s_audio[i];
        t->device_handle = s_dev;
        t->bEndpointAddress = s_ep_audio;
        t->callback = audio_cb;
        t->num_bytes = s_audio_slot * AUDIO_PKTS;
        for (int k = 0; k < AUDIO_PKTS; k++) t->isoc_packet_desc[k].num_bytes = s_audio_slot;
        audio_mark(t);
        esp_err_t e = usb_host_transfer_submit(t);
        if (e != ESP_OK) ESP_LOGE(TAG, "audio transfer %d: submit failed: %s", i, esp_err_to_name(e));
    }
    ESP_LOGI(TAG, "sound card streaming (interface %d alt %d)", s_as_if, s_as_alt);
}

/* Radio audio to the panel's speaker: off by default (Dec 9: an older radio build reset when its sound card streamed
 * during a big mirror redraw; fixed on the radio since). The setting is kept in NVS and applies at once:
 * the USB client task opens or closes the stream when it differs from what is running. Off while Console relays. */
static volatile bool s_audio_enabled;
static usb_transfer_t *s_aud_ctrl;

void radio_audio_enable(bool on) {
    s_audio_enabled = on;
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "audio", on);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "radio audio %s", on ? "on" : "off");
}
bool radio_audio_enabled(void) { return s_audio_enabled; }

static void set_if_noop(usb_transfer_t *c) {}

static bool set_interface(int alt, void (*done)(usb_transfer_t *)) {
    if (!s_aud_ctrl) usb_host_transfer_alloc(sizeof(usb_setup_packet_t), 0, &s_aud_ctrl);
    USB_SETUP_PACKET_INIT_SET_INTERFACE((usb_setup_packet_t *)s_aud_ctrl->data_buffer, s_as_if, alt);
    s_aud_ctrl->num_bytes = sizeof(usb_setup_packet_t);
    s_aud_ctrl->device_handle = s_dev;
    s_aud_ctrl->bEndpointAddress = 0;
    s_aud_ctrl->callback = done;
    esp_err_t e = usb_host_transfer_submit_control(s_client, s_aud_ctrl);
    if (e != ESP_OK) ESP_LOGE(TAG, "SET_INTERFACE %d: %s", alt, esp_err_to_name(e));
    return e == ESP_OK;
}

static void audio_open(void) {
    if (s_as_if < 0 || s_streaming) return;
    ESP_LOGI(TAG, "sound card: interface %d alt %d, endpoint 0x%02X, %u-byte packets", s_as_if, s_as_alt, s_ep_audio,
             s_audio_mps);
    if (usb_host_interface_claim(s_client, s_dev, s_as_if, s_as_alt) != ESP_OK) {
        ESP_LOGW(TAG, "sound card interface %d alt %d: claim failed", s_as_if, s_as_alt);
        return;
    }
    s_streaming = true;
    /* claiming only reserves the endpoints here: the radio switches its stream on with SET_INTERFACE (alt 1); the
     * audio transfers start once it has answered (audio_set_if_done). */
    set_interface(s_as_alt, audio_set_if_done);
}

/* the radio is still there: stop its stream (alt 0) and let the interface go */
static void audio_close(void) {
    if (!s_streaming) return;
    s_streaming = false;
    usb_host_endpoint_halt(s_dev, s_ep_audio);
    usb_host_endpoint_flush(s_dev, s_ep_audio);
    usb_host_endpoint_clear(s_dev, s_ep_audio);
    set_interface(0, set_if_noop);
    for (int i = 0; i < 20; i++) { /* the control transfer answers within a few ms */
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
    }
    usb_host_interface_release(s_client, s_dev, s_as_if);
    ESP_LOGI(TAG, "sound card stopped");
}

/* ---- the sound card's OUT (interface 3 alt 1, iso, 16 kHz mono s16le): the head's mic to the transmitter ----
 * Open while someone is set to talk (radio_talk_open: the web page's mic), whether keyed or not: the radio plays it
 * only during a LINK-20 key-up and drops it otherwise. 16 samples a 1 ms frame; silence when nothing is queued. */
#define TALK_XFERS 3
#define TALK_PKTS 8
#define TALK_PKT 32 /* 16 samples */
static usb_transfer_t *s_talk[TALK_XFERS], *s_talk_ctrl;
static StreamBufferHandle_t s_talk_buf;
static volatile int64_t s_talk_until; /* a talker is there while now < this */
static volatile unsigned s_talk_sent, s_talk_silent, s_talk_err;

void radio_talk_push(const uint8_t *pcm, size_t n) {
    if (!s_talk_buf) return;
    s_talk_until = esp_timer_get_time() + 3000000;
    if (xStreamBufferSpacesAvailable(s_talk_buf) < n) return; /* more than half a second behind: dropped */
    xStreamBufferSend(s_talk_buf, pcm, n & ~1u, 0);
}
void radio_talk_hold(void) { s_talk_until = esp_timer_get_time() + 3000000; }

static void talk_fill(usb_transfer_t *t) {
    for (int k = 0; k < TALK_PKTS; k++) {
        uint8_t *d = t->data_buffer + k * TALK_PKT;
        size_t got = xStreamBufferReceive(s_talk_buf, d, TALK_PKT, 0);
        if (got < TALK_PKT) { memset(d + got, 0, TALK_PKT - got); s_talk_silent++; }
        else s_talk_sent++;
        t->isoc_packet_desc[k].num_bytes = TALK_PKT;
    }
    t->num_bytes = TALK_PKT * TALK_PKTS;
}

static void talk_cb(usb_transfer_t *t) {
    if (t->status != USB_TRANSFER_STATUS_COMPLETED) s_talk_err++;
    if (!s_talking || !s_open || t->status == USB_TRANSFER_STATUS_NO_DEVICE || t->status == USB_TRANSFER_STATUS_CANCELED)
        return;
    talk_fill(t);
    if (usb_host_transfer_submit(t) != ESP_OK) s_talk_err++;
}

static void talk_set_if_done(usb_transfer_t *c) {
    if (c->status != USB_TRANSFER_STATUS_COMPLETED || !s_open || !s_talking) {
        ESP_LOGW(TAG, "talk: SET_INTERFACE %d alt %d failed (status %d)", s_os_if, s_os_alt, c->status);
        return;
    }
    for (int i = 0; i < TALK_XFERS; i++) {
        if (!s_talk[i]) usb_host_transfer_alloc(TALK_PKT * TALK_PKTS, TALK_PKTS, &s_talk[i]);
        usb_transfer_t *t = s_talk[i];
        t->device_handle = s_dev;
        t->bEndpointAddress = s_ep_talk;
        t->callback = talk_cb;
        talk_fill(t);
        if (usb_host_transfer_submit(t) != ESP_OK) s_talk_err++;
    }
    ESP_LOGI(TAG, "talk: streaming to endpoint 0x%02X (interface %d alt %d)", s_ep_talk, s_os_if, s_os_alt);
}

static void talk_set_if(int alt, void (*done)(usb_transfer_t *)) {
    if (!s_talk_ctrl) usb_host_transfer_alloc(sizeof(usb_setup_packet_t), 0, &s_talk_ctrl);
    USB_SETUP_PACKET_INIT_SET_INTERFACE((usb_setup_packet_t *)s_talk_ctrl->data_buffer, s_os_if, alt);
    s_talk_ctrl->num_bytes = sizeof(usb_setup_packet_t);
    s_talk_ctrl->device_handle = s_dev;
    s_talk_ctrl->bEndpointAddress = 0;
    s_talk_ctrl->callback = done;
    if (usb_host_transfer_submit_control(s_client, s_talk_ctrl) != ESP_OK) ESP_LOGE(TAG, "talk: SET_INTERFACE failed");
}

static void talk_open(void) {
    if (s_os_if < 0 || s_talking) return;
    if (usb_host_interface_claim(s_client, s_dev, s_os_if, s_os_alt) != ESP_OK) {
        ESP_LOGW(TAG, "talk: interface %d alt %d: claim failed", s_os_if, s_os_alt);
        return;
    }
    xStreamBufferReset(s_talk_buf);
    s_talking = true;
    talk_set_if(s_os_alt, talk_set_if_done);
}

static void talk_close(void) {
    if (!s_talking) return;
    s_talking = false;
    usb_host_endpoint_halt(s_dev, s_ep_talk);
    usb_host_endpoint_flush(s_dev, s_ep_talk);
    usb_host_endpoint_clear(s_dev, s_ep_talk);
    talk_set_if(0, set_if_noop);
    for (int i = 0; i < 20; i++) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
    usb_host_interface_release(s_client, s_dev, s_os_if);
    ESP_LOGI(TAG, "talk: stopped (%u packets of mic, %u of silence, %u errors)", s_talk_sent, s_talk_silent, s_talk_err);
}

bool radio_talk_ready(void) { return s_open && s_os_if >= 0; }

void radio_audio_stats(char *out, size_t n) {
    snprintf(out, n, "%u transfers, %u packets with data (15/16/17 samples: %u/%u/%u), %u empty, %u bad, "
             "%u repeats (played), host lengths full/short %u/%u, markers trimmed %u, markers inside %u, %u submit errors, last err %d",
             s_audio_xfers, s_audio_ok, s_audio_len[0], s_audio_len[1], s_audio_len[2], s_audio_empty, s_audio_bad,
             s_audio_dup, s_audio_rep_full, s_audio_rep_other, s_audio_trimmed, s_audio_mark_mid, s_audio_submit_err, s_audio_last_err);
    size_t k = strlen(out);
    k += snprintf(out + k, n - k, "; lengths");
    for (int i = 0; i < 36 && k < n; i++)
        if (s_audio_hist[i]) k += snprintf(out + k, n - k, " %d:%u", i, s_audio_hist[i]);
    k += snprintf(out + k, n - k, "; inside at");
    for (int i = 0; i < 18 && k < n; i++)
        if (s_audio_mid_at[i]) k += snprintf(out + k, n - k, " %d:%u", i, s_audio_mid_at[i]);
    k += snprintf(out + k, n - k, "; last (%d):", s_audio_mid_len);
    for (int i = 0; i + 1 < s_audio_mid_len && k < n; i += 2)
        k += snprintf(out + k, n - k, " %d", (int16_t)(s_audio_mid_pkt[i] | s_audio_mid_pkt[i + 1] << 8));
}

static void close_dev(void) {
    s_open = false;
    if (s_dev) {
        usb_host_endpoint_halt(s_dev, s_ep_in);
        usb_host_endpoint_flush(s_dev, s_ep_in);
        s_mb_gen++; /* the bulk transfers out there are no longer submitted again */
        if (s_mb_if >= 0) {
            usb_host_endpoint_halt(s_dev, s_ep_mb);
            usb_host_endpoint_flush(s_dev, s_ep_mb);
            usb_host_interface_release(s_client, s_dev, s_mb_if);
            s_mb_if = -1;
        }
        if (s_streaming) {
            s_streaming = false;
            usb_host_endpoint_halt(s_dev, s_ep_audio);
            usb_host_endpoint_flush(s_dev, s_ep_audio);
            usb_host_interface_release(s_client, s_dev, s_as_if);
        }
        if (s_talking) {
            s_talking = false;
            usb_host_endpoint_halt(s_dev, s_ep_talk);
            usb_host_endpoint_flush(s_dev, s_ep_talk);
            usb_host_interface_release(s_client, s_dev, s_os_if);
        }
        s_as_if = -1;
        s_os_if = -1;
        usb_host_interface_release(s_client, s_dev, 0);
        usb_host_device_close(s_client, s_dev);
        s_dev = NULL;
    }
}

static bool open_dev(uint8_t addr) {
    if (usb_host_device_open(s_client, addr, &s_dev) != ESP_OK) return false;
    const usb_device_desc_t *dd;
    usb_host_get_device_descriptor(s_dev, &dd);
    usb_device_info_t info;
    usb_host_device_info(s_dev, &info);
    char prod[40] = "";
    if (info.str_desc_product) {
        int n = 0;
        for (int i = 0; i < info.str_desc_product->bLength / 2 - 1 && n < 39; i++)
            prod[n++] = (char)info.str_desc_product->wData[i];
        prod[n] = 0;
    }
    snprintf(s_product, sizeof s_product, "%s", prod);
    ESP_LOGI(TAG, "device %04X:%04X \"%s\" at address %d, %s speed", dd->idVendor, dd->idProduct, prod, addr,
             info.speed == USB_SPEED_HIGH ? "high" : info.speed == USB_SPEED_FULL ? "full" : "low");
    if (dd->idVendor != VID || dd->idProduct != PID) {
        char s[96];
        snprintf(s, sizeof s, "not the RM-08: %04X:%04X (%s)", dd->idVendor, dd->idProduct, prod);
        set_status(s);
        usb_host_device_close(s_client, s_dev);
        s_dev = NULL;
        return false;
    }
    const usb_config_desc_t *cd;
    usb_host_get_active_config_descriptor(s_dev, &cd);
    int off = 0;
    s_ep_in = s_ep_out = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cd;
    bool in_if0 = false;
    int cur_if = -1, cur_alt = 0, cur_class = 0;
    s_as_if = -1;
    s_os_if = -1;
    s_mb_if = -1;
    while ((d = usb_parse_next_descriptor(d, cd->wTotalLength, &off)) != NULL) {
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *id = (const void *)d;
            in_if0 = id->bInterfaceNumber == 0 && id->bAlternateSetting == 0;
            cur_if = id->bInterfaceNumber;
            cur_alt = id->bAlternateSetting;
            cur_class = id->bInterfaceClass;
        } else if (cur_class == 0xFF && cur_alt == 0 && s_mb_if < 0 &&
                   d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ed = (const void *)d;
            if ((ed->bmAttributes & 3) == USB_BM_ATTRIBUTES_XFER_BULK && (ed->bEndpointAddress & 0x80)) {
                s_mb_if = cur_if;
                s_ep_mb = ed->bEndpointAddress;
            }
        } else if (!in_if0 && cur_alt > 0 && s_os_if < 0 && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT &&
                   (((const usb_ep_desc_t *)d)->bmAttributes & 3) == USB_BM_ATTRIBUTES_XFER_ISOC &&
                   !(((const usb_ep_desc_t *)d)->bEndpointAddress & 0x80)) {
            const usb_ep_desc_t *ed = (const void *)d; /* the sound card's OUT: head mic to the transmitter */
            s_os_if = cur_if;
            s_os_alt = cur_alt;
            s_ep_talk = ed->bEndpointAddress;
            s_talk_mps = ed->wMaxPacketSize & 0x7FF;
        } else if (!in_if0 && cur_alt > 0 && s_as_if < 0 && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ed = (const void *)d;
            if ((ed->bmAttributes & 3) == USB_BM_ATTRIBUTES_XFER_ISOC && (ed->bEndpointAddress & 0x80)) {
                s_as_if = cur_if;
                s_as_alt = cur_alt;
                s_ep_audio = ed->bEndpointAddress;
                s_audio_mps = ed->wMaxPacketSize & 0x7FF;
            }
        } else if (in_if0 && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ed = (const void *)d;
            if ((ed->bmAttributes & 3) == USB_BM_ATTRIBUTES_XFER_INT) {
                if (ed->bEndpointAddress & 0x80) { s_ep_in = ed->bEndpointAddress; s_hid_interval = ed->bInterval; }
                else s_ep_out = ed->bEndpointAddress;
            }
        }
    }
    ESP_LOGI(TAG, "config %u bytes, %d interfaces; HID IN 0x%02X OUT 0x%02X; mirror bulk %s 0x%02X (if %d)",
             cd->wTotalLength, cd->bNumInterfaces, s_ep_in, s_ep_out, s_mb_if >= 0 ? "IN" : "none", s_ep_mb, s_mb_if);
    if (!s_ep_in || usb_host_interface_claim(s_client, s_dev, 0, 0) != ESP_OK) {
        set_status("RM-08 found, but its HID interface could not be claimed");
        usb_host_device_close(s_client, s_dev);
        s_dev = NULL;
        return false;
    }
    s_out->device_handle = s_dev;
    s_out->bEndpointAddress = s_ep_out; /* 0: no OUT endpoint, reports go by SET_REPORT */
    s_out->callback = out_cb;
    xQueueReset(s_rx);
    xQueueReset(s_mb_q);
    s_mb_gen++;
    s_mb_nparked = 0;
    s_mb_recovering = false;
    if (s_mb_if >= 0) {
        esp_err_t e = usb_host_interface_claim(s_client, s_dev, s_mb_if, 0);
        ESP_LOGI(TAG, "mirror bulk interface %d claim: %s", s_mb_if, esp_err_to_name(e));
        if (e != ESP_OK) s_mb_if = -1;
    }
    s_open = true;
    for (int i = 0; i < HID_INS; i++) {
        s_ins[i]->device_handle = s_dev;
        s_ins[i]->bEndpointAddress = s_ep_in;
        s_ins[i]->num_bytes = REPORT;
        s_ins[i]->callback = in_cb;
        if (usb_host_transfer_submit(s_ins[i]) != ESP_OK) s_resubmit_fail++;
    }
    for (int i = 0; s_mb_if >= 0 && i < MB_XFERS; i++) {
        s_mb[i]->device_handle = s_dev;
        s_mb[i]->bEndpointAddress = s_ep_mb;
        s_mb[i]->callback = mb_cb;
        s_mb[i]->context = (void *)s_mb_gen;
        mb_submit(s_mb[i]);
    }
    if (s_mb_if >= 0) ESP_LOGI(TAG, "bulk: %d transfers of %d bytes submitted on 0x%02X (%u errors)", MB_XFERS, MB_SIZE,
                               s_ep_mb, s_mb_submit_err);
    /* the sound card: the client task opens it if radio audio is on */
    return true;
}

/* ---- the screen mirror (port of tools/rm08_screen.py's Decoder) ---- */

static uint16_t s_cache[64], s_last;
void radio_usb_stats(char *out, size_t n);
static int s_wx0, s_wy0, s_wx1, s_wy1, s_x, s_y;
static uint8_t s_op[9];
static int s_opn;
static bool s_synced;
static int s_hunt, s_syncs;
static int64_t s_trace_t0; /* a repaint being timed (debug bulk): each SYNC logged */
static uint32_t s_trace_b0;
static int s_trace_n;
static void trace_sync(void);
/* What changed since the last draw to the panel: the rect being grown (s_dx0 < 0: none), closed into a short list
 * at each WINDOW op, so two far-apart changes (a meter and the clock) are drawn as two small areas, not one big one.
 * Pixels written with the colour they already had are not changes (a repaint of an unchanged screen draws nothing). */
static int s_dx0, s_dy0, s_dx1, s_dy1;
typedef struct { short x0, y0, x1, y1; } rect_t;
#define RECTS 8
static rect_t s_rects[RECTS];
static int s_nrects;
static unsigned s_draw_px; /* panel-side pixels drawn (mirror pixels), for the stats */
static const uint8_t SYNC[4] = {0xC2, 'S', 'Y', 'N'};

static int chash(uint16_t c) { return ((c >> 11) * 3 + ((c >> 5) & 63) * 5 + (c & 31) * 7) & 63; }

static void mark_span(int x0, int x1, int y) {
    if (s_dx0 < 0) { s_dx0 = x0; s_dx1 = x1; s_dy0 = s_dy1 = y; return; }
    if (x0 < s_dx0) s_dx0 = x0;
    if (x1 > s_dx1) s_dx1 = x1;
    if (y < s_dy0) s_dy0 = y;
    if (y > s_dy1) s_dy1 = y;
}

static int area(rect_t r) { return (r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1); }
static rect_t join(rect_t a, rect_t b) {
    return (rect_t){a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1,
                    a.y1 > b.y1 ? a.y1 : b.y1};
}

/* the rect being grown goes to the list: joined to one it's near (joining costs little), else a new entry, else
 * joined to whichever grows least */
static void add_rect(rect_t *list, int *n, rect_t r) {
    for (;;) {
        int best = -1, cost = 0;
        for (int i = 0; i < *n; i++) {
            int c = area(join(list[i], r)) - area(list[i]) - area(r);
            if (best < 0 || c < cost) { best = i; cost = c; }
        }
        if (best >= 0 && (cost <= 2048 || *n == RECTS)) {
            r = join(list[best], r); /* joined: it may now be near another, so look again */
            list[best] = list[--*n];
            continue;
        }
        list[(*n)++] = r;
        return;
    }
}

static void close_rect(void) {
    if (s_dx0 < 0) return;
    rect_t r = {s_dx0, s_dy0, s_dx1, s_dy1};
    s_dx0 = -1;
    add_rect(s_rects, &s_nrects, r);
}

/* the web page's live view (web.c /screen): what changed since it last took, kept apart from the panel's */
static rect_t s_web_rects[RECTS];
static int s_web_nrects;
static portMUX_TYPE s_web_mux = portMUX_INITIALIZER_UNLOCKED;

int radio_mirror_take(radio_rect_t *out, int max, bool all) {
    int n = 0;
    taskENTER_CRITICAL(&s_web_mux);
    if (all) {
        s_web_nrects = 0;
        if (s_px) out[n++] = (radio_rect_t){0, 0, MW, MH};
    } else {
        for (int i = 0; i < s_web_nrects && n < max; i++) {
            rect_t r = s_web_rects[i];
            out[n++] = (radio_rect_t){r.x0, r.y0, r.x1 - r.x0 + 1, r.y1 - r.y0 + 1};
        }
        s_web_nrects = 0;
    }
    taskEXIT_CRITICAL(&s_web_mux);
    return n;
}

static bool dirty(void) { return s_dx0 >= 0 || s_nrects > 0; }

/* n pixels of c from the cursor, a row's span at a time */
static void put(uint16_t c, int n) {
    while (n > 0) {
        int span = s_wx1 - s_x + 1;
        if (span < 1) span = 1;
        if (span > n) span = n;
        if (s_y < MH && s_x < MW) {
            int x1 = s_x + span - 1;
            if (x1 >= MW) x1 = MW - 1;
            uint16_t *p = s_px + s_y * MW;
            int a = -1, b = -1;
            for (int x = s_x; x <= x1; x++) {
                if (p[x] != c) { p[x] = c; if (a < 0) a = x; b = x; }
            }
            if (a >= 0) mark_span(a, b, s_y);
        }
        n -= span;
        if (s_x + span - 1 >= s_wx1) { s_x = s_wx0; s_y = s_y >= s_wy1 ? s_wy0 : s_y + 1; }
        else s_x += span;
    }
    s_last = c;
}

static void resync(void) { s_synced = false; s_hunt = 0; s_opn = 0; }

static void trace_sync(void) {
    if (!s_trace_t0) return;
    int64_t dt = esp_timer_get_time() - s_trace_t0;
    if (dt > 5000000 || s_trace_n >= 40) { s_trace_t0 = 0; return; }
    s_trace_n++;
    ESP_LOGI(TAG, "repaint trace: SYNC %d at %.1f ms, %lu bulk bytes since the request", s_trace_n, dt / 1000.0,
             (unsigned long)(s_mb_bytes - s_trace_b0));
}

static void feed(const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (!s_synced) {
            s_hunt = b == SYNC[s_hunt] ? s_hunt + 1 : (b == SYNC[0]);
            if (s_hunt == 4) {
                s_synced = true; memset(s_cache, 0, sizeof s_cache); s_last = 0; s_opn = 0; s_syncs++;
                trace_sync();
            }
            continue;
        }
        s_op[s_opn++] = b;
        uint8_t k = s_op[0];
        int need = (k >= 0x80 && k <= 0xBF) ? 2 : k == 0xC0 ? 3 : k == 0xC1 ? 9 : k == 0xC2 ? 4 : 1;
        if (s_opn < need) continue;
        s_opn = 0;
        if (k <= 0x3F) put(s_cache[k], 1);
        else if (k <= 0x7F) put(s_last, (k & 0x3F) + 1);
        else if (k <= 0xBF) put(s_last, (((k & 0x3F) << 8) | s_op[1]) + 1);
        else if (k == 0xC0) {
            uint16_t c = s_op[1] | s_op[2] << 8;
            s_cache[chash(c)] = c;
            put(c, 1);
        } else if (k == 0xC1) {
            s_wx0 = s_op[1] | s_op[2] << 8; s_wy0 = s_op[3] | s_op[4] << 8;
            s_wx1 = s_op[5] | s_op[6] << 8; s_wy1 = s_op[7] | s_op[8] << 8;
            s_x = s_wx0; s_y = s_wy0;
            close_rect();
        } else if (!memcmp(s_op, SYNC, 4)) {
            memset(s_cache, 0, sizeof s_cache); s_last = 0; s_syncs++;
            trace_sync();
        } else resync();
    }
}

static volatile unsigned s_mirror_frame;
unsigned radio_mirror_frame(void) { return s_mirror_frame; }

void radio_mirror_redraw(void) { /* the UI, with the display locked */
    if (s_px && s_have_picture) display_blit_scaled(s_px, MW, 0, 0, MW, MH, MX, MY, SCALE);
}

static void flush_dirty(void) {
    close_rect();
    if (!s_nrects) return;
    display_lock();
    if (ui_main_page()) /* on another page: the whole mirror is drawn again on the way back */
        for (int i = 0; i < s_nrects; i++) {
            rect_t r = s_rects[i];
            display_blit_scaled(s_px, MW, r.x0, r.y0, r.x1 - r.x0 + 1, r.y1 - r.y0 + 1, MX, MY, SCALE);
            s_draw_px += area(r);
        }
    taskENTER_CRITICAL(&s_web_mux);
    for (int i = 0; i < s_nrects; i++) add_rect(s_web_rects, &s_web_nrects, s_rects[i]);
    taskEXIT_CRITICAL(&s_web_mux);
    display_unlock();
    if (s_lat_key && s_lat_bytes) {
        int64_t t = esp_timer_get_time();
        ESP_LOGI(TAG, "latency: key to first mirror bytes %.1f ms, to the panel drawn %.1f ms (%d areas)",
                 (s_lat_bytes - s_lat_key) / 1e3, (t - s_lat_key) / 1e3, s_nrects);
        s_lat_key = 0;
    }
    s_nrects = 0;
    s_have_picture = true;
    s_mirror_frame++;
}

/* ---- Ferrite's link over the console reports (ferrite_core::link; tools/ferrite_link.py) ----
 * Frames: COBS(type, seq, payload, CRC-16/CCITT-FALSE LE) then 0x00. We send HELLO, SUBSCRIBE, STATE and CMD "get 0 7 1"
 * (reads),
 * KEY for the face and mic keys and the knob, SLOT for a slot's frequency, mode and the active slot (CAT), and
 * remote PTT (LINK-20, KEY 0x80) only from ptt_step(): keyed only while someone holds it (refreshed), with a
 * keepalive each second, at most PTT_MAX_US, and only while the radio says Dry TX unless "ptt_rf" is set (Dec 10,
 * 2026: the user approved remote transmit; Dec 15: real RF is a setting, Remote on the panel, off by default). */

#define LINK_HELLO 0x01
#define LINK_KEY 0x30
#define KEY_SHORT 2
#define KEY_LONG 3
#define KEY_KNOB 0x81
#define KEY_PTT 0x80
#define PTT_OFF 0
#define PTT_ON 1
#define PTT_ALIVE 2
#define PTT_SLOT_ACTIVE 0xFF
#define LINK_SLOT 0x16
/* SPEAKER: empty reads; 01 the radio's speaker off, 00 on (not saved; clears with the session). It has moved twice:
 * 0x38 before Ferrite 0.9.12, 0x39 from 0.9.12 (0x38 became FIXED_POS), 0x3A from 0.9.15 (0x39 became ACARS).
 * Chosen from HELLO's version, never sent before it. The speaker state comes from SPEAKER's answer, not STATE's
 * flags (where SPEAKER_OFF also moved, 64 -> 128 in 0.9.15: 64 is ACARS there). */
#define LINK_SPEAKER_0_9_0 0x38
#define LINK_SPEAKER_0_9_12 0x39
#define LINK_SPEAKER_0_9_15 0x3A
static volatile uint8_t s_spk_type; /* 0 until HELLO's version is known */
static char s_fw_version[24];
static volatile bool s_fw_old; /* HELLO said older than RADIO_MIN_FW (cleared each session) */
#define SLOT_FREQ 1
#define SLOT_MODE 2
#define SLOT_POWER 4 /* u8: 0 low, 1 mid, 2 high (the radio refuses what the band doesn't allow, TX-36) */
#define SLOT_VFO 32
#define SLOT_ACTIVE 64
static bool s_ptt_ok; /* set only around ptt_step()'s sends */
static volatile bool s_spk_off_want;
static volatile int s_spk_off_radio = -1; /* the radio's last answer: 1 off, 0 on, -1 unknown */
static int64_t s_spk_sent;
static volatile int64_t s_ptt_until;  /* keyed while now < this (the holder refreshes it) */
static volatile bool s_ptt_keyed;     /* what we told the radio */
static int64_t s_ptt_since, s_ptt_alive;
static char s_ptt_why[64];
/* a refusal (the radio's or the time limit) holds until the holder lets go: no re-keying on each refresh */
static volatile int64_t s_ptt_blocked_until;

/* The face keys (—, BAND, PUSH, MENU, EXIT), and the hand mic's: P1/P2 (0, 1), V/M 2, A/B 3, the arrows (4, 5, 7, 8),
 * MENU 6, EXIT 9, the digits, * and # (10-21). Never PTT (24-26, and 0x80 remote PTT) nor the mic's APRS key (32:
 * held, it beacons). */
static const uint8_t ALLOWED_KEYS[] = {27, 28, 29, 30, 31, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
                                       10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
#define LINK_SUBSCRIBE 0x50 /* ferrite_core::link::msg (checked against head-core at start) */
#define LINK_EVENT 0x51
#define LINK_STATE 0x34
/* CMD (LINK-34): a terminal line run by the radio. Only the read of the radio's theme (0 7 1), so Touch can draw in
 * it: `get` only reads (the radio's cmd::writes). */
#define LINK_CMD 0x31
#define LINK_MORE 0x32
/* SCOPE (LINK-84, Ferrite after 0.9.18; ferrite#818): the radio's band scope opened, changed or closed from here and
 * its sweeps pushed to this session as EVENT kind 10. An older radio answers UnknownType. */
#define LINK_SCOPE 0x3C
#define SCOPE_STOP 0
#define SCOPE_START 1
#define EV_SCOPE 10
#define ST_UNKNOWN_TYPE 2
#define SCOPE_HEAD 13
static void scope_forget(void);
static const char THEME_GET[] = "get 0 7 1";
static volatile int s_radio_theme = -1; /* 0 dark, 1 daylight, 2 night red, 3 cyberpunk; -1 not known yet */
static bool s_theme_refused; /* the radio's build has no line commands (the RT-950 Pro over Bluetooth): not asked again */
#define SUB_UI 4
#define SUB_STATE 16
#define SUB_RENEW 1
#define EV_UI 4
#define EV_STATE 6
static bool s_lv_ok, s_st_ok;           /* the subscription's answer said yes / a record is held */
static volatile int64_t s_st_at;        /* when the radio last sent its state record */
static volatile int64_t s_subscribed;   /* when SUBSCRIBE last went (renewed every 5 s) */
static void subscribe(bool renew);
static SemaphoreHandle_t s_live_mx; /* head-core's lines: the session task writes, the UI task draws */
void radio_live_lock(void) { xSemaphoreTake(s_live_mx, portMAX_DELAY); }
void radio_live_unlock(void) { xSemaphoreGive(s_live_mx); }

static uint16_t s_con_seq;  /* console reports out, from 0 at the handshake */
static uint8_t s_link_seq;
static int64_t s_link_sent;
static uint8_t s_rxbuf[300];
static int s_rxn;
#define CMD_MAX 14
#define CMD_LINE_MAX 96
static QueueHandle_t s_keys; /* {type, len, payload[CMD_MAX]}: link frames asked for by the UI, web or CAT */

static uint16_t crc_ccitt(const uint8_t *p, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)*p++ << 8;
        for (int i = 0; i < 8; i++) c = c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}

static size_t cobs(const uint8_t *in, size_t n, uint8_t *out) {
    size_t o = 1, code_at = 0;
    uint8_t code = 1;
    for (size_t i = 0; i < n; i++) {
        if (in[i] == 0) { out[code_at] = code; code_at = o++; code = 1; }
        else {
            out[o++] = in[i];
            if (++code == 0xFF) { out[code_at] = code; code_at = o++; code = 1; }
        }
    }
    out[code_at] = code;
    return o;
}

/* The line commands the panel's pages send (Dec 22, 2026: the user approved slot, set, xb and dump from the head).
 * Whole words only, each checked: a slot's VFO settings (`slot A [vfo] [FREQ] [MODE] [POWER] [tone|rxtone|txtone T]
 * [offset N] [split F] [active]`), `xb`, `xb start`, `xb stop`, `dump`, `get PATH`, and `set PATH VALUE` on a
 * numeric path outside the ones that transmit by themselves or guard the radio: VOX (0 8 2), APRS mode, beacon and
 * digipeat (0 5 3, 0 5 6, 0 5 7), TX advanced (0 8 8: Extend TX, Dry TX) and the whole of 0 9 (keys and lock,
 * connections, PIN, region...). Never memory, PIN, txtest, reboot, bootloader, load, sat, ch, zone, preset. The radio
 * still refuses what it refuses (changes only on the radio, greyed, open on its menu). */
static bool cmd_word_in(const char *w, size_t n, const char *const *set) {
    for (; *set; set++)
        if (strlen(*set) == n && !strncasecmp(w, *set, n)) return true;
    return false;
}
static bool cmd_number(const char *w, size_t n, bool sign) {
    size_t i = 0, digits = 0, dots = 0;
    if (sign && n && (w[0] == '+' || w[0] == '-')) i++;
    for (; i < n; i++) {
        if (w[i] >= '0' && w[i] <= '9') digits++;
        else if (w[i] == '.' && !dots) dots++;
        else return false;
    }
    return digits > 0 && digits <= 9;
}
static bool cmd_tone(const char *w, size_t n) {
    if ((n == 3 && !strncasecmp(w, "off", 3))) return true;
    if (n == 5 && (w[0] == 'D' || w[0] == 'd') && (w[4] == 'N' || w[4] == 'n' || w[4] == 'I' || w[4] == 'i')) {
        for (int i = 1; i < 4; i++) if (w[i] < '0' || w[i] > '7') return false;
        return true;
    }
    return n <= 5 && cmd_number(w, n, false);
}
static bool cmd_allowed(const char *line, size_t n) {
    if (n == 0 || n > CMD_LINE_MAX) return false;
    for (size_t i = 0; i < n; i++) if (line[i] < ' ' || line[i] > '~') return false;
    const char *w[16];
    size_t wl[16], k = 0;
    for (size_t i = 0; i < n;) {
        while (i < n && line[i] == ' ') i++;
        if (i >= n) break;
        if (k == 16) return false;
        w[k] = line + i;
        while (i < n && line[i] != ' ') i++;
        wl[k] = line + i - w[k];
        k++;
    }
    if (!k) return false;
#define IS(j, s) (wl[j] == sizeof s - 1 && !strncasecmp(w[j], s, sizeof s - 1))
    if (IS(0, "dump")) return k == 1;
    if (IS(0, "xb")) return k == 1 || (k == 2 && (IS(1, "start") || IS(1, "stop")));
    if (IS(0, "get") || IS(0, "set") || IS(0, "choices")) {
        size_t j = 1;
        int path[6], np = 0;
        while (j < k && np < 6 && wl[j] <= 2 && cmd_number(w[j], wl[j], false) && !memchr(w[j], '.', wl[j])) {
            path[np++] = atoi(w[j]);
            j++;
        }
        if (np < 2 || path[0] != 0) return false; /* paths as the radio writes them: 0 7 1 */
        if (IS(0, "get") || IS(0, "choices")) return j == k && np <= 4; /* reads (the radio's cmd::writes) */
        if (j == k && np > 3) { j--; np--; } /* "set 0 8 3 8": the last number is the value */
        if (j == k) return false; /* set needs a value */
        if (path[1] == 9) return false;
        if (path[1] == 8 && np >= 3 && (path[2] == 2 || path[2] == 8)) return false;
        if (path[1] == 5 && np >= 3 && (path[2] == 3 || path[2] == 6 || path[2] == 7)) return false;
        return true;
    }
    if (!IS(0, "slot")) return false;
    if (k == 1) return true;
    if (wl[1] != 1 || ((w[1][0] | 0x20) < 'a' || (w[1][0] | 0x20) > 'c')) return false;
    static const char *const WORDS[] = {"vfo", "active", "fm", "nfm", "am", "nam", "wfm", "low", "mid", "high", NULL};
    static const char *const TONES[] = {"tone", "rxtone", "txtone", NULL};
    /* a VFO's step as the radio spells it (slot::STEPS, spaces dropped; ferrite#816) */
    static const char *const STEP_WORDS[] = {"10Hz", "50Hz", "100Hz", "500Hz", "1kHz", "2.5kHz", "5kHz", "6.25kHz",
                                             "8.33kHz", "10kHz", "12.5kHz", "25kHz", "50kHz", "100kHz", NULL};
    for (size_t j = 2; j < k; j++) {
        if (cmd_word_in(w[j], wl[j], WORDS)) continue;
        if (cmd_word_in(w[j], wl[j], TONES)) { if (++j >= k || !cmd_tone(w[j], wl[j])) return false; continue; }
        if (IS(j, "offset")) {
            if (++j >= k || !(IS(j, "off") || cmd_number(w[j], wl[j], true))) return false;
            continue;
        }
        if (IS(j, "split")) { if (++j >= k || !cmd_number(w[j], wl[j], false)) return false; continue; }
        if (IS(j, "sql")) { if (++j >= k || wl[j] != 1 || w[j][0] < '0' || w[j][0] > '9') return false; continue; }
        if (IS(j, "step")) { if (++j >= k || !cmd_word_in(w[j], wl[j], STEP_WORDS)) return false; continue; }
        if (cmd_number(w[j], wl[j], false)) continue; /* the frequency in MHz */
        return false;
    }
    return true;
#undef IS
}

static bool link_check(uint8_t type, const uint8_t *p, size_t n) {
    if (type == LINK_HELLO) return true;
    /* read only: Live View and the state record pushed to us, or the record asked for */
    if (type == LINK_SUBSCRIBE) return n <= 3 && (n == 0 || (p[0] & ~(SUB_UI | SUB_STATE)) == 0);
    if (type == LINK_STATE) return n == 0;
    if (type == LINK_CMD) return (n == sizeof THEME_GET - 1 && !memcmp(p, THEME_GET, n)) || cmd_allowed((const char *)p, n);
    if (type == LINK_MORE) return n == 0;
    /* the band scope (LINK-84): a read, STOP, or START with its centre, step and bars; it mutes no TX path */
    if (type == LINK_SCOPE) return n == 0 || (n == 1 && p[0] == SCOPE_STOP) || (n == 8 && p[0] == SCOPE_START);
    if (s_spk_type && type == s_spk_type) return n == 0 || (n == 1 && p[0] <= 1);
    if (type == LINK_SLOT) { /* a read, or the VFO's frequency and mode, the power, the active slot: nothing else */
        if (n < 1 || p[0] > 2) return false;
        if (n == 1) return true;
        uint8_t m = p[1];
        if (m & ~(SLOT_FREQ | SLOT_MODE | SLOT_POWER | SLOT_VFO | SLOT_ACTIVE)) return false;
        size_t at = 2 + (m & SLOT_FREQ ? 4 : 0); /* the fields in the mask's order: frequency, mode, power */
        if ((m & SLOT_MODE) && (n <= at || p[at++] > 2)) return false;
        if ((m & SLOT_POWER) && (n <= at || p[at++] > 2)) return false;
        return n == at;
    }
    if (type != LINK_KEY) return false;
    if (n >= 1 && p[0] == KEY_PTT) { /* remote PTT: from ptt_step() only */
        if (!s_ptt_ok) return false;
        return (n == 2 && (p[1] == PTT_OFF || p[1] == PTT_ALIVE)) || (n == 3 && p[1] == PTT_ON);
    }
    if (n != 2) return false;
    if (p[0] == KEY_KNOB) return (int8_t)p[1] >= -20 && (int8_t)p[1] <= 20;
    if (p[1] != KEY_SHORT && p[1] != KEY_LONG) return false;
    for (size_t i = 0; i < sizeof ALLOWED_KEYS; i++)
        if (p[0] == ALLOWED_KEYS[i]) return true;
    return false;
}

static bool console_send(const uint8_t *b, size_t n) {
    if (s_ble) return ble_link_write(b, n);
    bool ok = true;
    for (size_t i = 0; i < n && ok; i += 57) {
        size_t k = n - i < 57 ? n - i : 57;
        s_console_ok = true;
        ok = send(CMD_CONSOLE, s_con_seq++, b + i, k);
        s_console_ok = false;
    }
    return ok;
}

static bool link_send(uint8_t type, const uint8_t *p, size_t n) {
    if (!link_check(type, p, n)) {
        ESP_LOGE(TAG, "refusing link frame 0x%02X", type);
        return false;
    }
    uint8_t body[4 + CMD_LINE_MAX + 4], wire[sizeof body + sizeof body / 254 + 4];
    body[0] = type;
    body[1] = ++s_link_seq;
    memcpy(body + 2, p, n);
    uint16_t c = crc_ccitt(body, 2 + n);
    body[2 + n] = c;
    body[3 + n] = c >> 8;
    size_t w = 0;
    if (esp_timer_get_time() - s_link_sent > 5000000) wire[w++] = 0; /* a sync after quiet (TERM-2) */
    w += cobs(body, 4 + n, wire + w);
    wire[w++] = 0;
    s_link_sent = esp_timer_get_time();
    return console_send(wire, w);
}

static void link_open(void) {
    s_con_seq = 0;
    s_rxn = 0;
    const uint8_t open[] = {0x03, 0x00}; /* Ctrl-C closes a terminal; 0x00 gives the console to the link */
    console_send(open, sizeof open);
    vTaskDelay(pdMS_TO_TICKS(300));
    uint8_t hello[2 + 7 + 8] = {1 /* protocol */, 0 /* no compression */};
    memcpy(hello + 9, "rm08head", 8);
    s_link_sent = esp_timer_get_time();
    link_send(LINK_HELLO, hello, sizeof hello);
    vTaskDelay(pdMS_TO_TICKS(100));
    s_lv_ok = s_st_ok = false;
    s_spk_sent = 0;           /* the new session: the speaker setting again */
    s_spk_type = 0;           /* and its message type once HELLO says the version */
    s_fw_old = false;
    scope_forget();
    s_spk_off_radio = -1;
    radio_live_lock();
    hc_state_forget();
    radio_live_unlock();
    subscribe(false);
}

/* ---- Live View and the state record (LINK-46/47/48/67), decoded by rust/head-core ---- */
static volatile unsigned s_link_bad, s_lv_events, s_lv_resyncs, s_st_events;
static volatile bool s_lv_new;          /* a whole Live View state arrived: the UI draws it */

static void subscribe(bool renew) {
    /* Live View only: the radio rations events by bytes a second (Bluetooth's 200 B/s over USB, it seems), and
     * the state events (several a second) left nothing for it. The state record is asked for now and then instead. */
    /* Bluetooth (200 B/s for the events at 9600): the state events too, the UI no closer than 500 ms */
    uint8_t p[3] = {s_ble ? SUB_UI | SUB_STATE : SUB_UI, s_ble ? 5 : 2 /* 200 ms least gap */, renew ? SUB_RENEW : 0};
    if (!renew) { radio_live_lock(); hc_lv_reset(); radio_live_unlock(); }
    link_send(LINK_SUBSCRIBE, p, sizeof p);
    s_subscribed = esp_timer_get_time();
}

/* ---- the pages' line commands (LINK-34): one at a time, the whole answer gathered over MORE ---- */
#define UC_TEXT_MAX 16384
static struct {
    SemaphoreHandle_t mx;
    char want[CMD_LINE_MAX + 1], stop[24];
    int want_ticket, ticket, result; /* result: -1 running, 0 answered, 1 refused */
    bool running, wait_more;
    int64_t sent, more_at;
    char *text;
    size_t len;
} s_uc = {.result = 1};

int radio_cmd(const char *line, const char *stop_at) {
    if (!radio_connected() || !s_uc.mx || !cmd_allowed(line, strlen(line))) return 0;
    xSemaphoreTake(s_uc.mx, portMAX_DELAY);
    strlcpy(s_uc.want, line, sizeof s_uc.want);
    strlcpy(s_uc.stop, stop_at ? stop_at : "", sizeof s_uc.stop);
    int t = ++s_uc.want_ticket;
    xSemaphoreGive(s_uc.mx);
    return t;
}

int radio_cmd_result(int ticket, char *out, size_t cap) {
    if (!s_uc.mx) return RC_GONE;
    xSemaphoreTake(s_uc.mx, portMAX_DELAY);
    int r;
    if (ticket != s_uc.want_ticket) r = RC_GONE;           /* another command since */
    else if (ticket != s_uc.ticket || s_uc.result < 0) r = RC_PENDING;
    else {
        r = s_uc.result ? RC_REFUSED : RC_OK;
        if (out && cap) strlcpy(out, s_uc.text ? s_uc.text : "", cap);
    }
    xSemaphoreGive(s_uc.mx);
    return r;
}

static void ucmd_append(const uint8_t *p, int n) {
    if (!s_uc.text || n <= 0) return;
    if (s_uc.len + n > UC_TEXT_MAX - 1) n = UC_TEXT_MAX - 1 - s_uc.len;
    memcpy(s_uc.text + s_uc.len, p, n);
    s_uc.len += n;
    s_uc.text[s_uc.len] = 0;
}

static void ucmd_done(int result) {
    s_uc.result = result;
    s_uc.running = s_uc.wait_more = false;
}

/* CMD's or MORE's answer: status; answered: the "more" byte then text; refused: the reason */
static void ucmd_answer(uint8_t status, const uint8_t *pl, int pn) {
    xSemaphoreTake(s_uc.mx, portMAX_DELAY);
    if (status) { ucmd_append(pl + 1, pn - 1); if (!s_uc.len) ucmd_append((const uint8_t *)"refused", 7); ucmd_done(1); }
    else {
        bool more = pn >= 2 && pl[1];
        size_t before = s_uc.len;
        ucmd_append(pl + 2, pn - 2);
        bool stop = s_uc.stop[0] && strstr(s_uc.text + (before > 24 ? before - 24 : 0), s_uc.stop);
        if (!more || stop || s_uc.len >= UC_TEXT_MAX - 1) ucmd_done(0);
        else { s_uc.wait_more = true; s_uc.more_at = esp_timer_get_time() + (pn > 2 ? 0 : 100000); }
    }
    s_uc.sent = esp_timer_get_time();
    xSemaphoreGive(s_uc.mx);
}

/* from the session loops: start a wanted command, ask for more, give up after 6 s of silence. True: a command is
 * running (the theme read waits) */
static bool ucmd_step(int64_t now) {
    if (!s_uc.mx) return false;
    xSemaphoreTake(s_uc.mx, portMAX_DELAY);
    char line[CMD_LINE_MAX + 1] = "";
    bool more = false;
    if (s_uc.want_ticket != s_uc.ticket) { /* a new one ends whatever runs (the radio's rule too) */
        s_uc.ticket = s_uc.want_ticket;
        strlcpy(line, s_uc.want, sizeof line);
        s_uc.len = 0;
        if (s_uc.text) s_uc.text[0] = 0;
        s_uc.result = -1;
        s_uc.running = true;
        s_uc.wait_more = false;
        s_uc.sent = now;
    } else if (s_uc.running && s_uc.wait_more && now >= s_uc.more_at) {
        s_uc.wait_more = false;
        s_uc.sent = now;
        more = true;
    } else if (s_uc.running && now - s_uc.sent > 6000000) {
        s_uc.len = 0;
        ucmd_append((const uint8_t *)"no answer from the radio", 24);
        ucmd_done(1);
    }
    bool running = s_uc.running;
    xSemaphoreGive(s_uc.mx);
    if (line[0]) { ESP_LOGI(TAG, "line command \"%s\"", line); link_send(LINK_CMD, (const uint8_t *)line, strlen(line)); }
    else if (more) link_send(LINK_MORE, NULL, 0);
    return running;
}

/* ---- the band scope (LINK-84): one op at a time from the page, sent by the session loop; the head and sweeps ---- */
static SemaphoreHandle_t s_sc_mx;
static radio_scope_t s_sc;                 /* what the page reads (radio_scope_get) */
static uint8_t s_sc_join[RADIO_SCOPE_MAX]; /* a sweep's groups put together (240 bars whole come in two events) */
static int s_sc_got = -1, s_sc_count;      /* levels joined so far (-1: waiting for a first part), its count */
static volatile int s_sc_op = -1;          /* SCOPE_STOP, SCOPE_START, 2 read; -1 none */
static uint32_t s_sc_centre;
static uint16_t s_sc_step;
static uint8_t s_sc_bars;
static int64_t s_sc_sent;

static void scope_want(int op, uint32_t centre10, uint16_t step10, uint8_t bars) {
    if (!s_sc_mx) return;
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    s_sc_centre = centre10, s_sc_step = step10, s_sc_bars = bars;
    s_sc_op = op;
    xSemaphoreGive(s_sc_mx);
}
void radio_scope_start(uint32_t centre10, uint16_t step10, uint8_t bars) { scope_want(SCOPE_START, centre10, step10, bars); }
void radio_scope_stop(void) { scope_want(SCOPE_STOP, 0, 0, 0); }
void radio_scope_read(void) { if (s_sc_op < 0) scope_want(2, 0, 0, 0); }
bool radio_scope_get(radio_scope_t *out) {
    if (!s_sc_mx) return false;
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    *out = s_sc;
    xSemaphoreGive(s_sc_mx);
    return out->known;
}

/* a new session: nothing is known of the scope (the radio closes one we had when we went quiet) */
static void scope_forget(void) {
    if (!s_sc_mx) return;
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    unsigned seq = s_sc.seq;
    memset(&s_sc, 0, sizeof s_sc);
    s_sc.seq = seq + 1;
    s_sc_got = -1;
    s_sc_op = -1;
    xSemaphoreGive(s_sc_mx);
}

/* the head: flags, centre (u32, 10 Hz), step (u16, 10 Hz), bars, dwell (0.1 ms), listen (u32, 10 Hz); LE */
static void scope_head(const uint8_t *b) {
    s_sc.known = true;
    s_sc.flags = b[0];
    s_sc.centre10 = b[1] | b[2] << 8 | b[3] << 16 | (uint32_t)b[4] << 24;
    s_sc.step10 = b[5] | b[6] << 8;
    s_sc.bars = b[7];
    s_sc.dwell = b[8];
    s_sc.listen10 = b[9] | b[10] << 8 | b[11] << 16 | (uint32_t)b[12] << 24;
    s_sc.seq++;
}

/* SCOPE's answer: status, then the head; refused (Invalid): the reason as text */
static void scope_answer(uint8_t status, const uint8_t *pl, int pn) {
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    if (status == 0 && pn >= 1 + SCOPE_HEAD) { scope_head(pl + 1); s_sc.why[0] = 0; s_sc.unsupported = false; }
    else {
        if (status == ST_UNKNOWN_TYPE) {
            s_sc.unsupported = true;
            strlcpy(s_sc.why, "This radio's Ferrite has no band scope over the link (newer than 0.9.18)", sizeof s_sc.why);
        } else {
            int k = pn - 1 > (int)sizeof s_sc.why - 1 ? (int)sizeof s_sc.why - 1 : pn - 1;
            if (k > 0) { memcpy(s_sc.why, pl + 1, k); s_sc.why[k] = 0; }
            else snprintf(s_sc.why, sizeof s_sc.why, "refused (status %u)", status);
        }
        s_sc.refusals++;
        s_sc.seq++;
    }
    xSemaphoreGive(s_sc_mx);
}

/* EVENT kind 10: the head alone, or the head and part of a sweep: count, bars in a group, first group, levels */
static void scope_event(const uint8_t *b, int n) {
    if (n < SCOPE_HEAD) return;
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    scope_head(b);
    if (n >= SCOPE_HEAD + 3) {
        uint8_t count = b[13], per = b[14] ? b[14] : 1, first = b[15];
        const uint8_t *lv = b + 16;
        int k = n - 16;
        if (first == 0) { s_sc_got = 0; s_sc_count = count; }
        if (s_sc_got >= 0 && count == s_sc_count && first == s_sc_got) {
            if (s_sc_got + k > RADIO_SCOPE_MAX) k = RADIO_SCOPE_MAX - s_sc_got;
            memcpy(s_sc_join + s_sc_got, lv, k > 0 ? k : 0);
            s_sc_got += k > 0 ? k : 0;
            if (s_sc_got * per >= s_sc.bars) { /* whole */
                memcpy(s_sc.levels, s_sc_join, s_sc_got);
                s_sc.nlevels = s_sc_got;
                s_sc.per = per;
                s_sc.sweeps++;
                s_sc_got = -1;
            }
        } else s_sc_got = -1; /* its first part was lost: wait for the next sweep */
    }
    xSemaphoreGive(s_sc_mx);
}

/* from the session loops: the page's op, and a read every 4 s while the scope is ours (it closes 10 s after we go
 * quiet; SUBSCRIBE's renewals keep the session alive too) */
static void scope_step(int64_t now) {
    if (!s_sc_mx) return;
    uint8_t p[8];
    size_t n = 0;
    xSemaphoreTake(s_sc_mx, portMAX_DELAY);
    int op = s_sc_op;
    s_sc_op = -1;
    if (op == SCOPE_START) {
        p[0] = SCOPE_START;
        p[1] = s_sc_centre, p[2] = s_sc_centre >> 8, p[3] = s_sc_centre >> 16, p[4] = s_sc_centre >> 24;
        p[5] = s_sc_step, p[6] = s_sc_step >> 8, p[7] = s_sc_bars;
        n = 8;
    } else if (op == SCOPE_STOP) { p[0] = SCOPE_STOP; n = 1; }
    else if (op < 0 && !(s_sc.flags & RADIO_SCOPE_YOURS)) op = -2;
    else if (op < 0 && now - s_sc_sent < 4000000) op = -2;
    xSemaphoreGive(s_sc_mx);
    if (op == -2) return;
    s_sc_sent = now;
    if (op == SCOPE_START) ESP_LOGI(TAG, "scope start: centre %lu0 Hz, step %u0 Hz, %u bars", (unsigned long)s_sc_centre, s_sc_step, s_sc_bars);
    else if (op == SCOPE_STOP) ESP_LOGI(TAG, "scope stop");
    link_send(LINK_SCOPE, p, n);
}

/* one frame from the radio, CRC checked: type, seq, payload */
static void link_frame(const uint8_t *f, int n) {
    uint8_t type = f[0];
    const uint8_t *pl = f + 2;
    int pn = n - 2;
    if (type == LINK_EVENT && pn >= 1) {
        if (pl[0] == EV_UI) {
            s_lv_events++;
            radio_live_lock();
            int r = hc_lv_apply(pl + 1, pn - 1);
            radio_live_unlock();
            if (r == 0) s_lv_new = true;
            else if (r == 2) { s_lv_resyncs++; subscribe(false); }
        } else if (pl[0] == EV_SCOPE) {
            scope_event(pl + 1, pn - 1);
        } else if (pl[0] == EV_STATE) {
            s_st_events++;
            radio_live_lock();
            int ok = hc_state_merge(pl + 1, pn - 1);
            radio_live_unlock();
            if (ok) { s_st_ok = true; s_lv_new = true; s_st_at = esp_timer_get_time(); }
            else link_send(LINK_STATE, NULL, 0);
        }
        return;
    }
    if (pn < 1) return;
    uint8_t status = pl[0];
    if (type == (LINK_SUBSCRIBE | 0x80)) {
        s_lv_ok = status == 0 && pn >= 3 && pl[2] == hc_lv_dict_version();
        static bool said;
        if (!said || !s_lv_ok) {
            said = true;
            ESP_LOGI(TAG, "live view: subscribe answer %u, dictionary %u (we read %u)", status,
                                                pn >= 3 ? pl[2] : 0, hc_lv_dict_version());
        }
        return;
    }
    if (type == (LINK_STATE | 0x80)) {
        radio_live_lock();
        int ok = status == 0 && hc_state_set(pl + 1, pn - 1);
        radio_live_unlock();
        if (ok) { s_st_ok = true; s_lv_new = true; s_st_at = esp_timer_get_time(); }
        return;
    }
    if (type == (LINK_SCOPE | 0x80)) { if (s_sc_mx) scope_answer(status, pl, pn); return; }
    if ((type == (LINK_CMD | 0x80) || type == (LINK_MORE | 0x80)) && s_uc.running) { ucmd_answer(status, pl, pn); return; }
    if (type == (LINK_MORE | 0x80)) return;
    if (type == (LINK_CMD | 0x80)) { /* "0 7 1 Theme: Daylight" after the "more" byte */
        char t[64];
        int at = status == 0 ? 2 : 1; /* status, then (answered) the "more" byte, then the text */
        int k = pn - at > (int)sizeof t - 1 ? (int)sizeof t - 1 : pn - at;
        memcpy(t, pl + at, k > 0 ? k : 0);
        t[k > 0 ? k : 0] = 0;
        const char *v = status == 0 ? strstr(t, "Theme: ") : NULL;
        static const char *NAMES[] = {"Dark", "Daylight", "Night red", "Cyberpunk"};
        int th = -1;
        for (int i = 0; v && i < 4; i++)
            if (!strncmp(v + 7, NAMES[i], strlen(NAMES[i])) && (i != 0 || strncmp(v + 7, "Daylight", 8))) th = i;
        if (th >= 0 && th != s_radio_theme) ESP_LOGI(TAG, "radio theme %d (%s)", th, NAMES[th]);
        if (th >= 0) s_radio_theme = th;
        else {
            ESP_LOGW(TAG, "theme read: status %u \"%s\"", status, t);
            if (status && s_ble) s_theme_refused = true;
        }
        return;
    }
    if (type == (LINK_HELLO | 0x80) && status == 0 && pn >= 5) {
        /* status, protocol, two bytes, then the version text (a length byte and ASCII) */
        int vl = pl[4];
        if (vl > pn - 5) vl = pn - 5;
        if (vl > (int)sizeof s_fw_version - 1) vl = sizeof s_fw_version - 1;
        memcpy(s_fw_version, pl + 5, vl);
        s_fw_version[vl] = 0;
        int a = 0, b = 0, c = 0;
        const char *v = s_fw_version;
        while (*v && (*v < '0' || *v > '9')) v++;
        sscanf(v, "%d.%d.%d", &a, &b, &c);
        bool from_12 = a > 0 || b > 9 || (b == 9 && c >= 12), from_15 = a > 0 || b > 9 || (b == 9 && c >= 15);
        s_spk_type = from_15 ? LINK_SPEAKER_0_9_15 : from_12 ? LINK_SPEAKER_0_9_12 : LINK_SPEAKER_0_9_0;
        s_fw_old = a == 0 && (b < 9 || (b == 9 && c < 15)); /* RADIO_MIN_FW 0.9.15 */
        ESP_LOGI(TAG, "radio firmware \"%s\": speaker message 0x%02X", s_fw_version, s_spk_type);
    }
    if (s_spk_type && type == (s_spk_type | 0x80)) {
        if (status == 0 && pn >= 2) s_spk_off_radio = pl[1];
        else ESP_LOGW(TAG, "speaker: radio answered status %u", status);
        return;
    }
    if (type == (LINK_KEY | 0x80) && status && s_ptt_keyed) { /* the key-up refused (or ended): its reason */
        int k = pn - 1 > (int)sizeof s_ptt_why - 1 ? (int)sizeof s_ptt_why - 1 : pn - 1;
        memcpy(s_ptt_why, pl + 1, k > 0 ? k : 0);
        s_ptt_why[k > 0 ? k : 0] = 0;
        if (!s_ptt_why[0]) snprintf(s_ptt_why, sizeof s_ptt_why, "refused (status %u)", status);
        ESP_LOGW(TAG, "PTT: radio says %s", s_ptt_why);
        s_ptt_keyed = false;
        s_ptt_blocked_until = s_ptt_until + 1000000;
        s_ptt_until = 0;
        return;
    }
    if (type != (LINK_HELLO | 0x80) || status) ESP_LOGI(TAG, "link answer 0x%02X seq %u status %u (%d bytes)", type, f[1], status, pn - 1);
}

bool radio_live_take(void) { bool b = s_lv_new; s_lv_new = false; return b; }
void radio_live_untake(void) { s_lv_new = true; }
bool radio_live_ok(void) { return s_lv_ok; }

/* Console bytes from the radio: split into frames (COBS, 0x00 ends each). */
static void link_rx(const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) {
        if (p[i] != 0) {
            if (s_rxn < (int)sizeof s_rxbuf) s_rxbuf[s_rxn++] = p[i];
            continue;
        }
        if (s_rxn >= 2) {
            uint8_t f[300];
            int o = 0, k = 0;
            while (k < s_rxn) {
                int code = s_rxbuf[k];
                if (code == 0 || k + code > s_rxn) { o = -1; break; }
                memcpy(f + o, s_rxbuf + k + 1, code - 1);
                o += code - 1;
                k += code;
                if (code < 0xFF && k < s_rxn) f[o++] = 0;
            }
            if (o >= 4 && crc_ccitt(f, o - 2) == (f[o - 2] | f[o - 1] << 8)) link_frame(f, o - 2);
            else if (o > 0) s_link_bad++;
        }
        s_rxn = 0;
    }
}

bool radio_connected(void) { return (s_open || s_ble) && s_keys; }
bool radio_via_ble(void) { return s_ble; }

void radio_ble_rx(const uint8_t *p, size_t n) {
    if (s_ble_rx) xStreamBufferSend(s_ble_rx, p, n, 0);
}
int radio_theme(void) { return radio_connected() ? s_radio_theme : -1; }

static bool queue_frame(uint8_t type, const uint8_t *p, size_t n) {
    uint8_t k[2 + CMD_MAX] = {type, (uint8_t)n};
    if (!s_keys || n > CMD_MAX) return false;
    memcpy(k + 2, p, n);
    return xQueueSend(s_keys, k, 0) == pdTRUE;
}

void radio_key(int code, bool long_press) {
    uint8_t k[2] = {(uint8_t)code, long_press ? KEY_LONG : KEY_SHORT};
    queue_frame(LINK_KEY, k, 2);
}

void radio_knob(int steps) {
    uint8_t k[2] = {KEY_KNOB, (uint8_t)(int8_t)steps};
    queue_frame(LINK_KEY, k, 2);
}

/* ---- CAT: a slot's VFO frequency and mode, the active slot; the state record read back ---- */
static volatile int64_t s_state_fast; /* until then the state record is asked for every 300 ms, not 2 s */

bool radio_tune(int slot, uint32_t hz, int mode, bool make_active) {
    if (!radio_connected() || slot < 0 || slot > 2 || mode > 2) return false;
    uint8_t p[8] = {(uint8_t)slot, 0};
    size_t n = 2;
    if (hz) {
        uint32_t v = hz / 10;
        p[1] |= SLOT_VFO | SLOT_FREQ;
        memcpy(p + n, &v, 4);
        n += 4;
    }
    if (mode >= 0) { p[1] |= SLOT_MODE; p[n++] = (uint8_t)mode; }
    if (make_active) p[1] |= SLOT_ACTIVE;
    if (!p[1]) return true;
    s_state_fast = esp_timer_get_time() + 5000000;
    return queue_frame(LINK_SLOT, p, n);
}

/* only a record that is still the radio's word: none while Console holds the radio or the head waits after it (the
 * session asks for nothing then), nor one 12 s old (the radio stopped answering): the Touch view says it's waiting
 * instead of showing a transmission that ended long ago (Dec 16: "sticky on TX" after Console's relay) */
bool radio_set_power(int slot, int power) {
    if (!radio_connected() || slot < 0 || slot > 2 || power < 0 || power > 2) return false;
    uint8_t p[3] = {(uint8_t)slot, SLOT_POWER, (uint8_t)power};
    s_state_fast = esp_timer_get_time() + 5000000;
    return queue_frame(LINK_SLOT, p, sizeof p);
}

bool radio_state(hc_state_t *st) {
    int64_t now = esp_timer_get_time();
    s_state_fast = now + 5000000;
    if (!radio_connected() || s_bridge || s_bridge_want) return false;
    if (s_bridge_last && now - s_bridge_last < BRIDGE_HOLD_US) return false;
    if (now - s_st_at > 12000000) return false;
    radio_live_lock();
    int ok = hc_state_get(st);
    radio_live_unlock();
    return ok;
}

/* ---- the radio's own speaker: off from here (NVS head/rmute), sent again every 3 s (the radio clears it when the
 * link goes quiet for 10 s, or the session restarts) ---- */

void radio_speaker_off(bool off) {
    s_spk_off_want = off;
    s_spk_sent = 0; /* at once */
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "rmute", off); nvs_commit(h); nvs_close(h); }
}
bool radio_speaker_off_wanted(void) { return s_spk_off_want; }
int radio_speaker_off_state(void) { return s_open ? s_spk_off_radio : -1; }

static void speaker_step(int64_t now) {
    /* muted: every 3 s; on: once after a change (s_spk_sent 0), then left alone */
    if (s_spk_sent && (!s_spk_off_want || now - s_spk_sent < 3000000)) return;
    if (!s_spk_type) return; /* HELLO's version not in yet */
    uint8_t v = s_spk_off_want;
    link_send(s_spk_type, &v, 1);
    s_spk_sent = now;
}

/* ---- remote PTT (LINK-20) ---- */
#define PTT_MAX_US (180LL * 1000000) /* the longest transmission */
static bool s_ptt_rf; /* NVS "ptt_rf": real RF allowed (else only while the radio says Dry TX) */

bool radio_ptt(bool on, int hold_ms, char *why, size_t n) {
    if (!on) { s_ptt_until = 0; s_ptt_blocked_until = 0; return true; }
    if (!radio_connected()) { if (why) snprintf(why, n, "no radio"); return false; }
    hc_state_t st;
    radio_live_lock();
    int have = hc_state_get(&st);
    radio_live_unlock();
    if (!s_ptt_rf && !(have && (st.flags & HC_DRY))) {
        if (why) snprintf(why, n, "the radio isn't in Dry TX (real RF is off: Remote on the panel)");
        return false;
    }
    if (hold_ms < 100) hold_ms = 100;
    if (hold_ms > 3000) hold_ms = 3000;
    int64_t now = esp_timer_get_time();
    if (now < s_ptt_blocked_until) { /* refused while held: stays refused until released (or refreshes stop) */
        s_ptt_blocked_until = now + hold_ms * 1000LL + 1000000;
        if (why) snprintf(why, n, "%s", s_ptt_why);
        return false;
    }
    if (s_ptt_why[0] && !s_ptt_keyed && s_ptt_until && now > s_ptt_until) s_ptt_why[0] = 0;
    s_ptt_until = esp_timer_get_time() + hold_ms * 1000LL;
    return true;
}

bool radio_ptt_keyed(void) { return s_ptt_keyed; }
bool radio_ptt_rf(void) { return s_ptt_rf; }
bool radio_fw_too_old(void) { return s_fw_old; }
void radio_set_ptt_rf(bool on) {
    s_ptt_rf = on;
    if (!on) s_ptt_until = 0; /* a key-up under real RF ends when it's turned off */
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "ptt_rf", on);
    nvs_commit(h);
    nvs_close(h);
}
const char *radio_ptt_why(void) { return s_ptt_why; }

static void ptt_send(uint8_t action) {
    uint8_t p[3] = {KEY_PTT, action, PTT_SLOT_ACTIVE};
    s_ptt_ok = true;
    link_send(LINK_KEY, p, action == PTT_ON ? 3 : 2);
    s_ptt_ok = false;
}

/* the session's turn: key, keep alive, unkey */
static void ptt_step(int64_t now) {
    bool want = now < s_ptt_until;
    if (want && s_ptt_keyed && now - s_ptt_since > PTT_MAX_US) {
        snprintf(s_ptt_why, sizeof s_ptt_why, "transmit time limit (%lld s)", PTT_MAX_US / 1000000);
        s_ptt_blocked_until = s_ptt_until + 1000000;
        s_ptt_until = 0;
        want = false;
    }
    if (want && !s_ptt_keyed) {
        ptt_send(PTT_ON);
        s_ptt_keyed = true;
        s_ptt_since = s_ptt_alive = now;
        s_ptt_why[0] = 0;
        ESP_LOGW(TAG, "PTT: key up (remote)");
    } else if (want && now - s_ptt_alive > 1000000) {
        ptt_send(PTT_ALIVE);
        s_ptt_alive = now;
    } else if (!want && s_ptt_keyed) {
        ptt_send(PTT_OFF);
        s_ptt_keyed = false;
        ESP_LOGW(TAG, "PTT: unkey after %.1f s", (now - s_ptt_since) / 1e6);
    }
}

/* ---- the session ---- */

static void session(void) {
    uint8_t r[REPORT], cmd;
    uint16_t arg;
    const uint8_t *data;
    set_status("RM-08 connected: handshake");
    bool ferrite = false;
    for (int attempt = 0; attempt < 3 && !ferrite; attempt++) {
        if (!send(CMD_HANDSHAKE, 0, "PROGRAMC8000U", 13)) continue;
        int64_t end = esp_timer_get_time() + 1000000;
        while (esp_timer_get_time() < end && s_open) {
            if (xQueueReceive(s_rx, r, pdMS_TO_TICKS(100)) != pdTRUE) continue;
            int n = decode(r, &cmd, &arg, &data);
            if (n < 0 || cmd != CMD_HANDSHAKE) continue;
            char s[96];
            snprintf(s, sizeof s, "handshake answer: status 0x%02X, \"%.*s\"", arg, n, data);
            ESP_LOGI(TAG, "%s", s);
            if (arg == ACK && n == 7 && !memcmp(data, "FERRITE", 7)) ferrite = true;
            else if (arg == ACK && n == 0) set_status("RM-08 running stock firmware (no mirror)");
            break;
        }
    }
    if (!ferrite) {
        if (!strstr(s_status, "stock")) set_status("RM-08 connected, but no Ferrite handshake answer");
        while (s_open) vTaskDelay(pdMS_TO_TICKS(200));
        return;
    }
    set_status("RM-08 running Ferrite: asking for its screen");
    xQueueReset(s_keys);
    link_open();
    ui_main_changed();
    memset(s_px, 0, MW * MH * 2);
    s_have_picture = false;
    resync();
    s_dx0 = -1;
    s_nrects = 0;
    int syncs0 = s_syncs;
    bool first = true;
    int seq = -1;
    /* arg 3: the op stream on the bulk endpoint (Ferrite with the mirror interface); else 1 to start, 2 to keep on */
    bool bulk = s_mb_if >= 0;
    uint16_t arg_on = bulk ? 3 : 1, arg_keep = bulk ? 3 : 2;
    ESP_LOGI(TAG, "mirror over %s", bulk ? "the bulk endpoint" : "HID reports");
    s_mirror_mode = bulk ? MIRROR_BULK : MIRROR_HID;
    s_m_reports = s_m_lost = s_m_dups = s_m_restarts = 0;
    send(CMD_SCREEN, arg_on, NULL, 0);
    int64_t kept = esp_timer_get_time(), drawn = kept, started = kept;
    bool asking = true;
    unsigned reports = 0, dups = 0, lost = 0;
    bool status_asked = false; /* the bulk endpoint's GET_STATUS, 1 s after arg 3 */
    bool bulk_ok = false;      /* a SYNC came on the bulk endpoint */
    int bulk_tries = 0, bulk_syncs = s_syncs;
    int64_t bulk_at = esp_timer_get_time(), hid_since = bulk_at;
    int64_t restarted = 0, stats = kept;
    while (s_open) {
        if (s_bridge_want) { /* Console asks for the radio: stop the mirror and let go */
            send(CMD_SCREEN, 0, NULL, 0);
            break;
        }
        int64_t now = esp_timer_get_time();
        uint8_t k[2 + CMD_MAX];
        while (xQueueReceive(s_keys, k, 0) == pdTRUE) {
            if (k[0] == LINK_KEY) { s_lat_key = esp_timer_get_time(); s_lat_bytes = 0; }
            if (k[0] == LINK_KEY)
                ESP_LOGI(TAG, "key %d %s", k[2] == KEY_KNOB ? (int8_t)k[3] : k[2],
                         k[2] == KEY_KNOB ? "(knob)" : k[3] == KEY_LONG ? "long" : "short");
            else ESP_LOGI(TAG, "link 0x%02X (%u bytes)", k[0], k[1]);
            link_send(k[0], k + 2, k[1]);
        }
        ptt_step(now);
        if (s_subscribed) speaker_step(now);
        if (s_subscribed && now - s_subscribed > 5000000) subscribe(true); /* keeps the link and the events going */
        static int64_t asked_state;
        if (s_subscribed && now - asked_state > (now < s_state_fast ? 300000 : 2000000)) {
            link_send(LINK_STATE, NULL, 0);
            asked_state = now;
        }
        static int64_t asked_theme;
        if (ucmd_step(now)) asked_theme = now; /* a page's command runs: the theme read waits (a CMD ends it) */
        scope_step(now);
        if (s_subscribed && now - asked_theme > 3000000) { /* the radio's theme: Touch draws in it (0 7 1) */
            link_send(LINK_CMD, (const uint8_t *)THEME_GET, sizeof THEME_GET - 1);
            asked_theme = now;
        }
        if (s_dbg >= 0) {
            int w = s_dbg;
            s_dbg = -1;
            char u[220];
            radio_usb_stats(u, sizeof u);
            ESP_LOGI(TAG, "debug: sending %s (usb before: %s)", w == 0x100 ? "handshake" : "screen request", u);
            if (w == 0x100) send(CMD_HANDSHAKE, 0, "PROGRAMC8000U", 13);
            else if (w == 0x201) mb_status();
            else if (w == 0x200) {
                if (s_mb_if < 0) ESP_LOGW(TAG, "debug: no bulk interface");
                else {
                    s_mb_stay = true;
                    bulk = true;
                    s_mirror_mode = MIRROR_BULK;
                    arg_on = arg_keep = 3;
                    asking = true;
                    resync();
                    s_trace_t0 = esp_timer_get_time();
                    s_trace_b0 = s_mb_bytes;
                    s_trace_n = 0;
                    send(CMD_SCREEN, 3, NULL, 0);
                    kept = now;
                    mb_status();
                }
            } else {
                send(CMD_SCREEN, w, NULL, 0);
                if (w) { asking = true; seq = -1; bulk = false; s_mirror_mode = MIRROR_HID; arg_on = 1; arg_keep = 2; }
                else s_mirror_mode = MIRROR_OFF;
            }
        }
        if (asking && now - kept > 1000000) { send(CMD_SCREEN, arg_keep, NULL, 0); kept = now; }
        if (bulk && asking && !status_asked && now - started > 1000000) { mb_status(); status_asked = true; }
        /* Bulk confirmed by a SYNC on it. None within 2.5 s of an arg 3: stop and ask again (Dec 10: the first arg 3
         * after the radio's boot gets nothing on the endpoint, not halted; 0 then 3 brings it), twice; then the HID
         * reports, and bulk tried again every minute. */
        if (bulk && !bulk_ok && s_syncs > bulk_syncs) bulk_ok = true;
        if (s_mb_restart) { /* the endpoint was cleared: the radio waits for a start (Dec 10: 185 bytes, then none) */
            s_mb_restart = false;
            static int64_t rec[3];
            rec[0] = rec[1]; rec[1] = rec[2]; rec[2] = esp_timer_get_time();
            if (bulk && asking && rec[0] && rec[2] - rec[0] < 10000000) {
                ESP_LOGW(TAG, "bulk endpoint failing (3 clears in 10 s): HID reports for a minute");
                rec[0] = rec[1] = rec[2] = 0;
                bulk = false;
                s_mirror_mode = MIRROR_HID;
                arg_on = 1;
                arg_keep = 2;
                send(CMD_SCREEN, 0, NULL, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
                mb_pump(false);
                resync();
                seq = -1;
                send(CMD_SCREEN, arg_on, NULL, 0);
                kept = hid_since = esp_timer_get_time();
            } else if (bulk && asking) {
                ESP_LOGI(TAG, "bulk endpoint cleared: restarting the mirror stream");
                send(CMD_SCREEN, 0, NULL, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
                mb_pump(false); /* whatever was in flight */
                resync();
                send(CMD_SCREEN, 3, NULL, 0);
                kept = esp_timer_get_time();
            }
        }
        if (bulk && asking && !bulk_ok && !s_mb_stay && now - bulk_at > 2500000) {
            if (bulk_tries < 2) {
                bulk_tries++;
                ESP_LOGW(TAG, "no mirror on the bulk endpoint after 2.5 s: stop and ask again (%d)", bulk_tries);
                send(CMD_SCREEN, 0, NULL, 0);
                vTaskDelay(pdMS_TO_TICKS(100));
                resync();
                send(CMD_SCREEN, 3, NULL, 0);
                bulk_at = kept = esp_timer_get_time();
                bulk_syncs = s_syncs;
            } else {
                ESP_LOGW(TAG, "no mirror on the bulk endpoint: asking for HID reports (bulk again in 60 s)");
                bulk = false;
                s_mirror_mode = MIRROR_HID;
                arg_on = 1;
                arg_keep = 2;
                resync();
                seq = -1;
                send(CMD_SCREEN, arg_on, NULL, 0);
                kept = started = hid_since = now;
            }
        }
        if (!bulk && asking && s_mb_if >= 0 && !first && now - hid_since > 60000000) {
            ESP_LOGI(TAG, "trying the bulk endpoint again");
            bulk = true;
            bulk_ok = false;
            bulk_tries = 0;
            s_mirror_mode = MIRROR_BULK;
            arg_on = arg_keep = 3;
            send(CMD_SCREEN, 0, NULL, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
            resync();
            send(CMD_SCREEN, 3, NULL, 0);
            bulk_at = kept = esp_timer_get_time();
            bulk_syncs = s_syncs;
        }
        if (mb_pump(asking && bulk) > 0) ui_activity();
        if (asking && first && (!bulk || bulk_tries >= 2) && now - started > 5000000 && s_syncs == syncs0) {
            /* no picture after 5 s: this radio build has no pixel mirror. Tell it to stop and keep the link quiet. */
            send(CMD_SCREEN, 0, NULL, 0);
            asking = false;
            s_mirror_mode = MIRROR_OFF;
            set_status("RM-08 running Ferrite (handshake OK); this build has no screen mirror");
        }
        if (xQueueReceive(s_rx, r, pdMS_TO_TICKS(bulk ? 1 : 10)) == pdTRUE) {
            int n = decode(r, &cmd, &arg, &data);
            ui_activity();
            if (n < 0) { ESP_LOGW(TAG, "bad report %02X %02X %02X", r[0], r[1], r[2]); continue; }
            if (cmd == CMD_CONSOLE) { link_rx(data, n); continue; }
            if (cmd != CMD_SCREEN) {
                ESP_LOGI(TAG, "report cmd 0x%02X arg 0x%04X, %d bytes: \"%.*s\"", cmd, arg, n, n > 20 ? 20 : n, data);
                continue;
            }
            if (reports + dups < 8) ESP_LOGI(TAG, "screen report arg %u, %d bytes", arg, n);
            if (!asking) continue;
            if (arg == seq) { dups++; s_m_dups = dups; continue; } /* the same report again: already drawn */
            reports++;
            s_m_reports = reports;
            if (seq >= 0 && arg != ((seq + 1) & 0xFFFF) && arg != 0) {
                lost++;
                s_m_lost = lost;
                resync();
                if (now - restarted > 500000) {
                    ESP_LOGW(TAG, "mirror report %d lost (got %u): starting over [%u lost, %u repeats so far]",
                             seq + 1, arg, lost, dups);
                    send(CMD_SCREEN, arg_on, NULL, 0);
                    restarted = now;
                    s_m_restarts++;
                }
            }
            if (arg == 0) resync();
            seq = arg;
            feed(data, n);
        }
        if (first && s_syncs > syncs0 && dirty()) { /* a picture has started: replace the splash */
            first = false;
            set_status(bulk ? "RM-08 running Ferrite: screen mirrored (bulk)" : "RM-08 running Ferrite: screen mirrored");
        }
        /* drawn as soon as the data pauses (nothing waiting from the radio), and at least every 30 ms while it
         * flows; never closer than 8 ms apart */
        int64_t t = esp_timer_get_time();
        bool idle = !uxQueueMessagesWaiting(s_mb_q) && !uxQueueMessagesWaiting(s_rx);
        if (!first && dirty() && t - drawn > 8000 && (idle || t - drawn > 30000)) {
            flush_dirty();
            drawn = esp_timer_get_time();
        }
        if (now - stats > 10000000) {
            char u[220];
            radio_usb_stats(u, sizeof u);
            static uint32_t mb0, in0;
            ESP_LOGI(TAG, "mirror (%s): %u reports, %u repeats, %u lost; %.1f KB/s bulk, %.1f KB/s HID; usb: %s",
                     bulk ? "bulk" : "HID", reports, dups, lost, (s_mb_bytes - mb0) / 1024.0 / ((now - stats) / 1e6),
                     (s_in_bytes - in0) / 1024.0 / ((now - stats) / 1e6), u);
            mb0 = s_mb_bytes;
            in0 = s_in_bytes;
            ESP_LOGI(TAG, "mirror drawing: %u frames, %u mirror pixels drawn", s_mirror_frame, s_draw_px);
            ESP_LOGI(TAG, "live view: %u events, %u resyncs, %u lines; state: %u events%s; bad frames %u", s_lv_events,
                     s_lv_resyncs, (unsigned)hc_lv_count(), s_st_events, s_st_ok ? "" : " (no record)", s_link_bad);
            stats = now;
        }

    }
    s_ptt_until = 0;
    if (s_ptt_keyed) { ptt_step(esp_timer_get_time()); } /* OFF while the radio is still there */
    s_ptt_keyed = false;
    s_lv_ok = false;
    s_subscribed = 0;
    s_mirror_mode = MIRROR_OFF;
    ESP_LOGI(TAG, "session ended: %u mirror reports, %u repeats, %u lost", reports, dups, lost);
}

/* TEST: the link over Bluetooth while it's connected and no RM-08 is on the USB */
static void ble_session(void) {
    set_status("radio over Bluetooth: opening the link");
    xQueueReset(s_keys);
    xStreamBufferReset(s_ble_rx);
    s_fw_version[0] = 0;
    s_link_sent = 0;
    s_theme_refused = false;
    s_ble = true;
    link_open();
    ui_main_changed();
    ui_request_page(1); /* the Touch view: there's no mirror over Bluetooth */
    int64_t asked_state = 0, asked_theme = 0, stats = esp_timer_get_time();
    bool named = false;
    while (ble_link_ready() && !s_open) {
        int64_t now = esp_timer_get_time();
        uint8_t k[2 + CMD_MAX];
        while (xQueueReceive(s_keys, k, 0) == pdTRUE) {
            if (k[0] == LINK_KEY)
                ESP_LOGI(TAG, "key %d %s (Bluetooth)", k[2] == KEY_KNOB ? (int8_t)k[3] : k[2],
                         k[2] == KEY_KNOB ? "(knob)" : k[3] == KEY_LONG ? "long" : "short");
            else ESP_LOGI(TAG, "link 0x%02X (%u bytes, Bluetooth)", k[0], k[1]);
            link_send(k[0], k + 2, k[1]);
        }
        ptt_step(now);
        if (s_subscribed && now - s_subscribed > 5000000) subscribe(true);
        /* the state events carry the changes; the whole record now and then, and quickly after a tune */
        if (s_subscribed && now - asked_state > (now < s_state_fast ? 1000000 : 10000000)) {
            link_send(LINK_STATE, NULL, 0);
            asked_state = now;
        }
        if (ucmd_step(now)) asked_theme = now;
        scope_step(now);
        if (s_subscribed && !s_theme_refused && now - asked_theme > 10000000) {
            link_send(LINK_CMD, (const uint8_t *)THEME_GET, sizeof THEME_GET - 1);
            asked_theme = now;
        }
        if (!named && s_fw_version[0]) {
            char st[96];
            snprintf(st, sizeof st, "Ferrite %s over Bluetooth", s_fw_version);
            set_status(st);
            named = true;
        }
        uint8_t b[128];
        size_t n = xStreamBufferReceive(s_ble_rx, b, sizeof b, pdMS_TO_TICKS(20));
        if (n) { link_rx(b, n); ui_activity(); }
        if (now - stats > 10000000) {
            ESP_LOGI(TAG, "Bluetooth link: live view %u events, %u resyncs; state %u events%s; bad frames %u",
                     s_lv_events, s_lv_resyncs, s_st_events, s_st_ok ? "" : " (no record)", s_link_bad);
            stats = now;
        }
    }
    s_ptt_until = 0;
    if (s_ptt_keyed) ptt_step(esp_timer_get_time()); /* OFF, if the link is still there */
    s_ptt_keyed = false;
    s_ble = false;
    s_lv_ok = false;
    s_st_ok = false;
    s_subscribed = 0;
    ui_main_changed();
    set_status(s_open ? "RM-08 on the USB" : "no radio (Bluetooth radio gone)");
    ESP_LOGI(TAG, "Bluetooth session ended");
}

static void client_task(void *arg) {
    usb_host_client_config_t cc = {.is_synchronous = false, .max_num_event_msg = 5,
                                   .async = {.client_event_callback = client_cb}};
    ESP_ERROR_CHECK(usb_host_client_register(&cc, &s_client));
    for (int i = 0; i < HID_INS; i++) usb_host_transfer_alloc(REPORT, 0, &s_ins[i]);
    for (int i = 0; i < MB_XFERS; i++) usb_host_transfer_alloc(MB_SIZE, 0, &s_mb[i]);
    usb_host_transfer_alloc(REPORT, 0, &s_out);
    usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + REPORT, 0, &s_ctrl_out);
    for (;;) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));
        if (s_gone) {
            s_gone = false;
            close_dev();
            if (s_upd_phase == UPD_FINISHING) upd(UPD_DONE);
            if (s_bridge) {
                s_bridge_last = esp_timer_get_time(); /* it restarts (an update): stay out of the way */
                web_bridge_device_gone();
            }
            set_status("radio unplugged");
            s_unplugged = true;
            s_have_picture = false;
            ui_main_changed();
        }
        bool want = s_open && s_audio_enabled && !s_bridge && !s_bridge_want && !strcmp(s_product, "Ferrite");
        static int64_t tried;
        if (want && !s_streaming && s_as_if >= 0 && esp_timer_get_time() - tried > 5000000) {
            tried = esp_timer_get_time(); /* a failed claim is tried again in 5 s, not every turn */
            audio_open();
        }
        else if (!want && s_streaming && s_open) audio_close();
        bool talk = s_open && !s_bridge && !s_bridge_want && s_os_if >= 0 && esp_timer_get_time() < s_talk_until;
        if (talk && !s_talking) talk_open();
        else if (!talk && s_talking && s_open) talk_close();
        if (s_new_addr) {
            uint8_t a = s_new_addr;
            s_new_addr = 0;
            open_dev(a);
        }
    }
}

/* Console holds the radio: its reports go to it as they are, until it lets go or the radio drops */
static void relay(void) {
    s_subscribed = 0;
    s_link_sent = 0; /* the head's link session is over: no hello from it */
    uint8_t r[REPORT];
    set_status("Ferrite Console has the radio (relay)");
    while (s_bridge && s_open) {
        mb_pump(false); /* Console reads the HID reports only */
        if (xQueueReceive(s_rx, r, pdMS_TO_TICKS(50)) == pdTRUE) {
            ui_activity();
            s_bridge_in++;
            radio_bridge_rx_t rx = s_bridge_rx;
            if (rx) rx(r, REPORT);
        }
    }
}

static void session_task(void *arg) {
    bool told = false;
    for (;;) {
        if (s_unplugged) { s_unplugged = false; told = false; }
        if (s_open && s_bridge_want && !s_bridge) {
            vTaskDelay(pdMS_TO_TICKS(150)); /* the last mirror reports in flight */
            xQueueReset(s_rx);
            s_bridge = true;
            s_bridge_want = false;
        }
        if (s_open && s_bridge) {
            relay();
            told = false;
        } else if (s_open && strcmp(s_product, "Ferrite") != 0) {
            /* the stock bootloader or stock firmware (product_is_bootloader()): the head never talks to it by itself */
            if (!told) {
                char st[112];
                snprintf(st, sizeof st, "RM-08 %s (%s): waiting for Console",
                         product_is_bootloader() ? "in its bootloader" : "on stock firmware", s_product);
                set_status(st);
                told = true;
            }
        } else if (s_open && s_bridge_last && esp_timer_get_time() - s_bridge_last < BRIDGE_HOLD_US) {
            if (!told) { set_status("RM-08: Console just let go; the head waits"); told = true; }
        } else if (s_open) {
            told = false;
            session();
        } else if (ble_link_ready()) {
            ble_session();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void radio_start(void) {
    s_live_mx = xSemaphoreCreateMutex();
    s_uc.mx = xSemaphoreCreateMutex();
    s_sc_mx = xSemaphoreCreateMutex();
    s_uc.text = heap_caps_calloc(1, UC_TEXT_MAX, MALLOC_CAP_SPIRAM);
    if (hc_msg_subscribe() != LINK_SUBSCRIBE || hc_msg_event() != LINK_EVENT || hc_msg_state() != LINK_STATE)
        ESP_LOGE(TAG, "link numbers differ from ferrite-core's: Live View off");
    s_px = heap_caps_calloc(MW * MH, 2, MALLOC_CAP_SPIRAM);
    s_rx = xQueueCreate(64, REPORT);
    s_mb_q = xQueueCreate(MB_XFERS, sizeof(usb_transfer_t *));
    s_talk_buf = xStreamBufferCreate(16000, TALK_PKT);
    s_keys = xQueueCreate(16, 2 + CMD_MAX);
    s_ble_rx = xStreamBufferCreate(2048, 1);
    s_out_done = xSemaphoreCreateBinary();
    nvs_handle_t h;
    uint8_t on = 0;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "audio", &on); nvs_close(h); }
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) {
        uint8_t rf = 0, rm = 0;
        nvs_get_u8(h, "ptt_rf", &rf);
        nvs_get_u8(h, "rmute", &rm);
        s_ptt_rf = rf;
        s_spk_off_want = rm;
        nvs_close(h);
    }
    s_audio_enabled = on;
    s_ctrl_done = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(lib_task, "usb_lib", 4096, NULL, 10, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    xTaskCreatePinnedToCore(client_task, "usb_client", 4096, NULL, 9, NULL, 0);
    xTaskCreatePinnedToCore(session_task, "radio", 6144, NULL, 5, NULL, 1);
}

void radio_stats(radio_stats_t *o) {
    *o = (radio_stats_t){
        .mirror = s_open ? s_mirror_mode : MIRROR_OFF, .hid_interval_ms = s_open ? s_hid_interval : 0,
        .ep_hid = s_ep_in, .ep_bulk = s_mb_if >= 0 ? s_ep_mb : 0, .hid_bytes = s_in_bytes, .bulk_bytes = s_mb_bytes,
        .hid_ok = s_in_ok, .hid_bad = s_in_bad, .bulk_xfers = s_mb_xfers, .bulk_bad = s_mb_bad,
        .reports = s_m_reports, .lost = s_m_lost, .repeats = s_m_dups, .restarts = s_m_restarts, .syncs = s_syncs,
        .frames = s_mirror_frame, .audio_packets = s_audio_ok, .audio_bad = s_audio_bad,
        .audio_markers = s_audio_mark_mid, .audio_streaming = s_streaming,
        .bulk_recoveries = s_mb_recoveries};
}

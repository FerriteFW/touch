#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "buttons.h"
#include "display.h"
#include "drive.h"
#include "touchview.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "radio.h"
#include "sdkconfig.h"
#include "live.h"
#include "health.h"
#include "net.h"
#include "nvs.h"
#include "settings.h"
#include "touch.h"
#include "web.h"
#include "wifi.h"

const char *head_coprocessor_version(void);
extern const uint8_t logo_anim_start[] asm("_binary_logo_anim_bin_start");

#define BG RGB565(0x0B, 0x0D, 0x10)
#define TEXT RGB565(0xF0, 0xF3, 0xF6)
#define SUB RGB565(0x9A, 0xA3, 0xAE)
#define DIM RGB565(0x5C, 0x66, 0x70)
#define BLUE RGB565(0x4D, 0xA3, 0xFF)
#define BLUE_HI RGB565(0x9F, 0xD0, 0xFF)
#define GOOD RGB565(0x4C, 0xC3, 0x8A)
#define WARN RGB565(0xE8, 0xB4, 0x4C)
#define TRACK RGB565(0x1B, 0x20, 0x27)

/* Pages: MAIN (splash, or the buttons and the radio's screen), INFO (settings and info), RELAY (Console has the
 * radio: its update's progress). Only the UI task draws pages; the radio draws the mirror on MAIN only. */
enum { PAGE_MAIN, PAGE_INFO, PAGE_RELAY, PAGE_DRIVE };
static int s_home = PAGE_MAIN; /* MAIN or DRIVE: where Settings and the relay page go back to (NVS "drive") */
static volatile int s_page = PAGE_MAIN;
static volatile bool s_main_dirty = true;
static volatile int64_t s_activity;

/* the radio area: the native view (live.c, from Live View) or the pixel mirror; a tap there swaps them */
static bool s_want_native = true;      /* the user's choice (NVS "head"/"native") */
static volatile bool s_native_shown;   /* what the area shows now */
static int64_t s_native_drawn;

void ui_activity(void) { s_activity = esp_timer_get_time(); }
bool ui_main_page(void) { return s_page == PAGE_MAIN && !s_main_dirty && !s_native_shown; }

static bool native_possible(void) {
    if (!s_want_native || !radio_connected() || !radio_live_ok()) return false;
    radio_live_lock();
    bool ok = live_can_show();
    radio_live_unlock();
    return ok;
}

static void draw_native(void) {
    radio_live_lock();
    int kind = tv_kind(true, false);
    if (kind == TV_HOME || kind == TV_ENTRY) { /* Home and entry as the Touch view draws them: one look */
        tv_in_t in = {.key_down = -1, .card_down = -1};
        tv_area_at(MIRROR_X, MIRROR_Y);
        tv_draw_area(&in, kind);
        tv_area_at(TV_AREA_X, TV_AREA_Y);
    } else live_draw();
    radio_live_unlock();
    s_native_drawn = esp_timer_get_time();
}

/* the area to what it should show now (display locked by the caller) */
static void area_update(bool force) {
    bool want = native_possible();
    if (want && (force || !s_native_shown)) {
        s_native_shown = true;
        draw_native();
    } else if (!want && (force || s_native_shown)) {
        s_native_shown = false;
        display_fill(MIRROR_X, MIRROR_Y, 640, 480, 0);
        radio_mirror_redraw();
    }
}
void ui_main_changed(void) { s_main_dirty = true; }
void ui_show_layout(void) { s_main_dirty = true; }

static void logo_frame(int f) {
    const uint16_t *px = (const uint16_t *)(logo_anim_start + f * LOGO_SIZE * LOGO_SIZE * 2);
    display_blit_scaled(px, LOGO_SIZE, 0, 0, LOGO_SIZE, LOGO_SIZE, LOGO_X, LOGO_Y, 1);
}

#define LONG_US 700000
#define KNOB_REPEAT_US 180000

static bool in(int x, int y, int bx, int by, int bw, int bh) { return x >= bx && x < bx + bw && y >= by && y < by + bh; }

/* the face buttons or the mic's keypad (the header's Radio | Mic switch; NVS "head"/"mic") */
static bool s_mic;
static const button_t *keys(void) { return s_mic ? MIC_BUTTONS : BUTTONS; }
static int n_keys(void) { return s_mic ? (int)N_MIC_BUTTONS : (int)N_BUTTONS; }

static int hit(int x, int y) {
    for (int i = 0; i < n_keys(); i++) {
        const button_t *b = &keys()[i];
        if (in(x, y, b->x, b->y, b->w, b->h)) return i;
    }
    return -1;
}

static void show(int i, bool down) {
    const button_t *b = &keys()[i];
    display_layout_rect(b->x, b->y, b->w, b->h, down);
}

/* the header's network icon: Ethernet when its cable is up with an address, else Wi-Fi by its signal, else none */
static int s_net_shown = -1;

static int net_icon(void) {
    char ip[20];
    net_ip_str(NET_ETH, ip, sizeof ip);
    if (eth_link_up() && ip[0]) { /* the activity light on while frames come in */
        static uint32_t last;
        uint32_t a = eth_activity();
        bool busy = a != last;
        last = a;
        return busy ? 10 : 9;
    }
    char ssid[34], wip[20];
    int rssi = 0;
    wifi_info(ssid, sizeof ssid, wip, sizeof wip, &rssi);
    if (!rssi || !wip[0]) return 4;
    return rssi > -55 ? 8 : rssi > -65 ? 7 : rssi > -75 ? 6 : 5;
}

static void draw_net(bool force) {
    int i = net_icon();
    if (!force && i == s_net_shown) return;
    s_net_shown = i;
    display_icon_at(i, NET_X, NET_Y);
}

/* ---- MAIN ---- */
/* the most important health alert, in the top bar left of the network icon (health.c) */
#define ALERT_X0 480
static char s_alert_shown[48] = "-";
static void draw_alert(bool force) {
    if (s_page == PAGE_DRIVE) return; /* the Touch view puts it in its header's status (touchview.c) */
    const char *a = health_alert();
    if (!force && !strcmp(a, s_alert_shown)) return;
    strlcpy(s_alert_shown, a, sizeof s_alert_shown);
    int y = LOGO_Y + 8, right = (s_page == PAGE_DRIVE ? TV_NIGHT_X : radio_connected() ? VIEW_ICON_X : NET_X) - 16;
    uint16_t bg = s_page == PAGE_DRIVE ? drive_bg() : BG;
    display_fill(ALERT_X0, y, right - ALERT_X0, FONT_H, bg);
    if (!a[0]) return;
    int w = display_text_width(a, 1);
    if (w > right - ALERT_X0) w = right - ALERT_X0;
    display_text(right - w, y, a, s_page == PAGE_DRIVE && drive_theme() != TV_DARK ? drive_colour(TV_C_TEXT) : WARN, bg, 1,
                 right - ALERT_X0);
}

static void draw_main(void) {
    display_lock();
    if (radio_connected()) {
        display_layout();
        s_native_shown = false;
        area_update(true);
    } else {
        s_native_shown = false;
        display_splash();
    }
    display_icon(0);
    draw_net(true);
    draw_alert(true);
    if (radio_connected()) drive_header_button(false);
    s_main_dirty = false;
    display_unlock();
}

/* ---- DRIVE: drive.c, under the head's header ---- */
static void draw_drive(void) {
    display_lock();
    drive_open();
    uint16_t bg = drive_bg();
    logo_frame(0);
    /* layout E (Dec 15): the logo and FERRITE, the status (touchview.c), the buttons; a rule under it all */
    display_text_f(FONT_MID, LOGO_X + LOGO_SIZE + 14, LOGO_Y - 2, "FERRITE", drive_colour(TV_C_TEXT), bg, 0);
    display_fill(0, TV_HEADER_LINE_Y, DISP_W, 1, drive_colour(TV_C_LINE));
    display_icon(0);
    draw_net(true);
    drive_draw_body();
    display_unlock();
}

static volatile int s_page_req = -1;
static volatile int s_night_req = -1;
void ui_request_night(bool on) { s_night_req = on; }
void ui_request_page(int drive) { s_page_req = drive ? PAGE_DRIVE : PAGE_MAIN; }
int ui_page_name(void) { return s_page == PAGE_DRIVE ? 1 : s_page == PAGE_INFO ? 2 : s_page == PAGE_RELAY ? 3 : 0; }

static void set_home(int page) {
    if (page == s_home) return;
    s_home = page;
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "drive", page == PAGE_DRIVE); nvs_commit(h); nvs_close(h); }
}

/* ---- INFO: settings.c ---- */
static void draw_info(void) {
    display_lock();
    settings_open();
    display_unlock();
}

/* ---- RELAY: Console has the radio ---- */
#define BAR_X 112
#define BAR_Y 360
#define BAR_W 800
#define BAR_H 28
static int s_relay_shown_phase = -1;
static unsigned s_relay_shown_done = ~0u;

static void center(int y, const char *s, uint16_t c, int scale) {
    display_fill(0, y, DISP_W, FONT_H * scale, BG);
    int w = display_text_width(s, scale);
    display_text((DISP_W - w) / 2, y, s, c, BG, scale, 0);
}

static void fill_relay(bool all) {
    radio_update_t u;
    radio_update_state(&u);
    char b[120];
    if (all || u.phase != s_relay_shown_phase) {
        const char *head, *sub = "";
        uint16_t hc = TEXT;
        switch (u.phase) {
        case UPD_ENTERING: head = "Updating the radio"; sub = "the radio restarts into its bootloader"; hc = BLUE_HI; break;
        case UPD_SENDING: head = "Updating the radio"; sub = "sending the new firmware: don't unplug or turn off"; hc = BLUE_HI; break;
        case UPD_FINISHING: head = "Updating the radio"; sub = "finishing: the radio restarts with its new firmware"; hc = BLUE_HI; break;
        case UPD_DONE: head = "Radio updated"; sub = "it restarts with the new firmware"; hc = GOOD; break;
        case UPD_STOPPED: head = "Update stopped"; sub = "Console let go: the radio waits in its bootloader; run the update again"; hc = WARN; break;
        default: head = "Ferrite Console has the radio"; sub = "the head steps aside until it lets go"; break;
        }
        center(200, head, hc, 2);
        center(290, sub, SUB, 1);
        display_fill(BAR_X, BAR_Y, BAR_W, BAR_H + 60, BG);
        s_relay_shown_phase = u.phase;
        s_relay_shown_done = ~0u;
    }
    if ((u.phase == UPD_SENDING || u.phase == UPD_FINISHING || u.phase == UPD_DONE) && u.total &&
        u.done != s_relay_shown_done) {
        unsigned d = u.phase == UPD_SENDING ? u.done : u.total;
        int fw = (int)((uint64_t)BAR_W * d / u.total);
        /* five times a second for the whole update: drawn in the back buffer and copied over in one go, so the count
         * doesn't blink (cleared, then written, straight on the screen being shown) */
        int ah = BAR_H + 16 + FONT_H;
        display_offscreen_begin();
        display_fill(0, BAR_Y, DISP_W, ah, BG);
        display_fill(BAR_X, BAR_Y, fw, BAR_H, u.phase == UPD_DONE ? GOOD : BLUE);
        display_fill(BAR_X + fw, BAR_Y, BAR_W - fw, BAR_H, TRACK);
        snprintf(b, sizeof b, "%u of %u packets  (%u%%)", d, u.total, d * 100 / u.total);
        center(BAR_Y + BAR_H + 16, b, SUB, 1);
        display_offscreen_end(0, BAR_Y, DISP_W, ah);
        s_relay_shown_done = u.done;
    }
    if (all || !(u.phase == UPD_SENDING || u.phase == UPD_FINISHING)) {
        const char *who = web_bridge_client();
        if (radio_bridge_active() && who[0]) snprintf(b, sizeof b, "Console at %s", who);
        else if (radio_bridge_active()) snprintf(b, sizeof b, "Console connected");
        else snprintf(b, sizeof b, "waiting for Console to connect again");
        center(500, b, DIM, 1);
    }
}

static void draw_relay(void) {
    display_lock();
    display_clear(BG);
    logo_frame(0);
    int x = display_text(LOGO_X + LOGO_SIZE + 14, LOGO_Y + 8, "FERRITE", TEXT, BG, 1, 0);
    display_text(x + 12, LOGO_Y + 8, "TOUCH", SUB, BG, 1, 0);
    s_relay_shown_phase = -1;
    fill_relay(true);
    display_unlock();
}

/* the relay page shows while Console holds the radio, and while an update it started is still going (the radio
 * restarts under it) or just ended */
static bool relay_wanted(void) {
    radio_update_t u;
    radio_update_state(&u);
    if (radio_bridge_active()) return true;
    if (u.phase == UPD_ENTERING || u.phase == UPD_SENDING || u.phase == UPD_FINISHING) return u.since_us < 60000000;
    if (u.phase == UPD_DONE || u.phase == UPD_STOPPED) return u.since_us < 15000000;
    return false;
}

static void go(int page) {
    s_page = page;
    int th = page == PAGE_DRIVE ? drive_theme() : TV_DARK;
    display_tint(th == TV_NIGHT ? TINT_NIGHT : th == TV_DAY ? TINT_DAY : th == TV_CYBER ? TINT_GROUND : TINT_OFF,
                 tv_bg(th));
    if (page == PAGE_MAIN) draw_main();
    else if (page == PAGE_DRIVE) draw_drive();
    else if (page == PAGE_INFO) draw_info();
    else draw_relay();
}

static void task(void *arg) {
    int held = -1;            /* a face button held (MAIN) */
    int tapped = -1;          /* 0: the top-right icon; 1: a touch on the settings page */
    int64_t t0 = 0, last_step = 0, last_info = 0, last_relay = 0;
    bool long_sent = false, was_touch = false;
    int frame = 0;
    int64_t last_frame = 0;
    if (s_page == PAGE_DRIVE) go(PAGE_DRIVE);
    for (;;) {
        int x, y;
        bool t = touch_read(&x, &y);
        int64_t now = esp_timer_get_time();

        /* page changes forced by the relay */
        bool rw = relay_wanted();
        if (rw && s_page != PAGE_RELAY) { if (held >= 0) show(held, false); held = -1; go(PAGE_RELAY); }
        else if (!rw && s_page == PAGE_RELAY) go(s_home);
        if (s_page_req >= 0 && s_page != PAGE_RELAY) {
            int p = s_page_req;
            s_page_req = -1;
            if (held >= 0) { show(held, false); held = -1; }
            set_home(p);
            drive_wake();
            go(p);
        }
        if (s_night_req >= 0) {
            drive_set_night(s_night_req);
            s_night_req = -1;
            if (s_page == PAGE_DRIVE) go(PAGE_DRIVE);
        }
        if (t) drive_wake();
        drive_brightness(now);
        if (s_page == PAGE_DRIVE && drive_theme_stale()) go(PAGE_DRIVE); /* the radio's theme changed */
        if (s_page == PAGE_DRIVE) {
            display_lock();
            drive_tick(now);
            display_unlock();
            /* its own touches (not one that began on the gear) */
            if (tapped != 0 && !(t && !was_touch && in(x, y, ICON_X - 12, ICON_Y - 12, ICON_W + 24, ICON_H + 24))) {
                display_lock();
                int r = drive_touch(t, x, y, t && !was_touch, now);
                display_unlock();
                if (r == DRIVE_LEAVE) { set_home(PAGE_MAIN); go(PAGE_MAIN); }
                else if (r == DRIVE_THEME) go(PAGE_DRIVE);
                if (r) { was_touch = t; vTaskDelay(pdMS_TO_TICKS(20)); continue; }
            }
        }
        if (s_page == PAGE_MAIN && s_main_dirty) draw_main();
        if (s_page == PAGE_MAIN && radio_connected()) {
            bool fresh = radio_live_take();
            display_lock();
            if (native_possible() != s_native_shown) area_update(false);
            else if (s_native_shown && fresh && now - s_native_drawn > 80000) draw_native();
            else if (s_native_shown && fresh) radio_live_untake(); /* drawn at the next turn */
            display_unlock();
        }

        if (s_page == PAGE_RELAY) {
            if (now - last_relay > 200000) { display_lock(); fill_relay(false); display_unlock(); last_relay = now; }
        } else if (t && !was_touch) { /* a new touch */
            if (in(x, y, ICON_X - 12, ICON_Y - 12, ICON_W + 24, ICON_H + 24)) {
                tapped = 0;
                display_icon(s_page == PAGE_INFO ? 3 : 1);
            } else if (s_page == PAGE_INFO) {
                tapped = 1;
                display_lock(); settings_press(x, y); display_unlock();
            } else if (s_page == PAGE_MAIN && radio_connected() && drive_header_hit(x, y)) {
                tapped = 2;
                display_lock(); drive_header_button(true); display_unlock();
            } else if (s_page == PAGE_MAIN && in(x, y, SWAP_X, SWAP_Y - 10, SWAP_W, SWAP_H + 20)) {
                bool mic = x >= SWAP_X + SWAP_W / 2;
                if (mic != s_mic) {
                    s_mic = mic;
                    nvs_handle_t h;
                    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) {
                        nvs_set_u8(h, "mic", s_mic);
                        nvs_commit(h);
                        nvs_close(h);
                    }
                    display_layout_set(s_mic);
                    if (radio_connected()) { /* only the left column and the switch change: the radio area stays */
                        display_lock();
                        display_layout_rect(0, 80, MIRROR_X - 10, DISP_H - 80, false);
                        display_layout_rect(SWAP_X, SWAP_Y, SWAP_W, SWAP_H, false);
                        display_unlock();
                    }
                }
            } else if (s_page == PAGE_MAIN && radio_connected() && in(x, y, MIRROR_X, MIRROR_Y, 640, 480)) {
                s_want_native = !s_want_native;
                nvs_handle_t h;
                if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) {
                    nvs_set_u8(h, "native", s_want_native);
                    nvs_commit(h);
                    nvs_close(h);
                }
                display_lock(); area_update(true); display_unlock();
            } else if (s_page == PAGE_MAIN) {
                int i = hit(x, y);
                if (i >= 0 && radio_connected()) {
                    held = i;
                    t0 = last_step = now;
                    long_sent = false;
                    show(i, true);
                    if (keys()[i].knob) radio_knob(keys()[i].code);
                }
            }
        } else if (t && held >= 0) {
            const button_t *b = &keys()[held];
            if (b->knob && now - last_step >= KNOB_REPEAT_US && now - t0 >= 2 * KNOB_REPEAT_US) {
                radio_knob(b->code);
                last_step = now;
            } else if (!b->knob && !long_sent && now - t0 >= LONG_US) {
                radio_key(b->code, true);
                long_sent = true;
            }
        } else if (!t && was_touch) { /* released */
            if (held >= 0) {
                const button_t *b = &keys()[held];
                if (!b->knob && !long_sent) radio_key(b->code, false);
                show(held, false);
                held = -1;
            }
            if (tapped == 0) go(s_page == PAGE_INFO ? s_home : PAGE_INFO);
            else if (tapped == 2) { set_home(PAGE_DRIVE); go(PAGE_DRIVE); }
            else if (tapped == 1) { display_lock(); settings_release(); display_unlock(); }
            tapped = -1;
        }
        was_touch = t;

        static int64_t last_net;
        if ((s_page == PAGE_MAIN || s_page == PAGE_DRIVE) && now - last_net > (s_net_shown >= 9 ? 120000 : 2000000)) { /* Ethernet: blinks */
            display_lock(); draw_net(false); display_unlock();
            last_net = now;
        }

        static int64_t last_health;
        if (now - last_health > 1000000) {
            health_tick();
            if (s_page == PAGE_MAIN || s_page == PAGE_DRIVE) { display_lock(); draw_alert(false); display_unlock(); }
            last_health = now;
        }

        if (s_page == PAGE_INFO && now - last_info > 1000000) {
            display_lock(); settings_tick(); display_unlock();
            last_info = now;
        }

        /* the logo's windings run round while data comes from the radio */
        if (s_page != PAGE_INFO && (radio_connected() || radio_bridge_active()) && now - s_activity < 400000) {
            if (now - last_frame >= 70000) {
                frame = frame % (LOGO_FRAMES - 1) + 1;
                display_lock(); logo_frame(frame); display_unlock();
                last_frame = now;
            }
        } else if (frame) {
            frame = 0;
            if (s_page != PAGE_MAIN || radio_connected()) { display_lock(); logo_frame(0); display_unlock(); }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void ui_start(void) {
    live_area(MIRROR_X, MIRROR_Y, 640, 480);
    nvs_handle_t h;
    uint8_t v = 1;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "native", &v); nvs_close(h); }
    s_want_native = v;
    uint8_t m = 0;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "mic", &m); nvs_close(h); }
    s_mic = m;
    display_layout_set(s_mic);
    uint8_t d = 0;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "drive", &d); nvs_close(h); }
    s_home = d ? PAGE_DRIVE : PAGE_MAIN;
    s_page = s_home;
    if (s_page == PAGE_DRIVE) s_main_dirty = false;
    drive_init();
    touch_start();
    audio_start(touch_i2c_bus());
    xTaskCreatePinnedToCore(task, "ui", 6144, NULL, 4, NULL, 1);
}

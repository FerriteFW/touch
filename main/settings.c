/* The settings and info page (the gear, top right): four tabs, About, Status (the radio link's counters), Connect (a QR code to the web page) and
 * Settings (Wi-Fi: join a network from a scan with an on-screen keyboard; Ethernet; DHCP or a static address for
 * each; brightness). Drawn here, in the UI task only, with the display locked by the caller. */
#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "buttons.h"
#include "display.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "lwip/inet.h"
#include "net.h"
#include "qrcode.h"
#include "access.h"
#include "cat.h"
#include "fwcheck.h"
#include "radio.h"
#include "sdkconfig.h"
#include "web.h"
#include "wifi.h"

static const char *TAG = "settings";
const char *head_coprocessor_version(void);

#define BG RGB565(0x0B, 0x0D, 0x10)
#define TEXT RGB565(0xF0, 0xF3, 0xF6)
#define SUB RGB565(0x9A, 0xA3, 0xAE)
#define DIM RGB565(0x7D, 0x87, 0x93)
#define BLUE RGB565(0x4D, 0xA3, 0xFF)
#define BLUE_HI RGB565(0x9F, 0xD0, 0xFF)
#define GOOD RGB565(0x4C, 0xC3, 0x8A)
#define WARN RGB565(0xE8, 0xB4, 0x4C)
#define FACE RGB565(0x1B, 0x20, 0x27)
#define EDGE RGB565(0x2C, 0x33, 0x3D)
#define PRESSED RGB565(0x1D, 0x35, 0x50)

enum { TAB_ABOUT, TAB_STATUS, TAB_CONNECT, TAB_SETTINGS, TAB_REMOTE, N_TABS };
enum { SUB_NONE, SUB_SCAN, SUB_KEYB, SUB_IP };
static int s_tab = TAB_ABOUT, s_sub = SUB_NONE;

/* ---- buttons: rebuilt with each draw, hit-tested on touch ---- */
typedef struct { short x, y, w, h; short id; char label[24]; bool on; } btn_t;
static btn_t s_btn[64];
static int s_nbtn, s_pressed = -1;

static void btn_draw(const btn_t *b, bool down) {
    uint16_t fill = down ? PRESSED : b->on ? RGB565(0x1F, 0x4B, 0x7A) : FACE;
    display_round_rect(b->x, b->y, b->w, b->h, 12, down || b->on ? BLUE : EDGE);
    display_round_rect(b->x + 2, b->y + 2, b->w - 4, b->h - 4, 10, fill);
    int tw = display_text_width(b->label, 1);
    display_text(b->x + (b->w - tw) / 2, b->y + (b->h - FONT_H) / 2, b->label, TEXT, fill, 1, b->w - 8);
}

static void btn(int id, int x, int y, int w, int h, const char *label, bool on) {
    if (s_nbtn >= (int)(sizeof s_btn / sizeof s_btn[0])) return;
    btn_t *b = &s_btn[s_nbtn++];
    *b = (btn_t){.x = x, .y = y, .w = w, .h = h, .id = id, .on = on};
    strlcpy(b->label, label, sizeof b->label);
    btn_draw(b, false);
}

static void text(int x, int y, const char *s, uint16_t c, int max_w) {
    display_text(x, y, s, c, BG, 1, max_w);
}

static void clear_text(int x, int y, int w) { display_fill(x, y, w, FONT_H, BG); }

/* ---- the frame: header, tabs ---- */
#define CONTENT_Y 168
static void header(void) {
    display_clear(BG);
    extern const uint8_t logo_anim_start[] asm("_binary_logo_anim_bin_start");
    display_blit_scaled((const uint16_t *)logo_anim_start, LOGO_SIZE, 0, 0, LOGO_SIZE, LOGO_SIZE, LOGO_X, LOGO_Y, 1);
    int x = display_text(LOGO_X + LOGO_SIZE + 14, LOGO_Y + 8, "FERRITE", TEXT, BG, 1, 0);
    display_text(x + 12, LOGO_Y + 8, "TOUCH", SUB, BG, 1, 0);
    display_icon(2);
}

enum { B_TAB0 = 1, B_TAB1, B_TAB2, B_JOIN, B_W_DHCP, B_W_STATIC, B_W_EDIT, B_E_DHCP, B_E_STATIC, B_E_EDIT,
       B_BL_DOWN, B_BL_UP, B_RESCAN, B_BACK, B_NET0 = 20, B_KEY0 = 100, B_FIELD0 = 200, B_PAD0 = 220, B_SAVE = 240,
       B_CANCEL, B_JOINGO, B_SHIFT, B_SYM, B_BKSP, B_SPACE, B_AU_ON, B_AU_OFF, B_VOL_DOWN, B_VOL_UP, B_WIFI_ON, B_WIFI_OFF, B_SPK_ON, B_SPK_OFF, B_CODE_ON, B_CODE_OFF,
       B_RF_DRY, B_RF_ON, B_CAT_ON, B_CAT_OFF, B_TAB_FIRST = 300 };

static void tabs(void) {
    static const char *names[N_TABS] = {"About", "Status", "Connect", "Settings", "Remote"};
    for (int i = 0; i < N_TABS; i++) {
        int x = 24 + i * 172;
        btn(B_TAB_FIRST + i, x, 96, 160, 56, names[i], i == s_tab);
    }
}

/* ---- About ---- */
/* boards without Ethernet (BOARD_HAS_ETH 0: the Waveshare 7B, the CrowPanel) show no Ethernet row or buttons */
static const char *ABOUT[] = {"Wi-Fi",
#if BOARD_HAS_ETH
                              "Ethernet",
#endif
                              "Web page", "Panel firmware", "Running for", "Radio", "Console relay",
                              "Wi-Fi chip", "Hostname"};
#define AB_Y0 178
#define AB_DY 44
#define AB_VX 260

static void about_values(void) {
    char b[140], ssid[40], ip[20];
    int rssi;
    wifi_info(ssid, sizeof ssid, ip, sizeof ip, &rssi);
    int y = AB_Y0;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    if (rssi) snprintf(b, sizeof b, "%s   %s   %d dBm", ssid, ip, rssi);
    else snprintf(b, sizeof b, "%s   not connected", ssid[0] ? ssid : "no network set");
    text(AB_VX, y, b, rssi ? TEXT : WARN, DISP_W - AB_VX - 24);
    y += AB_DY;
    char eip[20];
    net_ip_str(NET_ETH, eip, sizeof eip);
#if BOARD_HAS_ETH
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    if (eth_link_up()) snprintf(b, sizeof b, "%s   %d Mbps", eip[0] ? eip : "no address yet", eth_speed_mbps());
    else snprintf(b, sizeof b, "no cable");
    text(AB_VX, y, b, eth_link_up() ? TEXT : SUB, 0);
    y += AB_DY;
#endif
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    snprintf(b, sizeof b, "http://%s/", eip[0] ? eip : rssi ? ip : CONFIG_RM08HEAD_HOSTNAME ".local");
    text(AB_VX, y, b, BLUE_HI, 0);
    y += AB_DY;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    { /* and the latest release, when the panel could read it (fwcheck.c) */
        const char *mine = esp_app_get_description()->version, *latest = fwcheck_latest();
        text(AB_VX, y, mine, TEXT, 0);
        int x = AB_VX + display_text_width(mine, 1);
        if (fwcheck_newer()) snprintf(b, sizeof b, "%s is out: update from the web page", latest);
        else if (latest[0] && strcmp(latest, mine)) snprintf(b, sizeof b, "latest release %s", latest);
        else if (latest[0]) snprintf(b, sizeof b, "the latest");
        else b[0] = 0;
        if (b[0]) text(x + 24, y, b, fwcheck_newer() ? WARN : SUB, DISP_W - x - 48);
    }
    y += AB_DY;
    int64_t up = esp_timer_get_time() / 1000000;
    if (up < 3600) snprintf(b, sizeof b, "%lld min %lld s", up / 60, up % 60);
    else if (up < 86400) snprintf(b, sizeof b, "%lld h %lld min", up / 3600, up / 60 % 60);
    else snprintf(b, sizeof b, "%lld days %lld h", up / 86400, up / 3600 % 24);
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    text(AB_VX, y, b, TEXT, 0);
    y += AB_DY;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    text(AB_VX, y, radio_status(), radio_connected() ? TEXT : SUB, DISP_W - AB_VX - 24);
    y += AB_DY;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    if (radio_bridge_active()) snprintf(b, sizeof b, "Console at %s has the radio", web_bridge_client());
    else snprintf(b, sizeof b, "idle");
    text(AB_VX, y, b, radio_bridge_active() ? BLUE_HI : SUB, 0);
    y += AB_DY;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    text(AB_VX, y, head_coprocessor_version(), SUB, 0);
    y += AB_DY;
    clear_text(AB_VX, y, DISP_W - AB_VX - 24);
    text(AB_VX, y, CONFIG_RM08HEAD_HOSTNAME ".local", SUB, 0);
}

static void about(void) {
    for (int i = 0; i < (int)(sizeof ABOUT / sizeof ABOUT[0]); i++) text(40, AB_Y0 + i * AB_DY, ABOUT[i], DIM, 0);
    about_values();
}

/* ---- Status: how the screen and sound come from the radio, and how well; refreshed once a second ---- */
static const char *STATUS[] = {"Screen link", "Screen data", "Screen errors", "HID reports", "Radio audio",
                               "Speaker buffer", "Network", "Memory free"};
static radio_stats_t s_st0;
static audio_counters_t s_au0;
static int64_t s_st_at;

static void kbs(char *b, size_t n, double bytes_per_s) {
    if (bytes_per_s >= 1024 * 1024) snprintf(b, n, "%.2f MB/s", bytes_per_s / 1048576.0);
    else snprintf(b, n, "%.1f KB/s", bytes_per_s / 1024.0);
}

static void status_values(void) {
    radio_stats_t st;
    audio_counters_t au;
    radio_stats(&st);
    audio_counters(&au);
    int64_t now = esp_timer_get_time();
    double dt = s_st_at ? (now - s_st_at) / 1e6 : 0;
    if (dt <= 0) dt = 1;
    bool have = s_st_at != 0;
    char b[160], r1[24], r2[24];
    int y = AB_Y0, w = DISP_W - AB_VX - 24;
    uint16_t c;

    /* the screen link: which USB path the mirror comes over */
    if (st.mirror == MIRROR_BULK) { snprintf(b, sizeof b, "USB bulk, endpoint 0x%02X", st.ep_bulk); c = GOOD; }
    else if (st.mirror == MIRROR_HID) {
        snprintf(b, sizeof b, "USB HID reports, endpoint 0x%02X%s", st.ep_hid,
                 st.ep_bulk ? "" : " (radio has no bulk channel)");
        c = BLUE_HI;
    } else if (radio_bridge_active()) { snprintf(b, sizeof b, "off: Console has the radio"); c = SUB; }
    else if (st.hid_interval_ms) { snprintf(b, sizeof b, "off (no mirror from this radio)"); c = WARN; }
    else { snprintf(b, sizeof b, "no radio"); c = SUB; }
    clear_text(AB_VX, y, w); text(AB_VX, y, b, c, w); y += AB_DY;

    /* the screen's data rate and redraws */
    uint32_t bytes = st.mirror == MIRROR_BULK ? st.bulk_bytes - s_st0.bulk_bytes : st.hid_bytes - s_st0.hid_bytes;
    uint32_t total = st.mirror == MIRROR_BULK ? st.bulk_bytes : st.hid_bytes;
    kbs(r1, sizeof r1, have ? bytes / dt : 0);
    snprintf(b, sizeof b, "%s   %.1f MB in all   %.0f redraws/s", r1, total / 1048576.0,
             have ? (st.frames - s_st0.frames) / dt : 0);
    clear_text(AB_VX, y, w); text(AB_VX, y, st.mirror ? b : "-", TEXT, w); y += AB_DY;

    if (st.mirror == MIRROR_BULK)
        snprintf(b, sizeof b, "%u bad transfers   %u restarts (SYNC)", st.bulk_bad, st.syncs);
    else
        snprintf(b, sizeof b, "%u lost   %u repeats   %u restarts", st.lost, st.repeats, st.restarts);
    c = (st.mirror == MIRROR_BULK ? st.bulk_bad : st.lost) ? WARN : TEXT;
    clear_text(AB_VX, y, w); text(AB_VX, y, st.mirror ? b : "-", c, w); y += AB_DY;

    /* the HID interface: keys, link, and the mirror in HID mode */
    kbs(r1, sizeof r1, have ? (st.hid_bytes - s_st0.hid_bytes) / dt : 0);
    if (st.hid_interval_ms)
        snprintf(b, sizeof b, "polled every %d ms   %s   %u in, %u bad", st.hid_interval_ms, r1, st.hid_ok, st.hid_bad);
    else snprintf(b, sizeof b, "-");
    clear_text(AB_VX, y, w); text(AB_VX, y, b, st.hid_bad ? WARN : TEXT, w); y += AB_DY;

    /* the radio's sound card and the speaker */
    kbs(r1, sizeof r1, have ? (au.in_bytes - s_au0.in_bytes) / dt : 0);
    if (!radio_audio_enabled()) snprintf(b, sizeof b, "off (Settings)");
    else if (!st.audio_streaming) snprintf(b, sizeof b, "on, not streaming");
    else snprintf(b, sizeof b, "%s of 31.3   %u packets, %u bad, %u markers removed", r1, st.audio_packets,
                  st.audio_bad, st.audio_markers);
    clear_text(AB_VX, y, w); text(AB_VX, y, b, st.audio_streaming ? TEXT : SUB, w); y += AB_DY;

    snprintf(b, sizeof b, "%u ms   %u underruns   steered -%u/+%u   peak %d", au.buffered / 32, au.underruns,
             au.steer_drop, au.steer_dup, au.peak);
    clear_text(AB_VX, y, w); text(AB_VX, y, st.audio_streaming ? b : "-", au.underruns ? WARN : TEXT, w); y += AB_DY;

    char ssid[40], ip[20];
    int rssi;
    wifi_info(ssid, sizeof ssid, ip, sizeof ip, &rssi);
    int k = 0;
    if (eth_link_up()) k += snprintf(b + k, sizeof b - k, "Ethernet %d Mbps   ", eth_speed_mbps());
    if (!wifi_enabled()) k += snprintf(b + k, sizeof b - k, "Wi-Fi off");
    else if (rssi) k += snprintf(b + k, sizeof b - k, "Wi-Fi %d dBm", rssi);
    else k += snprintf(b + k, sizeof b - k, "Wi-Fi not connected");
    clear_text(AB_VX, y, w); text(AB_VX, y, b, TEXT, w); y += AB_DY;

    snprintf(r1, sizeof r1, "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    snprintf(r2, sizeof r2, "%.1f MB", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1048576.0);
    snprintf(b, sizeof b, "internal %s   PSRAM %s", r1, r2);
    clear_text(AB_VX, y, w); text(AB_VX, y, b, TEXT, w);

    s_st0 = st;
    s_au0 = au;
    s_st_at = now;
}

static void status_tab(void) {
    for (int i = 0; i < (int)(sizeof STATUS / sizeof STATUS[0]); i++) text(40, AB_Y0 + i * AB_DY, STATUS[i], DIM, 0);
    s_st_at = 0; /* rates from the next second on */
    status_values();
}

/* ---- Connect: a QR code to the web page ---- */
static char s_qr_url[64];
static int s_qr_x, s_qr_y, s_qr_px;

static void qr_draw(esp_qrcode_handle_t q) {
    int n = esp_qrcode_get_size(q);
    int px = s_qr_px / (n + 8); /* 4 modules of quiet zone each side */
    int side = px * (n + 8);
    display_fill(s_qr_x, s_qr_y, side, side, RGB565(255, 255, 255));
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (esp_qrcode_get_module(q, x, y))
                display_fill(s_qr_x + (x + 4) * px, s_qr_y + (y + 4) * px, px, px, BG);
}

static void connect_values(bool all) {
    char wip[20], eip[20], ssid[40], b[100];
    int rssi;
    wifi_info(ssid, sizeof ssid, wip, sizeof wip, &rssi);
    if (!rssi) wip[0] = 0;
    net_ip_str(NET_ETH, eip, sizeof eip);
    char url[64];
    /* the QR carries the access code (after #: the browser keeps it, never sends it in the request) */
    const char *t = access_required() ? access_code() : "";
    if (eip[0]) snprintf(url, sizeof url, "http://%s/%s%s", eip, t[0] ? "#t=" : "", t);
    else if (wip[0]) snprintf(url, sizeof url, "http://%s/%s%s", wip, t[0] ? "#t=" : "", t);
    else url[0] = 0;
    if (!all && !strcmp(url, s_qr_url)) return;
    strlcpy(s_qr_url, url, sizeof s_qr_url);
    display_fill(0, CONTENT_Y, DISP_W, DISP_H - CONTENT_Y, BG);
    if (!url[0]) {
        text(40, CONTENT_Y + 40,
             BOARD_HAS_ETH ? "No network yet: join Wi-Fi in Settings, or plug in Ethernet." : "No network yet: join Wi-Fi in Settings.",
             WARN, 0);
        return;
    }
    s_qr_x = 40;
    s_qr_y = CONTENT_Y + 4;
    s_qr_px = 420;
    esp_qrcode_config_t qc = ESP_QRCODE_CONFIG_DEFAULT();
    qc.display_func = qr_draw;
    qc.max_qrcode_version = 10;
    qc.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
    esp_qrcode_generate(&qc, url);
    int x = 500, y = CONTENT_Y + 10;
    text(x, y, "Scan to open Ferrite Touch", TEXT, 0);
    y += 56;
    if (wip[0]) {
        text(x, y, "Wi-Fi", DIM, 0);
        snprintf(b, sizeof b, "http://%s/", wip);
        text(x + 120, y, b, BLUE_HI, 0);
        y += 46;
    }
    if (eip[0]) {
        text(x, y, "Ethernet", DIM, 0);
        snprintf(b, sizeof b, "http://%s/", eip);
        text(x + 120, y, b, BLUE_HI, 0);
        y += 46;
    }
    text(x, y, "Name", DIM, 0);
    text(x + 120, y, "http://" CONFIG_RM08HEAD_HOSTNAME ".local/", BLUE_HI, 0);
    y += 64;
    /* the access code: keys, transmit, settings and updates from the network need it (access.c) */
    text(x, y, "Access code", DIM, 0);
    text(x + 200, y, access_code(), access_required() ? TEXT : SUB, 0);
    y += 46;
    text(x, y, access_required() ? "Needed for keys, PTT and updates." : "Anyone on the network can use it.",
         access_required() ? SUB : WARN, 500);
    y += 50;
    btn(B_CODE_ON, x, y, 220, 52, "Code needed", access_required());
    btn(B_CODE_OFF, x + 236, y, 220, 52, "No code", !access_required());
}

/* ---- Settings ---- */
#define ST_TX 40
/* rows (y of their buttons; text sits 8 below) */
#define R_WIFI 200
#define R_WADDR 258
#define R_ELINK 364
#define R_EADDR 414
#define R_BL 478
#define R_AUDIO 538
#define BH 52

static void settings_values(void) {
    char b[120], ssid[40], ip[20];
    int rssi;
    wifi_info(ssid, sizeof ssid, ip, sizeof ip, &rssi);
    clear_text(ST_TX, R_WIFI + 8, 230);
    if (!wifi_running()) snprintf(b, sizeof b, "off");
    else if (rssi) snprintf(b, sizeof b, "%s  %d dBm", ssid, rssi);
    else snprintf(b, sizeof b, "%s  not connected", ssid[0] ? ssid : "no network set");
    text(ST_TX, R_WIFI + 8, b, !wifi_running() ? SUB : rssi ? TEXT : WARN, 230);
    net_cfg_t c;
    net_get_cfg(NET_WIFI, &c);
    clear_text(ST_TX, R_WADDR + 8, 470);
    snprintf(b, sizeof b, "%s   %s", c.static_ip ? "Static" : "DHCP", rssi ? ip : "-");
    text(ST_TX, R_WADDR + 8, b, TEXT, 470);
#if BOARD_HAS_ETH
    char eip[20];
    net_ip_str(NET_ETH, eip, sizeof eip);
    clear_text(ST_TX, R_ELINK + 8, 700);
    if (eth_link_up()) snprintf(b, sizeof b, "link up, %d Mbps", eth_speed_mbps());
    else snprintf(b, sizeof b, "no cable");
    text(ST_TX, R_ELINK + 8, b, eth_link_up() ? TEXT : SUB, 700);
    net_get_cfg(NET_ETH, &c);
    clear_text(ST_TX, R_EADDR + 8, 470);
    snprintf(b, sizeof b, "%s   %s", c.static_ip ? "Static" : "DHCP", eip[0] ? eip : "-");
    text(ST_TX, R_EADDR + 8, b, TEXT, 470);
#endif
    clear_text(500, R_BL + 8, 120);
    snprintf(b, sizeof b, "%d%%", display_backlight_get());
    text(500, R_BL + 8, b, TEXT, 0);
    clear_text(880, R_AUDIO + 8, 120);
    snprintf(b, sizeof b, "%d%%", audio_get_volume());
    text(880, R_AUDIO + 8, b, radio_audio_enabled() ? TEXT : SUB, 0);
}

static void settings_tab(void) {
    net_cfg_t w, e;
    net_get_cfg(NET_WIFI, &w);
    net_get_cfg(NET_ETH, &e);
    text(ST_TX, 166, "WI-FI", DIM, 0);
    btn(B_WIFI_ON, 520, R_WIFI, 120, BH, "On", wifi_enabled());
    btn(B_WIFI_OFF, 650, R_WIFI, 120, BH, "Off", !wifi_enabled());
    btn(B_JOIN, 780, R_WIFI, 220, BH, "Join a network", false);
    btn(B_W_DHCP, 520, R_WADDR, 120, BH, "DHCP", !w.static_ip);
    btn(B_W_STATIC, 650, R_WADDR, 120, BH, "Static", w.static_ip);
    btn(B_W_EDIT, 780, R_WADDR, 220, BH, "Set address", false);
#if BOARD_HAS_ETH
    text(ST_TX, 326, "ETHERNET", DIM, 0);
    btn(B_E_DHCP, 520, R_EADDR, 120, BH, "DHCP", !e.static_ip);
    btn(B_E_STATIC, 650, R_EADDR, 120, BH, "Static", e.static_ip);
    btn(B_E_EDIT, 780, R_EADDR, 220, BH, "Set address", false);
#else
    (void)e;
#endif
    text(ST_TX, R_BL + 8, "Brightness", DIM, 0);
    btn(B_BL_DOWN, 250, R_BL, 100, BH, "-", false);
    btn(B_BL_UP, 370, R_BL, 100, BH, "+", false);
    /* the radio's own speaker (the head can silence it; the sound still comes here) */
    text(520, R_BL + 8, "Radio speaker", DIM, 0);
    btn(B_SPK_ON, 750, R_BL, 100, BH, "On", !radio_speaker_off_wanted());
    btn(B_SPK_OFF, 870, R_BL, 100, BH, "Off", radio_speaker_off_wanted());
    text(ST_TX, R_AUDIO + 8, "Radio audio", DIM, 0);
    btn(B_AU_ON, 250, R_AUDIO, 100, BH, "On", radio_audio_enabled());
    btn(B_AU_OFF, 370, R_AUDIO, 100, BH, "Off", !radio_audio_enabled());
    text(520, R_AUDIO + 8, "Volume", DIM, 0);
    btn(B_VOL_DOWN, 630, R_AUDIO, 100, BH, "-", false);
    btn(B_VOL_UP, 750, R_AUDIO, 100, BH, "+", false);
    settings_values();
}

/* ---- Remote: transmit from the network, and CAT. Set only here, on the panel: not from the web page or MCP ---- */
#define RM_X 40
#define RM_BX 520

static void remote_tab(void) {
    int y = CONTENT_Y + 8;
    text(RM_X, y, "REMOTE TRANSMIT", DIM, 0);
    y += 46;
    bool rf = radio_ptt_rf();
    btn(B_RF_DRY, RM_X, y, 220, BH, "Dry TX only", !rf);
    btn(B_RF_ON, RM_X + 236, y, 220, BH, "Real RF", rf);
    y += BH + 16;
    text(RM_X, y, rf ? "PTT from the web page, MCP and CAT transmits." : "PTT from the web page, MCP and CAT works only",
         rf ? WARN : SUB, 940);
    y += 40;
    text(RM_X, y, rf ? "Up to 3 minutes a time, while someone holds it." : "while the radio is in Dry TX: nothing goes on air.",
         SUB, 940);
    y += 64;
    text(RM_X, y, "CAT (HAMLIB RIGCTL, PORT 4532)", DIM, 0);
    y += 46;
    bool cat = cat_enabled();
    btn(B_CAT_ON, RM_X, y, 220, BH, "On", cat);
    btn(B_CAT_OFF, RM_X + 236, y, 220, BH, "Off", !cat);
    y += BH + 16;
    text(RM_X, y, cat ? "On: tunes and keys PTT. rigctl can't send the access code," : "Off: nothing listens on port 4532.",
         cat ? WARN : SUB, 940);
    if (cat) text(RM_X, y + 40, "so anyone on the network can use it.", SUB, 940);
}

/* ---- Wi-Fi scan ---- */
static wifi_net_t s_nets[7];
static int s_nnets = -2; /* -2 not scanned, -1 failed */
static char s_join_ssid[33];

static void scan_page(bool rescan) {
    display_fill(0, 96, DISP_W, DISP_H - 96, BG);
    s_nbtn = 0;
    text(40, 104, "Join a Wi-Fi network", TEXT, 0);
    btn(B_RESCAN, 780, 170, 220, 56, "Scan again", false);
    btn(B_BACK, 780, 240, 220, 56, "Back", false);
    if (rescan || s_nnets == -2) {
        text(40, 180, "Scanning...", SUB, 0);
        display_unlock();
        s_nnets = wifi_scan(s_nets, 7);
        display_lock();
        display_fill(0, 170, 760, DISP_H - 170, BG);
    }
    if (s_nnets < 0) { text(40, 180, "The scan failed: try again.", WARN, 0); return; }
    if (s_nnets == 0) { text(40, 180, "No networks found.", SUB, 0); return; }
    for (int i = 0; i < s_nnets; i++) {
        char b[60];
        snprintf(b, sizeof b, "%s", s_nets[i].ssid);
        btn(B_NET0 + i, 40, 170 + i * 60, 700, 52, "", false);
        btn_t *bb = &s_btn[s_nbtn - 1];
        display_text(bb->x + 16, bb->y + 8, b, TEXT, FACE, 1, 460);
        snprintf(b, sizeof b, "%s%d dBm", s_nets[i].open ? "open  " : "", s_nets[i].rssi);
        int w = display_text_width(b, 1);
        display_text(bb->x + bb->w - w - 16, bb->y + 8, b, SUB, FACE, 1, 0);
    }
}

/* ---- the keyboard ---- */
static char s_pw[64];
static bool s_shift, s_sym;
static const char *KROWS[2][4] = {{"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"},
                                  {"1234567890", "-/:;()$&@\"", ".,?!'#%*+", "=_\\|~<>"}};

static void key_label(char *out, char c) {
    out[0] = (s_shift && c >= 'a' && c <= 'z') ? c - 32 : c;
    out[1] = 0;
}

static void field(void) {
    display_round_rect(16, 156, 992, 60, 10, EDGE);
    display_round_rect(18, 158, 988, 56, 9, RGB565(0x10, 0x13, 0x17));
    int x = display_text(32, 167, s_pw, TEXT, RGB565(0x10, 0x13, 0x17), 1, 940);
    display_fill(x + 2, 166, 3, 40, BLUE); /* the cursor */
}

static void keyboard_page(void) {
    display_fill(0, 96, DISP_W, DISP_H - 96, BG);
    s_nbtn = 0;
    char b[80];
    snprintf(b, sizeof b, "Password for %s", s_join_ssid);
    text(24, 106, b, TEXT, 900);
    field();
    const char **rows = KROWS[s_sym ? 1 : 0];
    for (int r = 0; r < 4; r++) {
        int n = strlen(rows[r]), y = 228 + r * 72;
        int x = r == 2 ? 66 : 16;
        if (r == 3) {
            btn(B_SHIFT, 16, y, 142, 64, s_sym ? "" : "shift", s_shift);
            x = 166;
        }
        for (int i = 0; i < n; i++) {
            char l[2];
            key_label(l, rows[r][i]);
            btn(B_KEY0 + (unsigned char)rows[r][i] - 32, x + i * 100, y, 92, 64, l, false);
        }
        if (r == 3) btn(B_BKSP, 16 + 992 - 142, y, 142, 64, "del", false);
    }
    int y = 228 + 4 * 72;
    btn(B_SYM, 16, y, 142, 60, s_sym ? "abc" : "#+=", false);
    btn(B_SPACE, 166, y, 442, 60, "space", false);
    btn(B_CANCEL, 616, y, 192, 60, "Cancel", false);
    btn(B_JOINGO, 816, y, 192, 60, "Join", true);
}

/* ---- the static address editor ---- */
static int s_ip_iface, s_ip_field;
static char s_ipf[4][16];
static const char *IPNAMES[4] = {"Address", "Netmask", "Gateway", "DNS"};
static char s_ip_err[64];

static void ip_fields(void) {
    for (int i = 0; i < 4; i++) {
        int y = 170 + i * 70;
        uint16_t edge = i == s_ip_field ? BLUE : EDGE, in = RGB565(0x10, 0x13, 0x17);
        display_round_rect(200, y, 340, 58, 10, edge);
        display_round_rect(202, y + 2, 336, 54, 9, in);
        int x = display_text(216, y + 10, s_ipf[i], TEXT, in, 1, 300);
        if (i == s_ip_field) display_fill(x + 2, y + 10, 3, 38, BLUE);
    }
    clear_text(40, 460, 560);
    if (s_ip_err[0]) text(40, 460, s_ip_err, WARN, 560);
}

static void ip_page(void) {
    display_fill(0, 96, DISP_W, DISP_H - 96, BG);
    s_nbtn = 0;
    text(40, 104, s_ip_iface == NET_ETH ? "Static address: Ethernet" : "Static address: Wi-Fi", TEXT, 0);
    for (int i = 0; i < 4; i++) {
        text(40, 170 + i * 70 + 10, IPNAMES[i], DIM, 0);
        s_btn[s_nbtn++] = (btn_t){.x = 200, .y = 170 + i * 70, .w = 340, .h = 58, .id = B_FIELD0 + i};
    }
    ip_fields();
    static const char *PAD = "123456789.0<";
    for (int i = 0; i < 12; i++) {
        char l[4] = {PAD[i], 0};
        if (PAD[i] == '<') strcpy(l, "del");
        btn(B_PAD0 + i, 620 + (i % 3) * 128, 170 + (i / 3) * 70, 118, 60, l, false);
    }
    btn(B_CANCEL, 40, 520, 220, 60, "Cancel", false);
    btn(B_SAVE, 280, 520, 220, 60, "Save", true);
}

static void ip_open(int iface) {
    s_ip_iface = iface;
    s_ip_field = 0;
    s_ip_err[0] = 0;
    net_cfg_t c;
    net_get_cfg(iface, &c);
    if (!c.ip) { /* start from what the interface has now */
        esp_netif_ip_info_t ip = {0};
        esp_netif_t *n = net_netif(iface);
        if (n) esp_netif_get_ip_info(n, &ip);
        c.ip = ip.ip.addr;
        c.mask = ip.netmask.addr;
        c.gw = ip.gw.addr;
        c.dns = ip.gw.addr;
    }
    uint32_t v[4] = {c.ip, c.mask ? c.mask : esp_netif_htonl(0xFFFFFF00), c.gw, c.dns};
    for (int i = 0; i < 4; i++) {
        if (v[i]) {
            esp_ip4_addr_t a = {.addr = v[i]};
            snprintf(s_ipf[i], sizeof s_ipf[i], IPSTR, IP2STR(&a));
        } else {
            s_ipf[i][0] = 0;
        }
    }
    s_sub = SUB_IP;
    ip_page();
}

static bool ip_save(void) {
    uint32_t v[4] = {0};
    for (int i = 0; i < 4; i++) {
        if (!s_ipf[i][0] && i >= 2) continue; /* gateway and DNS may be empty */
        struct in_addr a;
        if (!inet_aton(s_ipf[i], &a)) {
            snprintf(s_ip_err, sizeof s_ip_err, "%s isn't an address", IPNAMES[i]);
            s_ip_field = i;
            return false;
        }
        v[i] = a.s_addr;
    }
    if (!v[0] || !v[1]) { snprintf(s_ip_err, sizeof s_ip_err, "Address and netmask are needed"); return false; }
    net_cfg_t c = {.static_ip = true, .ip = v[0], .mask = v[1], .gw = v[2], .dns = v[3]};
    ESP_LOGI(TAG, "%s: static address set", s_ip_iface == NET_ETH ? "ethernet" : "wifi");
    return net_set_cfg(s_ip_iface, &c);
}

/* ---- the page ---- */
static void draw(void) {
    s_nbtn = 0;
    header();
    if (s_sub == SUB_SCAN) { scan_page(false); return; }
    if (s_sub == SUB_KEYB) { keyboard_page(); return; }
    if (s_sub == SUB_IP) { ip_page(); return; }
    tabs();
    if (s_tab == TAB_ABOUT) about();
    else if (s_tab == TAB_STATUS) status_tab();
    else if (s_tab == TAB_CONNECT) connect_values(true);
    else if (s_tab == TAB_REMOTE) remote_tab();
    else settings_tab();
}

void settings_open(void) {
    s_sub = SUB_NONE;
    s_pressed = -1;
    draw();
}

void settings_tick(void) {
    if (s_sub != SUB_NONE) return;
    if (s_tab == TAB_ABOUT) about_values();
    else if (s_tab == TAB_STATUS) status_values();
    else if (s_tab == TAB_CONNECT) connect_values(false);
    else if (s_tab == TAB_SETTINGS) settings_values();
}

void settings_press(int x, int y) {
    s_pressed = -1;
    for (int i = s_nbtn - 1; i >= 0; i--) {
        const btn_t *b = &s_btn[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) {
            s_pressed = i;
            if (b->id < B_FIELD0 || b->id >= B_PAD0) btn_draw(b, true);
            return;
        }
    }
}

static void type(char c) {
    size_t n = strlen(s_pw);
    if (n + 1 < sizeof s_pw) { s_pw[n] = c; s_pw[n + 1] = 0; }
}

void settings_release(void) {
    if (s_pressed < 0) return;
    btn_t b = s_btn[s_pressed];
    s_pressed = -1;
    int id = b.id;
    if (id < B_FIELD0 || id >= B_PAD0) btn_draw(&b, false);
    if (id >= B_TAB_FIRST && id < B_TAB_FIRST + N_TABS) { s_tab = id - B_TAB_FIRST; draw(); return; }
    switch (id) {
    case B_JOIN: s_sub = SUB_SCAN; s_nbtn = 0; scan_page(true); return;
    case B_RESCAN: scan_page(true); return;
    case B_BACK: s_sub = SUB_NONE; draw(); return;
    case B_W_DHCP: case B_E_DHCP: {
        int f = id == B_W_DHCP ? NET_WIFI : NET_ETH;
        net_cfg_t c;
        net_get_cfg(f, &c);
        c.static_ip = false;
        net_set_cfg(f, &c);
        draw();
        return;
    }
    case B_W_STATIC: case B_E_STATIC: {
        int f = id == B_W_STATIC ? NET_WIFI : NET_ETH;
        net_cfg_t c;
        net_get_cfg(f, &c);
        if (c.ip && c.mask) { c.static_ip = true; net_set_cfg(f, &c); draw(); }
        else ip_open(f); /* nothing saved yet: set it first */
        return;
    }
    case B_W_EDIT: ip_open(NET_WIFI); return;
    case B_E_EDIT: ip_open(NET_ETH); return;
    case B_BL_DOWN: case B_BL_UP: {
        int bl = display_backlight_get() + (id == B_BL_UP ? 10 : -10);
        display_backlight(bl < 10 ? 10 : bl > 100 ? 100 : bl);
        settings_values();
        return;
    }
    case B_AU_ON: case B_AU_OFF: radio_audio_enable(id == B_AU_ON); draw(); return;
    case B_SPK_ON: case B_SPK_OFF: radio_speaker_off(id == B_SPK_OFF); draw(); return;
    case B_CODE_ON: case B_CODE_OFF: access_set_required(id == B_CODE_ON); draw(); return;
    case B_RF_DRY: case B_RF_ON: radio_set_ptt_rf(id == B_RF_ON); draw(); return;
    case B_CAT_ON: case B_CAT_OFF: cat_set_enabled(id == B_CAT_ON); draw(); return;
    case B_WIFI_ON: wifi_set_enabled(true); draw(); return;
    case B_WIFI_OFF: wifi_set_enabled(false); draw(); return;
    case B_VOL_DOWN: case B_VOL_UP: audio_volume(audio_get_volume() + (id == B_VOL_UP ? 10 : -10)); settings_values(); return;
    case B_CANCEL: s_sub = SUB_NONE; draw(); return;
    case B_SAVE:
        if (ip_save()) { s_sub = SUB_NONE; draw(); }
        else ip_fields();
        return;
    case B_SHIFT: s_shift = !s_shift; keyboard_page(); return;
    case B_SYM: s_sym = !s_sym; s_shift = false; keyboard_page(); return;
    case B_BKSP: { size_t n = strlen(s_pw); if (n) s_pw[n - 1] = 0; field(); return; }
    case B_SPACE: type(' '); field(); return;
    case B_JOINGO:
        ESP_LOGI(TAG, "joining \"%s\"", s_join_ssid);
        wifi_set_creds(s_join_ssid, s_pw);
        memset(s_pw, 0, sizeof s_pw);
        s_sub = SUB_NONE;
        s_tab = TAB_SETTINGS;
        draw();
        return;
    }
    if (id >= B_NET0 && id < B_NET0 + 7) {
        const wifi_net_t *n = &s_nets[id - B_NET0];
        strlcpy(s_join_ssid, n->ssid, sizeof s_join_ssid);
        if (n->open) {
            wifi_set_creds(s_join_ssid, "");
            s_sub = SUB_NONE;
            s_tab = TAB_SETTINGS;
            draw();
        } else {
            s_pw[0] = 0;
            s_shift = s_sym = false;
            s_sub = SUB_KEYB;
            keyboard_page();
        }
        return;
    }
    if (id >= B_KEY0 && id < B_KEY0 + 96) {
        char c = (char)(id - B_KEY0 + 32);
        if (s_shift && c >= 'a' && c <= 'z') c -= 32;
        type(c);
        if (s_shift) { s_shift = false; keyboard_page(); }
        else field();
        return;
    }
    if (id >= B_FIELD0 && id < B_FIELD0 + 4) { s_ip_field = id - B_FIELD0; ip_fields(); return; }
    if (id >= B_PAD0 && id < B_PAD0 + 12) {
        char *f = s_ipf[s_ip_field];
        size_t n = strlen(f);
        static const char *PAD = "123456789.0<";
        char c = PAD[id - B_PAD0];
        if (c == '<') { if (n) f[n - 1] = 0; }
        else if (n + 1 < sizeof s_ipf[0]) { f[n] = c; f[n + 1] = 0; }
        s_ip_err[0] = 0;
        ip_fields();
    }
}

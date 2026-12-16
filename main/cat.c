#include "cat.h"
#include "access.h"
#include "nvs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "radio.h"

static const char *TAG = "cat";
#define PORT 4532
#define CLIENTS 2

typedef struct {
    int fd;
    char line[128];
    int n;
    bool ptt; /* this client holds PTT (refreshed by the task while it does) */
} client_t;
static client_t s_c[CLIENTS];

/* a frequency just set: reported until the state record shows it (or 2 s), so a read straight after agrees */
static uint32_t s_set_hz[3];
static int64_t s_set_at[3];
static int s_set_vfo = -1;
static int64_t s_set_vfo_at;

static int active_slot(const hc_state_t *st) {
    if (s_set_vfo >= 0 && esp_timer_get_time() - s_set_vfo_at < 2000000) return s_set_vfo;
    return st->active <= 2 ? st->active : 0;
}

static uint32_t slot_hz(const hc_state_t *st, int slot) {
    uint32_t hz = st->slots[slot].hz;
    if (s_set_at[slot] && esp_timer_get_time() - s_set_at[slot] < 2000000 && hz != s_set_hz[slot]) return s_set_hz[slot];
    return hz;
}

static int vfo_arg(const char *a, int dflt) {
    if (!a || !*a || !strcasecmp(a, "currVFO") || !strcasecmp(a, "VFO")) return dflt;
    if (!strcasecmp(a, "VFOA") || !strcasecmp(a, "Main")) return 0;
    if (!strcasecmp(a, "VFOB") || !strcasecmp(a, "Sub")) return 1;
    if (!strcasecmp(a, "VFOC")) return 2;
    return -1;
}

static void say(client_t *c, const char *s) { send(c->fd, s, strlen(s), 0); }
static void rprt(client_t *c, int e) {
    char b[16];
    snprintf(b, sizeof b, "RPRT %d\n", e);
    say(c, b);
}
#define RIG_OK 0
#define RIG_EINVAL -1
#define RIG_EIO -6
#define RIG_ENAVAIL -11
#define RIG_EPROTO -8

/* hamlib's dump_state, protocol 0 (as gqrx gives it): enough for NET rigctl to open */
static const char DUMP_STATE[] =
    "0\n"
    "2\n"
    "2\n"
    "18000000.000000 1300000000.000000 0x2e -1 -1 0x7 0x0\n" /* RX: AM|FM|WFM-ish, VFOA|B|C */
    "0 0 0 0 0 0 0\n"
    "144000000.000000 148000000.000000 0x2e 1000 5000 0x7 0x0\n"
    "420000000.000000 450000000.000000 0x2e 1000 5000 0x7 0x0\n"
    "0 0 0 0 0 0 0\n"
    "0x2e 2500\n"
    "0x2e 5000\n"
    "0x2e 6250\n"
    "0x2e 12500\n"
    "0x2e 25000\n"
    "0 0\n"
    "0x2 12500\n" /* FM: 12.5 kHz (narrow) */
    "0x2 25000\n"
    "0x4 10000\n" /* AM */
    "0 0\n"
    "0\n0\n0\n0\n"
    "\n\n"
    "0x0\n0x0\n0x40000000\n0x0\n0x0\n0x0\n"; /* get_level: STRENGTH */

static const char *mode_name(uint8_t m) { return m == 2 || m == 7 ? "AM" : m == 6 ? "WFM" : "FM"; }
static int mode_width(uint8_t m) { return m == 1 ? 12500 : m == 7 ? 5000 : m == 2 ? 10000 : m == 6 ? 200000 : 25000; }

static void command(client_t *c, char *line) {
    while (*line == ' ' || *line == '+' || *line == ';' || *line == '|') line++; /* extended prefixes: plain answers */
    if (!*line) return;
    char *argv[4] = {0};
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < 4; t = strtok(NULL, " \t")) argv[argc++] = t;
    const char *cmd = argv[0];
    hc_state_t st;
    bool have = radio_state(&st);
    int act = have ? active_slot(&st) : 0;
#define IS(s, l) (!strcmp(cmd, s) || !strcmp(cmd, l))
    char b[96];
    if (IS("\\chk_vfo", "\\chkvfo")) { say(c, "0\n"); return; }
    if (IS("\\dump_state", "\\dumpstate")) { say(c, DUMP_STATE); return; }
    if (IS("\\get_powerstat", "\\get_powerstat")) { say(c, "1\n"); return; }
    if (IS("q", "Q") || IS("\\quit", "\\quit")) { shutdown(c->fd, SHUT_RDWR); return; }
    if (!have) { rprt(c, RIG_EIO); return; } /* no radio (or no state record yet) */
    if (IS("f", "\\get_freq")) {
        int v = vfo_arg(argv[1], act);
        if (v < 0) { rprt(c, RIG_EINVAL); return; }
        snprintf(b, sizeof b, "%lu\n", (unsigned long)slot_hz(&st, v));
        say(c, b);
    } else if (IS("F", "\\set_freq")) {
        const char *a = argc > 2 ? argv[2] : argv[1];
        int v = argc > 2 ? vfo_arg(argv[1], act) : act;
        double hz = a ? atof(a) : 0;
        if (v < 0 || hz < 1e6 || hz > 1.3e9) { rprt(c, RIG_EINVAL); return; }
        uint32_t h = (uint32_t)(hz + 0.5);
        if (!radio_tune(v, h, -1, false)) { rprt(c, RIG_EIO); return; }
        s_set_hz[v] = h / 10 * 10;
        s_set_at[v] = esp_timer_get_time();
        rprt(c, RIG_OK);
    } else if (IS("m", "\\get_mode")) {
        int v = vfo_arg(argv[1], act);
        if (v < 0) { rprt(c, RIG_EINVAL); return; }
        snprintf(b, sizeof b, "%s\n%d\n", mode_name(st.slots[v].mode), mode_width(st.slots[v].mode));
        say(c, b);
    } else if (IS("M", "\\set_mode")) {
        int vv = argv[1] && strcasecmp(argv[1], "FM") && strcasecmp(argv[1], "AM") ? vfo_arg(argv[1], -1) : -1;
        const char *m = vv >= 0 ? argv[2] : argv[1], *pw = vv >= 0 ? argv[3] : argv[2];
        int v = vv >= 0 ? vv : act;
        int w = pw ? atoi(pw) : 0;
        int mode = !m ? -1 : !strcasecmp(m, "FM") ? (w > 0 && w <= 12500 ? 1 : 0) : !strcasecmp(m, "AM") ? 2 : -1;
        if (m && !strcasecmp(m, "FM") && w <= 0) mode = st.slots[v].mode == 1 ? 1 : 0; /* width unsaid: keep it */
        if (mode < 0) { rprt(c, RIG_EINVAL); return; }
        rprt(c, radio_tune(v, 0, mode, false) ? RIG_OK : RIG_EIO);
    } else if (IS("v", "\\get_vfo")) {
        say(c, act == 0 ? "VFOA\n" : act == 1 ? "VFOB\n" : "VFOC\n");
    } else if (IS("V", "\\set_vfo")) {
        int v = vfo_arg(argv[1], -1);
        if (v < 0) { rprt(c, RIG_EINVAL); return; }
        if (!radio_tune(v, 0, -1, true)) { rprt(c, RIG_EIO); return; }
        s_set_vfo = v;
        s_set_vfo_at = esp_timer_get_time();
        rprt(c, RIG_OK);
    } else if (IS("t", "\\get_ptt")) {
        say(c, radio_ptt_keyed() ? "1\n" : "0\n");
    } else if (IS("T", "\\set_ptt")) {
        const char *a = argc > 2 ? argv[2] : argv[1];
        bool on = a && atoi(a) != 0;
        char why[80] = "";
        if (on && !radio_ptt(true, 1500, why, sizeof why)) {
            ESP_LOGW(TAG, "PTT refused: %s", why);
            rprt(c, RIG_ENAVAIL);
            return;
        }
        if (!on) radio_ptt(false, 0, NULL, 0);
        c->ptt = on;
        ESP_LOGI(TAG, "PTT %s", on ? "on" : "off");
        rprt(c, RIG_OK);
    } else if (IS("s", "\\get_split_vfo")) {
        say(c, act == 0 ? "0\nVFOA\n" : act == 1 ? "0\nVFOB\n" : "0\nVFOC\n");
    } else if (IS("S", "\\set_split_vfo")) {
        const char *a = argc > 2 ? argv[argc - 2] : argv[1];
        rprt(c, a && atoi(a) == 0 ? RIG_OK : RIG_ENAVAIL);
    } else if (IS("l", "\\get_level")) {
        const char *a = argc > 2 ? argv[2] : argv[1];
        int v = act;
        if (a && !strcasecmp(a, "STRENGTH")) {
            const hc_slot_t *q = &st.slots[v];
            snprintf(b, sizeof b, "%d\n", q->has_signal ? q->dbm + 73 : -54); /* dB over S9 (-73 dBm) */
            say(c, b);
        } else rprt(c, RIG_ENAVAIL);
    } else if (IS("j", "\\get_rit") || IS("z", "\\get_xit")) {
        say(c, "0\n");
    } else if (IS("1", "\\dump_caps")) {
        say(c, "Caps dump for model: 2\nModel name:\tRM-08 (Ferrite remote head)\nMfg name:\tFerrite\n");
    } else {
        rprt(c, RIG_ENAVAIL);
    }
}

static void drop(client_t *c) {
    if (c->ptt) { radio_ptt(false, 0, NULL, 0); ESP_LOGI(TAG, "PTT off: client gone"); }
    close(c->fd);
    *c = (client_t){.fd = -1};
}

static volatile bool s_on;

static int open_listener(void) {
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls < 0) return -1;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 2)) {
        ESP_LOGE(TAG, "can't listen on %d", PORT);
        close(ls);
        return -1;
    }
    ESP_LOGI(TAG, "rigctld protocol on port %d", PORT);
    return ls;
}

static void task(void *arg) {
    int ls = -1, one = 1;
    for (int i = 0; i < CLIENTS; i++) s_c[i].fd = -1;
    for (;;) {
        if (!s_on) { /* turned off: clients dropped (their PTT released), the port closed */
            if (ls >= 0) {
                for (int i = 0; i < CLIENTS; i++) if (s_c[i].fd >= 0) drop(&s_c[i]);
                close(ls);
                ls = -1;
                ESP_LOGI(TAG, "off");
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (ls < 0 && (ls = open_listener()) < 0) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(ls, &rd);
        int mx = ls;
        for (int i = 0; i < CLIENTS; i++)
            if (s_c[i].fd >= 0) { FD_SET(s_c[i].fd, &rd); if (s_c[i].fd > mx) mx = s_c[i].fd; }
        struct timeval tv = {.tv_sec = 0, .tv_usec = 500000};
        int r = select(mx + 1, &rd, NULL, NULL, &tv);
        /* PTT held by a client: refreshed while it's connected and hasn't said T 0 */
        for (int i = 0; i < CLIENTS; i++)
            if (s_c[i].fd >= 0 && s_c[i].ptt && !radio_ptt(true, 1500, NULL, 0)) s_c[i].ptt = false;
        if (r <= 0) continue;
        if (FD_ISSET(ls, &rd)) {
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            int fd = accept(ls, (struct sockaddr *)&from, &fl);
            if (fd >= 0) {
                int slot = -1;
                for (int i = 0; i < CLIENTS; i++) if (s_c[i].fd < 0) { slot = i; break; }
                if (slot < 0) close(fd);
                else {
                    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                    s_c[slot] = (client_t){.fd = fd};
                    ESP_LOGI(TAG, "client %d.%d.%d.%d", ((uint8_t *)&from.sin_addr)[0], ((uint8_t *)&from.sin_addr)[1],
                             ((uint8_t *)&from.sin_addr)[2], ((uint8_t *)&from.sin_addr)[3]);
                }
            }
        }
        for (int i = 0; i < CLIENTS; i++) {
            client_t *c = &s_c[i];
            if (c->fd < 0 || !FD_ISSET(c->fd, &rd)) continue;
            char buf[128];
            int n = recv(c->fd, buf, sizeof buf, 0);
            if (n <= 0) { drop(c); continue; }
            for (int k = 0; k < n; k++) {
                char ch = buf[k];
                if (ch == '\n' || ch == '\r') {
                    c->line[c->n] = 0;
                    if (c->n) command(c, c->line);
                    c->n = 0;
                    if (c->fd < 0) break;
                } else if (c->n < (int)sizeof c->line - 1) c->line[c->n++] = ch;
            }
        }
    }
}

/* NVS "head" "cat". Not saved yet: on where the access code isn't required (an install from before the code, which
 * had CAT always on), off on a new install; saved at once, so the choice stays. Read on first use (the panel's
 * Settings can ask before the network is up). */
static bool s_loaded;

static void save(bool on) {
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "cat", on);
    nvs_commit(h);
    nvs_close(h);
}

static void load(void) {
    if (s_loaded) return;
    s_loaded = true;
    nvs_handle_t h;
    uint8_t on = 0;
    bool have = false;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { have = nvs_get_u8(h, "cat", &on) == ESP_OK; nvs_close(h); }
    if (!have) { on = !access_required(); save(on); }
    s_on = on;
}

void cat_start(void) {
    load();
    xTaskCreate(task, "cat", 6144, NULL, 4, NULL);
}

bool cat_enabled(void) { load(); return s_on; }
void cat_set_enabled(bool on) {
    s_loaded = true;
    s_on = on;
    save(on);
}

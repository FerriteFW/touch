#include "web.h"
#include "ble.h"
#include "fwcheck.h"
#include "access.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_chip_info.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "tls.h"
#include "esp_hosted_ota.h"
#include "mbedtls/sha256.h"
#include "ui.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "netlog.h"
#include "audio.h"
#include "display.h"
#include "radio.h"
#include "head_core.h"
#include "cJSON.h"
#include "touchview.h"
#include "sdkconfig.h"
#include "wifi.h"
#include "buttons.h"
#include "health.h"
#include "mcp.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

static const char *TAG = "web";

/* A WebSocket handler sees the opening GET (it registers the browser then), and later frames. ESP-IDF up to 5.5.2
 * called the handler for that GET; 5.5.5 doesn't (httpd_uri.c: "do not call the uri->handler"), only the
 * post-handshake callback, so each handler is that callback too. Without it, /listen, /talk, /screen and /bridge
 * open but never get a byte. */
#ifdef CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
#define WS_OPEN(h) , .ws_post_handshake_cb = (h)
#else
#define WS_OPEN(h)
#endif

const char *head_reset_reason(void);
const char *head_coprocessor_version(void);

/* the panel's access code (access.c) in X-Token */
static bool authorised(httpd_req_t *r) {
    char tok[80] = "";
    if (httpd_req_get_hdr_value_str(r, "X-Token", tok, sizeof tok) != ESP_OK) tok[0] = 0;
    if (access_ok(tok)) return true;
    httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, "the panel's access code is needed (Settings, Connect on the panel)");
    return false;
}
/* the same for a WebSocket, in ?token= */
static bool ws_authorised(httpd_req_t *r) {
    char q[96], t[80] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "token", t, sizeof t);
    return access_ok(t);
}

static void reboot_later(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t h_info(httpd_req_t *r) {
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(run, &st);
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    char w[160];
    wifi_describe(w, sizeof w);
    char *b = malloc(1024);
    int n = snprintf(b, 1024,
                     "{\"project\":\"%s\",\"version\":\"%s\",\"built\":\"%s %s\",\"idf\":\"%s\","
                     "\"chip_rev\":%d,\"cores\":%d,\"uptime_s\":%lld,\"reset\":\"%s\",\"partition\":\"%s\","
                     "\"ota_state\":%d,\"heap_internal\":%u,\"heap_psram\":%u,\"heap_min\":%u,"
                     "\"coredump\":%s,\"c6\":\"%s\",\"radio\":\"%s\",%s}\n",
                     d->project_name, d->version, d->date, d->time, d->idf_ver, ci.revision, ci.cores,
                     esp_timer_get_time() / 1000000, head_reset_reason(), run->label, (int)st,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)esp_get_minimum_free_heap_size(),
                     esp_core_dump_image_check() == ESP_OK ? "true" : "false", head_coprocessor_version(), radio_status(), w);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, b, n);
    free(b);
    return ESP_OK;
}

extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[] asm("_binary_index_html_gz_end");

static esp_err_t h_root(httpd_req_t *r) {
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
    httpd_resp_send(r, (const char *)index_html_gz_start, index_html_gz_end - index_html_gz_start);
    return ESP_OK;
}

/* GET /status: what the page polls (small and quick) */
static esp_err_t h_status(httpd_req_t *r) {
    char w[160], b[1500], up[120], ml[260], al[320], pt[180];
    health_json(al, sizeof al);
    snprintf(pt, sizeof pt, "\"ptt\":{\"keyed\":%s,\"rf\":%s,\"why\":\"%s\"}", radio_ptt_keyed() ? "true" : "false",
             radio_ptt_rf() ? "true" : "false",
             radio_ptt_why());
    wifi_describe(w, sizeof w);
    radio_stats_t st;
    radio_stats(&st);
    static const char *MODES[] = {"off", "hid", "bulk"};
    snprintf(ml, sizeof ml,
             "\"mirror\":{\"mode\":\"%s\",\"hid_interval_ms\":%d,\"ep_bulk\":%u,\"bulk_bytes\":%lu,\"bulk_bad\":%u,"
             "\"hid_bytes\":%lu,\"hid_bad\":%u,\"lost\":%u,\"repeats\":%u,\"restarts\":%u}",
             MODES[st.mirror], st.hid_interval_ms, st.ep_bulk, (unsigned long)st.bulk_bytes, st.bulk_bad,
             (unsigned long)st.hid_bytes, st.hid_bad, st.lost, st.repeats, st.restarts);
    radio_update_t u;
    radio_update_state(&u);
    snprintf(up, sizeof up, "\"update\":{\"phase\":%d,\"done\":%u,\"total\":%u,\"seconds\":%lld}", u.phase, u.done,
             u.total, u.since_us / 1000000);
    int n = snprintf(b, sizeof b,
                     "{\"version\":\"%s\",\"board\":\"%s\",\"screen\":%s,\"uptime_s\":%lld,\"radio\":\"%s\",\"connected\":%s,\"relay\":%s,"
                     "\"relay_client\":\"%s\",\"frame\":%u,\"backlight\":%d,\"frames\":%u,"
                     "\"panel_latest\":\"%s\",\"panel_update_out\":%s,%s,%s,%s,%s,%s}\n",
                     esp_app_get_description()->version, BOARD_NAME, BOARD_HAS_DISPLAY ? "true" : "false",
                     esp_timer_get_time() / 1000000, radio_status(),
                     radio_connected() ? "true" : "false", radio_bridge_active() ? "true" : "false",
                     web_bridge_client(), radio_mirror_frame(), display_backlight_get(), (unsigned)display_frames(),
                     fwcheck_latest(), fwcheck_newer() ? "true" : "false", w, up, ml, al, pt);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, b, n);
    return ESP_OK;
}

/* GET /live: Live View's lines and the state record as decoded (a debugging view; read while the radio task writes) */
static esp_err_t h_live(httpd_req_t *r) {
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    char b[300];
    hc_state_t st;
    if (hc_state_get(&st)) {
        snprintf(b, sizeof b, "state: active %u flags %u battery %u%% %u mV gps %u sats %u\n", st.active, st.flags,
                 st.battery_pct, st.battery_mv, st.gps, st.sats);
        httpd_resp_sendstr_chunk(r, b);
        for (int i = 0; i < 3; i++) {
            const hc_slot_t *q = &st.slots[i];
            snprintf(b, sizeof b, "slot %c: flags 0x%02X %lu Hz mode %u power %u ch %ld zone %ld dbm %s%d \"%s\"\n",
                     'A' + i, q->flags, (unsigned long)q->hz, q->mode, q->power, (long)q->channel, (long)q->zone,
                     q->has_signal ? "" : "(none) ", q->dbm, q->name);
            httpd_resp_sendstr_chunk(r, b);
        }
    } else {
        httpd_resp_sendstr_chunk(r, "state: none yet\n");
    }
    size_t n = hc_lv_count();
    snprintf(b, sizeof b, "live view: %u lines\n", (unsigned)n);
    httpd_resp_sendstr_chunk(r, b);
    for (size_t i = 0; i < n; i++) {
        size_t len;
        const uint8_t *t = hc_lv_line(i, &len);
        httpd_resp_send_chunk(r, (const char *)t, len);
        httpd_resp_sendstr_chunk(r, "\n");
    }
    httpd_resp_sendstr_chunk(r, NULL);
    return ESP_OK;
}

/* POST /key?code=N&long=0|1, POST /knob?steps=N: the same keys as the panel's buttons (radio.c allowlists them) */
static esp_err_t h_key(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[48], c[8] = "", l[4] = "0";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "code", c, sizeof c);
        httpd_query_key_value(q, "long", l, sizeof l);
    }
    if (!c[0] || !radio_connected()) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, c[0] ? "no Ferrite session" : "code= required");
        return ESP_OK;
    }
    radio_key(atoi(c), l[0] == '1');
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* POST /speaker?off=1|0: the radio's own speaker */
static esp_err_t h_speaker(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[24], v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "off", v, sizeof v);
    if (v[0] != '0' && v[0] != '1') { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "off=0|1"); return ESP_OK; }
    radio_speaker_off(v[0] == '1');
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* /talk: the browser's mic to the radio's transmitter (16 kHz mono s16le binary frames; one talker). The radio plays
 * it only during a remote key-up (/ptt). ?token= is the panel's access code. */
static volatile int s_talk_fd = -1;
static esp_err_t h_talk(httpd_req_t *r) {
    int fd = httpd_req_to_sockfd(r);
    if (r->method == HTTP_GET) {
        if (!ws_authorised(r)) return ESP_FAIL;
        if (s_talk_fd >= 0 && s_talk_fd != fd) return ESP_FAIL; /* one talker */
        s_talk_fd = fd;
        ESP_LOGI(TAG, "talk: a browser's mic joined");
        return ESP_OK;
    }
    static uint8_t buf[2048];
    httpd_ws_frame_t f = {.payload = buf};
    esp_err_t e = httpd_ws_recv_frame(r, &f, sizeof buf);
    if (e != ESP_OK) return e;
    if (f.type == HTTPD_WS_TYPE_BINARY && fd == s_talk_fd) radio_talk_push(buf, f.len);
    return ESP_OK;
}

/* POST /ptt?on=1 (held: repeat at least every second, or it drops after 1.5 s) or on=0 */
static esp_err_t h_ptt(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[32], v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "on", v, sizeof v);
    char why[96] = "";
    if (v[0] == '1') {
        if (!radio_ptt(true, 1500, why, sizeof why)) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why); return ESP_OK; }
    } else radio_ptt(false, 0, NULL, 0);
    httpd_resp_sendstr(r, radio_ptt_keyed() ? "keyed\n" : "ok\n");
    return ESP_OK;
}

static esp_err_t h_knob(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[32], v[8] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "steps", v, sizeof v);
    if (!v[0] || !radio_connected()) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, v[0] ? "no Ferrite session" : "steps= required");
        return ESP_OK;
    }
    radio_knob(atoi(v));
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* GET /buttons.json: the panel's face buttons (buttons.h), so the page draws the same set */
static esp_err_t h_buttons(httpd_req_t *r) {
    char b[2400];
    int n = snprintf(b, sizeof b, "[");
    for (size_t i = 0; i < sizeof BUTTONS / sizeof BUTTONS[0]; i++)
        n += snprintf(b + n, sizeof b - n, "%s{\"name\":\"%s\",\"code\":%d,\"knob\":%d}", i ? "," : "",
                      BUTTONS[i].name, BUTTONS[i].code, BUTTONS[i].knob);
    /* the mic's keypad (the panel's Mic side), marked "mic" */
    for (size_t i = 0; i < N_MIC_BUTTONS; i++)
        n += snprintf(b + n, sizeof b - n, ",{\"name\":\"%s\",\"code\":%d,\"knob\":0,\"mic\":1}",
                      MIC_BUTTONS[i].name, MIC_BUTTONS[i].code);
    n += snprintf(b + n, sizeof b - n, "]\n");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, b, n);
    return ESP_OK;
}

/* ---- the Ferrite Console relay: tools/bridge.py --hid's protocol on ws://HEAD/bridge ----
 * On connect: {"bridge":1,"target":"hid","name":...,"baud":0}, or {"error":...} and close without a radio.
 * Binary frames: one whole 64-byte report (ID 0xF0 first), both ways. {"baud":N} gets "USB has no rate".
 * The radio dropping (Console's 'U': it restarts as its bootloader) sends {"closed":...} and closes; Console opens
 * again and finds the bootloader. One client at a time. Pages only from localhost/127.0.0.1/tauri (Console's dev
 * server and desktop app) or this head; scripts send no Origin. ?token= is the panel's access code. */
static httpd_handle_t s_srv;
static volatile int s_bridge_fd = -1;
static char s_bridge_peer[48] = "";

const char *web_bridge_client(void) { return s_bridge_fd >= 0 ? s_bridge_peer : ""; }

static void ws_text(int fd, const char *t) {
    httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)t, .len = strlen(t), .final = true};
    httpd_ws_send_frame_async(s_srv, fd, &f);
}

static void bridge_rx(const uint8_t *rep, size_t n) {
    int fd = s_bridge_fd;
    if (fd < 0) return;
    httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_BINARY, .payload = (uint8_t *)rep, .len = n, .final = true};
    if (httpd_ws_send_frame_async(s_srv, fd, &f) != ESP_OK) ESP_LOGW(TAG, "relay: report to Console lost");
}

static void bridge_end(const char *why) {
    int fd = s_bridge_fd;
    if (fd < 0) return;
    s_bridge_fd = -1;
    radio_bridge_stop();
    ESP_LOGI(TAG, "relay: %s left (%s)", s_bridge_peer, why);
    httpd_sess_trigger_close(s_srv, fd);
}

void web_bridge_device_gone(void) {
    int fd = s_bridge_fd;
    if (fd < 0) return;
    ws_text(fd, "{\"closed\":\"the radio left USB\"}");
    bridge_end("the radio left USB");
}

/* ---- /listen: the radio's receive audio to browsers (16 kHz mono s16le, 40 ms binary frames) ---- */
#define LISTENERS 3
static volatile int s_listen_fd[LISTENERS] = {-1, -1, -1};
static httpd_handle_t s_listen_hd[LISTENERS]; /* the server (http or https) each listener came by */
static StreamBufferHandle_t s_listen_buf;

void web_listen_push(const uint8_t *pcm, size_t n) { /* the USB callback: never waits */
    if (!s_listen_buf) return;
    bool any = false;
    for (int i = 0; i < LISTENERS; i++) any |= s_listen_fd[i] >= 0;
    if (any) xStreamBufferSend(s_listen_buf, pcm, n, 0);
}

static void listen_task(void *arg) {
    static uint8_t chunk[1280];
    for (;;) {
        size_t n = xStreamBufferReceive(s_listen_buf, chunk, sizeof chunk, pdMS_TO_TICKS(1000));
        if (!n) continue;
        httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_BINARY, .payload = chunk, .len = n & ~1u, .final = true};
        for (int i = 0; i < LISTENERS; i++) {
            int fd = s_listen_fd[i];
            if (fd >= 0 && httpd_ws_send_frame_async(s_listen_hd[i], fd, &f) != ESP_OK) {
                s_listen_fd[i] = -1;
                httpd_sess_trigger_close(s_listen_hd[i], fd);
            }
        }
    }
}

static esp_err_t h_listen(httpd_req_t *r) {
    int fd = httpd_req_to_sockfd(r);
    if (r->method == HTTP_GET) {
        for (int i = 0; i < LISTENERS; i++)
            if (s_listen_fd[i] < 0) {
                s_listen_hd[i] = r->handle;
                s_listen_fd[i] = fd;
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                ESP_LOGI(TAG, "listen: a browser joined");
                return ESP_OK;
            }
        return ESP_FAIL; /* full */
    }
    uint8_t buf[16];
    httpd_ws_frame_t f = {.payload = buf};
    return httpd_ws_recv_frame(r, &f, sizeof buf); /* nothing to hear from the browser */
}

/* ---- /screen: the radio's screen to browsers, as its changed areas. Each binary message: x, y, w, h (u16 LE),
 * then w*h RGB565 LE pixels; a browser's first is the whole picture. Sent from screen_task, every 15 ms at most. ---- */
#define VIEWERS 3
static volatile int s_view_fd[VIEWERS] = {-1, -1, -1};
static volatile bool s_view_full[VIEWERS];
static httpd_handle_t s_view_hd[VIEWERS];

static void screen_task(void *arg) {
    uint8_t *msg = heap_caps_malloc(8 + 320 * 240 * 2, MALLOC_CAP_SPIRAM);
    radio_rect_t rs[8], all;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(15));
        bool any = false, full = false;
        for (int i = 0; i < VIEWERS; i++) { any |= s_view_fd[i] >= 0; full |= s_view_fd[i] >= 0 && s_view_full[i]; }
        if (!any || !msg) { radio_mirror_take(rs, 8, false); continue; }
        int n = radio_mirror_take(rs, 8, false);
        int w, h;
        const uint16_t *px = radio_mirror(&w, &h);
        if (!px || (!n && !full)) continue;
        if (full) radio_mirror_take(&all, 1, true), all = (radio_rect_t){0, 0, w, h};
        for (int pass = 0; pass < 2; pass++) { /* 0: the changes, to those up to date; 1: the whole, to new ones */
            int m = pass ? 1 : n;
            if (pass && !full) break;
            for (int k = 0; k < m; k++) {
                radio_rect_t r = pass ? all : rs[k];
                if (r.x < 0 || r.y < 0 || r.x + r.w > w || r.y + r.h > h || r.w <= 0 || r.h <= 0) continue;
                uint16_t hd[4] = {r.x, r.y, r.w, r.h};
                memcpy(msg, hd, 8);
                for (int y = 0; y < r.h; y++) memcpy(msg + 8 + y * r.w * 2, px + (r.y + y) * w + r.x, r.w * 2);
                httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_BINARY, .payload = msg, .len = 8 + r.w * r.h * 2,
                                      .final = true};
                for (int i = 0; i < VIEWERS; i++) {
                    int fd = s_view_fd[i];
                    if (fd < 0 || s_view_full[i] != (pass == 1)) continue;
                    if (httpd_ws_send_frame_async(s_view_hd[i], fd, &f) != ESP_OK) {
                        s_view_fd[i] = -1;
                        httpd_sess_trigger_close(s_view_hd[i], fd);
                    }
                }
            }
            if (pass) for (int i = 0; i < VIEWERS; i++) s_view_full[i] = false;
        }
    }
}

static esp_err_t h_screen(httpd_req_t *r) {
    int fd = httpd_req_to_sockfd(r);
    if (r->method == HTTP_GET) {
        for (int i = 0; i < VIEWERS; i++)
            if (s_view_fd[i] < 0) {
                s_view_full[i] = true;
                s_view_hd[i] = r->handle;
                s_view_fd[i] = fd;
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                ESP_LOGI(TAG, "screen: a browser joined");
                return ESP_OK;
            }
        return ESP_FAIL; /* full */
    }
    uint8_t buf[16];
    httpd_ws_frame_t f = {.payload = buf};
    return httpd_ws_recv_frame(r, &f, sizeof buf);
}

static void sess_closed(httpd_handle_t hd, int fd) {
    if (fd == s_talk_fd) s_talk_fd = -1;
    for (int i = 0; i < VIEWERS; i++)
        if (s_view_fd[i] == fd) s_view_fd[i] = -1;
    if (fd == s_bridge_fd) bridge_end("connection closed");
    for (int i = 0; i < LISTENERS; i++)
        if (s_listen_fd[i] == fd) s_listen_fd[i] = -1;
    close(fd);
}

static bool origin_ok(httpd_req_t *r) {
    char o[96];
    if (httpd_req_get_hdr_value_str(r, "Origin", o, sizeof o) != ESP_OK) return true; /* a script */
    const char *h = strstr(o, "://");
    h = h ? h + 3 : o;
    static const char *ok[] = {"localhost", "127.0.0.1", "tauri.localhost", "[::1]"};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        size_t n = strlen(ok[i]);
        if (!strncmp(h, ok[i], n) && (h[n] == 0 || h[n] == ':' || h[n] == '/')) return true;
    }
    if (!strncmp(o, "tauri://", 8)) return true;
    char host[64];
    if (httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) == ESP_OK && !strncmp(h, host, strlen(host)) &&
        (h[strlen(host)] == 0 || h[strlen(host)] == '/'))
        return true; /* this head's own page */
    ESP_LOGW(TAG, "relay: refused a page from %s", o);
    return false;
}

static esp_err_t h_bridge(httpd_req_t *r) {
    int fd = httpd_req_to_sockfd(r);
    if (r->method == HTTP_GET) { /* the handshake: the upgrade is done, this is the session's start */
        char why[96] = "";
        if (!origin_ok(r)) snprintf(why, sizeof why, "only pages from localhost (Console) may use the relay");
        if (!why[0] && !ws_authorised(r)) snprintf(why, sizeof why, "the panel's access code is needed in ?token=");
        if (!why[0] && s_bridge_fd >= 0) snprintf(why, sizeof why, "another Console (%s) has the radio", s_bridge_peer);
        if (!why[0] && !radio_product()) snprintf(why, sizeof why, "no radio on the head's USB");
        if (!why[0]) {
            struct sockaddr_in6 a;
            socklen_t al = sizeof a;
            s_bridge_peer[0] = 0;
            if (getpeername(fd, (struct sockaddr *)&a, &al) == 0) {
                if (a.sin6_family == AF_INET) inet_ntoa_r(((struct sockaddr_in *)&a)->sin_addr, s_bridge_peer, sizeof s_bridge_peer);
                else inet6_ntoa_r(a.sin6_addr, s_bridge_peer, sizeof s_bridge_peer);
            }
            if (!strncasecmp(s_bridge_peer, "::ffff:", 7)) memmove(s_bridge_peer, s_bridge_peer + 7, strlen(s_bridge_peer + 7) + 1);
            /* every report on its own, now: with Nagle on, each frame's payload (sent after its 2-byte header) waited
             * for the PC's delayed ACK, ~40 ms a report, and the update is stop-and-wait (Dec 9: 55 ms/packet) */
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            s_bridge_fd = fd;
            if (!radio_bridge_start(bridge_rx)) {
                s_bridge_fd = -1;
                snprintf(why, sizeof why, "the radio isn't free");
            }
        }
        if (why[0]) {
            char e[160];
            snprintf(e, sizeof e, "{\"error\":\"%s\"}", why);
            ws_text(fd, e);
            ESP_LOGW(TAG, "relay refused: %s", why);
            httpd_sess_trigger_close(s_srv, fd);
            return ESP_OK;
        }
        char hello[160];
        snprintf(hello, sizeof hello, "{\"bridge\":1,\"target\":\"hid\",\"name\":\"rm08head %s\",\"baud\":0}",
                 radio_product());
        ws_text(fd, hello);
        ESP_LOGI(TAG, "relay: Console at %s connected", s_bridge_peer);
        return ESP_OK;
    }
    uint8_t buf[256];
    httpd_ws_frame_t f = {.payload = buf};
    if (httpd_ws_recv_frame(r, &f, sizeof buf) != ESP_OK) return ESP_FAIL;
    if (fd != s_bridge_fd) return ESP_OK;
    if (f.type == HTTPD_WS_TYPE_BINARY) {
        if (!radio_bridge_send(buf, f.len)) ws_text(fd, "{\"closed\":\"the report didn't reach the radio\"}");
    } else if (f.type == HTTPD_WS_TYPE_TEXT) {
        buf[f.len < sizeof buf ? f.len : sizeof buf - 1] = 0;
        char *b = strstr((char *)buf, "\"baud\"");
        if (b) {
            char a[96];
            snprintf(a, sizeof a, "{\"baud\":%d,\"ok\":false,\"error\":\"USB has no rate\"}", atoi(strchr(b, ':') + 1));
            ws_text(fd, a);
        } else {
            ws_text(fd, "{\"error\":\"unknown control message\"}");
        }
    } else if (f.type == HTTPD_WS_TYPE_CLOSE) {
        bridge_end("Console closed it");
    }
    return ESP_OK;
}

static esp_err_t send_log(httpd_req_t *r, int prev) {
    char *b = NULL;
    size_t n = netlog_snapshot(prev, &b);
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_send(r, b ? b : "", n);
    free(b);
    return ESP_OK;
}
static esp_err_t h_log(httpd_req_t *r) { return send_log(r, 0); }
static esp_err_t h_log_prev(httpd_req_t *r) { return send_log(r, 1); }

static esp_err_t h_coredump(httpd_req_t *r) {
    size_t addr, size;
    if (esp_core_dump_image_check() != ESP_OK || esp_core_dump_image_get(&addr, &size) != ESP_OK) {
        httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "no core dump");
        return ESP_OK;
    }
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    httpd_resp_set_type(r, "application/octet-stream");
    char *buf = malloc(4096);
    for (size_t off = 0; off < size;) {
        size_t n = size - off < 4096 ? size - off : 4096;
        if (esp_partition_read(p, addr - p->address + off, buf, n) != ESP_OK) break;
        if (httpd_resp_send_chunk(r, buf, n) != ESP_OK) break;
        off += n;
    }
    free(buf);
    httpd_resp_send_chunk(r, NULL, 0);
    return ESP_OK;
}

static esp_err_t h_coredump_erase(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    esp_core_dump_image_erase();
    httpd_resp_sendstr(r, "erased\n");
    return ESP_OK;
}

/* The radio's screen as the head decoded it, as a 24-bit BMP. */
static esp_err_t h_mirror(httpd_req_t *r) {
    int w, h;
    const uint16_t *px = radio_mirror(&w, &h);
    if (!px) {
        httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "no mirror");
        return ESP_OK;
    }
    uint32_t row = w * 3, size = 54 + row * h;
    uint8_t hd[54] = {'B', 'M', size, size >> 8, size >> 16, size >> 24, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
                      w, w >> 8, 0, 0, h, h >> 8, 0, 0, 1, 0, 24, 0};
    httpd_resp_set_type(r, "image/bmp");
    httpd_resp_send_chunk(r, (const char *)hd, 54);
    uint8_t *line = malloc(row);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint16_t c = px[y * w + x];
            line[x * 3] = (c & 31) * 255 / 31;
            line[x * 3 + 1] = ((c >> 5) & 63) * 255 / 63;
            line[x * 3 + 2] = (c >> 11) * 255 / 31;
        }
        httpd_resp_send_chunk(r, (const char *)line, row);
    }
    free(line);
    httpd_resp_send_chunk(r, NULL, 0);
    return ESP_OK;
}

/* POST /backlight?pct=N (0-100); GET /display: backlight and the measured refresh rate. */
static esp_err_t h_backlight(httpd_req_t *r) {
    char q[32], v[8] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "pct", v, sizeof v);
    if (!v[0]) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "pct= required");
        return ESP_OK;
    }
    display_backlight(atoi(v));
    ESP_LOGI(TAG, "backlight %d%%", display_backlight_get());
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* POST /volume?pct=N */
static esp_err_t h_volume(httpd_req_t *r) {
    char q[32], v[8] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "pct", v, sizeof v);
    if (!v[0]) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "pct= required"); return ESP_OK; }
    audio_volume(atoi(v));
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

static esp_err_t h_audio(httpd_req_t *r) {
    char a[240], u[600], b[900];
    audio_stats(a, sizeof a);
    radio_audio_stats(u, sizeof u);
    snprintf(b, sizeof b, "{%s,\"usb\":\"%s\"}\n", a, u);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, b);
    return ESP_OK;
}

/* POST /audio/tone?hz=1000&ms=2000: the speaker path on its own */
static esp_err_t h_tone(httpd_req_t *r) {
    char q[48], hz[8] = "1000", ms[8] = "2000";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "hz", hz, sizeof hz);
        httpd_query_key_value(q, "ms", ms, sizeof ms);
    }
    audio_tone(atoi(hz), atoi(ms));
    httpd_resp_sendstr(r, "tone\n");
    return ESP_OK;
}

/* POST /audio/enable?on=0|1 (saved; applies at once) */
static esp_err_t h_audio_enable(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[16], v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "on", v, sizeof v);
    radio_audio_enable(v[0] == '1');
    httpd_resp_sendstr(r, radio_audio_enabled() ? "radio audio on\n" : "radio audio off\n");
    return ESP_OK;
}

/* ---- settings from the web page: the same calls as the panel's own settings page (settings.c) ---- */
static void ip_json(char *o, size_t n, const char *k, uint32_t a) {
    esp_ip4_addr_t x = {.addr = a};
    snprintf(o + strlen(o), n - strlen(o), "\"%s\":\"" IPSTR "\",", k, IP2STR(&x));
}

static void iface_json(char *o, size_t n, int iface) {
    net_cfg_t c;
    net_get_cfg(iface, &c);
    char ip[20];
    net_ip_str(iface, ip, sizeof ip);
    snprintf(o + strlen(o), n - strlen(o), "\"%s\":{\"static\":%s,\"now\":\"%s\",", iface == NET_WIFI ? "wifi" : "eth",
             c.static_ip ? "true" : "false", ip);
    ip_json(o, n, "ip", c.ip);
    ip_json(o, n, "mask", c.mask);
    ip_json(o, n, "gw", c.gw);
    ip_json(o, n, "dns", c.dns);
    if (iface == NET_WIFI) {
        char ssid[34], wip[20];
        int rssi;
        wifi_info(ssid, sizeof ssid, wip, sizeof wip, &rssi);
        snprintf(o + strlen(o), n - strlen(o), "\"ssid\":\"%s\",\"rssi\":%d,\"enabled\":%s,\"running\":%s}",
                 ssid, rssi, wifi_enabled() ? "true" : "false", wifi_running() ? "true" : "false"); /* SSIDs: no quotes */
    } else {
        /* present: false on boards without Ethernet (the page then hides it) */
        snprintf(o + strlen(o), n - strlen(o), "\"present\":%s,\"link\":%s,\"mbps\":%d}",
                 BOARD_HAS_ETH ? "true" : "false", eth_link_up() ? "true" : "false", eth_speed_mbps());
    }
}

/* GET /settings */
static esp_err_t h_settings(httpd_req_t *r) {
    char b[700] = "{";
    iface_json(b, sizeof b, NET_WIFI);
    strcat(b, ",");
    iface_json(b, sizeof b, NET_ETH);
    snprintf(b + strlen(b), sizeof b - strlen(b),
             ",\"audio\":%s,\"volume\":%d,\"backlight\":%d,\"speaker_off\":%s,\"speaker_radio\":%d}\n",
             radio_audio_enabled() ? "true" : "false", audio_get_volume(), display_backlight_get(),
             radio_speaker_off_wanted() ? "true" : "false", radio_speaker_off_state());
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, b);
    return ESP_OK;
}

/* POST /wifi/enable?on=0|1 (saved) */
static esp_err_t h_wifi_enable(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[16], v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "on", v, sizeof v);
    wifi_set_enabled(v[0] == '1');
    httpd_resp_sendstr(r, v[0] == '1' ? "Wi-Fi on\n" : "Wi-Fi off\n");
    return ESP_OK;
}

/* GET /wifi/scan: [{"ssid":..,"rssi":..,"open":..}] (blocks 2-3 s) */
static esp_err_t h_wifi_scan(httpd_req_t *r) {
    static wifi_net_t nets[20];
    int n = wifi_scan(nets, 20);
    char *b = malloc(20 * 80 + 8);
    if (!b) return ESP_FAIL;
    strcpy(b, "[");
    for (int i = 0; i < n; i++) {
        char ssid[66] = "";
        for (const char *p = nets[i].ssid, *e = ssid + sizeof ssid - 2; *p; p++) { /* JSON-safe */
            char *q = ssid + strlen(ssid);
            if (q >= e) break;
            if (*p == '"' || *p == '\\') { *q++ = '\\'; }
            if ((unsigned char)*p >= 32) { *q++ = *p; *q = 0; }
        }
        sprintf(b + strlen(b), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"open\":%s}", i ? "," : "", ssid, nets[i].rssi,
                nets[i].open ? "true" : "false");
    }
    strcat(b, "]\n");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, b);
    free(b);
    return ESP_OK;
}

/* POST /wifi/join, body "SSID\nPASSWORD" (in the body, not the URL, so the password stays out of logs) */
static esp_err_t h_wifi_join(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char b[140];
    int n = httpd_req_recv(r, b, sizeof b - 1);
    if (n <= 0) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "SSID\\nPASSWORD in the body"); return ESP_OK; }
    b[n] = 0;
    char *nl = strchr(b, '\n');
    const char *pass = "";
    if (nl) { *nl = 0; pass = nl + 1; }
    if (!b[0] || strlen(b) > 32 || strlen(pass) > 64) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad SSID or password");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "web: joining Wi-Fi \"%s\"", b);
    httpd_resp_sendstr(r, "joining: this page loses the panel if it was on Wi-Fi; find it at its new address\n");
    wifi_set_creds(b, pass);
    return ESP_OK;
}

/* POST /net?if=wifi|eth&dhcp=1   or   &ip=A&mask=M&gw=G&dns=D (static) */
static esp_err_t h_net(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[200], f[8] = "", v[20];
    if (httpd_req_get_url_query_str(r, q, sizeof q) != ESP_OK) q[0] = 0;
    httpd_query_key_value(q, "if", f, sizeof f);
    int iface = !strcmp(f, "wifi") ? NET_WIFI : !strcmp(f, "eth") ? NET_ETH : -1;
    if (iface < 0) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "if=wifi or if=eth"); return ESP_OK; }
    net_cfg_t c;
    net_get_cfg(iface, &c);
    if (httpd_query_key_value(q, "dhcp", v, sizeof v) == ESP_OK && v[0] == '1') {
        c.static_ip = false;
    } else {
        static const char *K[] = {"ip", "mask", "gw", "dns"};
        uint32_t *dst[] = {&c.ip, &c.mask, &c.gw, &c.dns};
        for (int i = 0; i < 4; i++) {
            v[0] = 0;
            httpd_query_key_value(q, K[i], v, sizeof v);
            esp_ip4_addr_t a = {0};
            if (v[0] && esp_netif_str_to_ip4(v, &a) != ESP_OK) {
                httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "an address isn't one");
                return ESP_OK;
            }
            if (v[0] || i >= 2) *dst[i] = a.addr; /* gateway and DNS may be left empty */
        }
        if (!c.ip || !c.mask) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "ip and mask are needed"); return ESP_OK; }
        c.static_ip = true;
    }
    ESP_LOGI(TAG, "web: %s to %s", f, c.static_ip ? "a static address" : "DHCP");
    httpd_resp_sendstr(r, net_set_cfg(iface, &c) ? "ok\n" : "not saved\n");
    return ESP_OK;
}

/* GET /panel.bmp: the panel's whole screen as shown (24-bit BMP, bottom-up rows) */
static esp_err_t h_panel_bmp(httpd_req_t *r) {
    if (!BOARD_HAS_DISPLAY) { httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "this board has no screen"); return ESP_OK; }
    static uint16_t row[DISP_W];
    static uint8_t out[DISP_W * 3];
    uint8_t hd[54] = {'B', 'M'};
    uint32_t img = DISP_W * 3 * DISP_H, v;
    v = 54 + img; memcpy(hd + 2, &v, 4);
    v = 54; memcpy(hd + 10, &v, 4);
    v = 40; memcpy(hd + 14, &v, 4);
    v = DISP_W; memcpy(hd + 18, &v, 4);
    v = DISP_H; memcpy(hd + 22, &v, 4);
    hd[26] = 1; hd[28] = 24;
    memcpy(hd + 34, &img, 4);
    /* the whole screen copied first (under the display lock), so a slow download doesn't mix frames drawn while
     * it goes out; row by row from the live screen only if PSRAM is short */
    uint16_t *snap = heap_caps_malloc(DISP_W * DISP_H * 2, MALLOC_CAP_SPIRAM);
    if (snap) {
        display_lock();
        for (int y = 0; y < DISP_H; y++) display_read_row(y, snap + y * DISP_W);
        display_unlock();
    }
    httpd_resp_set_type(r, "image/bmp");
    httpd_resp_send_chunk(r, (const char *)hd, sizeof hd);
    for (int y = DISP_H - 1; y >= 0; y--) {
        if (snap) memcpy(row, snap + y * DISP_W, sizeof row);
        else display_read_row(y, row);
        for (int x = 0; x < DISP_W; x++) {
            uint16_t p = row[x];
            out[x * 3] = (p & 0x1F) << 3;
            out[x * 3 + 1] = (p >> 5 & 0x3F) << 2;
            out[x * 3 + 2] = (p >> 11) << 3;
        }
        if (httpd_resp_send_chunk(r, (const char *)out, sizeof out) != ESP_OK) { free(snap); return ESP_FAIL; }
    }
    free(snap);
    return httpd_resp_send_chunk(r, NULL, 0);
}

/* POST /c6/ota?sha256=HEX[&activate=1]: a new firmware image for the ESP32-C6 (the Wi-Fi co-processor), streamed to
 * it over the hosted link. The body's SHA-256 must match before the C6 is told the image is complete; with
 * activate=1 the C6 then boots it (and this head's Wi-Fi may stop until the head runs a matching esp_hosted). */
static esp_err_t h_c6_ota(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[160], want[72] = "", act[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "sha256", want, sizeof want);
        httpd_query_key_value(q, "activate", act, sizeof act);
    }
    if (strlen(want) != 64 || r->content_len < 65536) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "sha256= (64 hex) and the image as the body");
        return ESP_OK;
    }
    ESP_LOGW(TAG, "C6: %u bytes of new firmware: begin", (unsigned)r->content_len);
    esp_err_t e = esp_hosted_slave_ota_begin();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "C6: OTA begin %s", esp_err_to_name(e));
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "C6 OTA begin failed");
        return ESP_OK;
    }
    static uint8_t buf[1024];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    size_t left = r->content_len, done = 0;
    bool first = true;
    while (left) {
        int n = httpd_req_recv(r, (char *)buf, left < sizeof buf ? left : sizeof buf);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { e = ESP_FAIL; break; }
        if (first && (n < 13 || buf[0] != 0xE9 || buf[12] != 0x0D)) { /* an app image, for chip id 0x0D (ESP32-C6) */
            ESP_LOGE(TAG, "C6: not an ESP32-C6 app image");
            e = ESP_ERR_INVALID_ARG;
            break;
        }
        first = false;
        mbedtls_sha256_update(&sha, buf, n);
        if ((e = esp_hosted_slave_ota_write(buf, n)) != ESP_OK) { ESP_LOGE(TAG, "C6: write at %u: %s", (unsigned)done, esp_err_to_name(e)); break; }
        left -= n;
        done += n;
        if (done % (128 * 1024) < (size_t)n) ESP_LOGI(TAG, "C6: %u KB sent", (unsigned)(done / 1024));
    }
    uint8_t got[32];
    mbedtls_sha256_finish(&sha, got);
    mbedtls_sha256_free(&sha);
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", got[i]);
    if (e == ESP_OK && strcasecmp(hex, want)) { ESP_LOGE(TAG, "C6: SHA-256 %s, wanted %s: not used", hex, want); e = ESP_ERR_INVALID_CRC; }
    if (e != ESP_OK) { /* never ended: the C6 keeps booting what it has */
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "C6 image not taken (see /log)");
        return ESP_OK;
    }
    if ((e = esp_hosted_slave_ota_end()) != ESP_OK) {
        ESP_LOGE(TAG, "C6: OTA end %s", esp_err_to_name(e));
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "C6 OTA end failed");
        return ESP_OK;
    }
    ESP_LOGW(TAG, "C6: image complete and checked (%u bytes)", (unsigned)done);
    if (act[0] == '1') {
        httpd_resp_sendstr(r, "ok: activating; the C6 restarts into the new firmware\n");
        vTaskDelay(pdMS_TO_TICKS(300));
        e = esp_hosted_slave_ota_activate();
        ESP_LOGW(TAG, "C6: activate %s", esp_err_to_name(e));
    } else httpd_resp_sendstr(r, "ok: image complete (not activated)\n");
    return ESP_OK;
}

/* POST /night?on=1|0: the panel's night mode (red on black, dimmer) */
static esp_err_t h_night(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[24], v[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "on", v, sizeof v);
    if (v[0] != '0' && v[0] != '1') { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "on=0|1"); return ESP_OK; }
    ui_request_night(v[0] == '1');
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* POST /page?name=touch|radio: the panel's view (remembered) */
static esp_err_t h_page(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[32], v[8] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "name", v, sizeof v);
    if (strcmp(v, "touch") && strcmp(v, "radio")) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "name=touch|radio"); return ESP_OK; }
    ui_request_page(!strcmp(v, "touch"));
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

static esp_err_t h_display(httpd_req_t *r) {
    uint32_t f0 = display_frames();
    vTaskDelay(pdMS_TO_TICKS(1000));
    uint32_t f1 = display_frames();
    char b[96];
    snprintf(b, sizeof b, "{\"backlight\":%d,\"fps\":%lu,\"frames\":%lu}\n", display_backlight_get(),
             (unsigned long)(f1 - f0), (unsigned long)f1);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, b);
    return ESP_OK;
}

/* POST /radio/debug?do=handshake|screen0|screen1|screen2|bulk|bulkstatus */
static esp_err_t h_radio_debug(httpd_req_t *r) {
    char q[48], v[16] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "do", v, sizeof v);
    if (!strcmp(v, "handshake")) radio_debug(0x100);
    else if (!strncmp(v, "screen", 6) && v[6] >= '0' && v[6] <= '2') radio_debug(v[6] - '0');
    else if (!strcmp(v, "bulk")) radio_debug(0x200);       /* arg 3, and stay on bulk (no fallback) */
    else if (!strcmp(v, "bulkstatus")) radio_debug(0x201); /* GET_STATUS on the bulk endpoint */
    else { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "do=handshake|screen0|screen1|screen2|bulk|bulkstatus"); return ESP_OK; }
    httpd_resp_sendstr(r, "queued\n");
    return ESP_OK;
}

static esp_err_t h_reboot(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    httpd_resp_sendstr(r, "rebooting\n");
    xTaskCreate(reboot_later, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t h_wifi(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[200], ssid[33] = "", pass[65] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "ssid", ssid, sizeof ssid);
        httpd_query_key_value(q, "pass", pass, sizeof pass);
    }
    if (!ssid[0]) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "ssid= required");
        return ESP_OK;
    }
    httpd_resp_sendstr(r, wifi_set_creds(ssid, pass) ? "saved; reconnecting\n" : "failed\n");
    return ESP_OK;
}

/* The app descriptor sits right after the image header and the first segment header. */
#define DESC_OFF (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

static esp_err_t h_ota(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    /* installing restarts the head: never while Console holds the radio or a radio update is under way (it would cut
     * the update off; Dec 9). ?force=1 overrides, for a head that is stuck. */
    radio_update_t u;
    radio_update_state(&u);
    bool busy = radio_bridge_active() || u.phase == UPD_ENTERING || u.phase == UPD_SENDING ||
                u.phase == UPD_FINISHING || (radio_product() && strcmp(radio_product(), "Ferrite") != 0);
    char q[24], f[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "force", f, sizeof f);
    if (busy && f[0] != '1') {
        ESP_LOGW(TAG, "OTA refused: the radio is busy with Ferrite Console");
        httpd_resp_set_status(r, "409 Conflict");
        httpd_resp_set_hdr(r, "Connection", "close");
        httpd_resp_sendstr(r, "the radio is busy with Ferrite Console (relay or update): try again when it's done\n");
        /* ESP_FAIL closes the connection without reading the rest of the upload: draining 1.8 MB here held this
         * server task (the relay's too) for seconds, and Console gave its update up (Dec 9) */
        return ESP_FAIL;
    }
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next || r->content_len < DESC_OFF + sizeof(esp_app_desc_t) || r->content_len > next->size) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad size or no OTA slot");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "OTA: %u bytes into %s", (unsigned)r->content_len, next->label);
    /* flash writes stall the panel's scan-out: blank it instead of letting it flash (back on at the next boot,
     * or now if the update fails) */
    int bl = display_backlight_get();
    display_backlight(0);
    esp_ota_handle_t h = 0;
    char *buf = malloc(8192);
    size_t got = 0;
    bool checked = false, ok = true;
    const char *why = "write failed";
    while (got < r->content_len) {
        int n = httpd_req_recv(r, buf, 8192);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { ok = false; why = "receive failed"; break; }
        if (!checked) {
            /* first chunk is 8 KB, always past the descriptor */
            const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + DESC_OFF);
            if ((size_t)n < DESC_OFF + sizeof *d || d->magic_word != ESP_APP_DESC_MAGIC_WORD ||
                strcmp(d->project_name, esp_app_get_description()->project_name) != 0) {
                ok = false;
                why = "not an rm08head image";
                break;
            }
            ESP_LOGI(TAG, "OTA: new version %s (built %s %s)", d->version, d->date, d->time);
            if (esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { ok = false; break; }
            checked = true;
        }
        if (esp_ota_write(h, buf, n) != ESP_OK) { ok = false; break; }
        got += n;
    }
    free(buf);
    if (ok && esp_ota_end(h) != ESP_OK) { ok = false; why = "image failed verification"; h = 0; }
    else if (!ok && h) esp_ota_abort(h);
    if (ok && esp_ota_set_boot_partition(next) != ESP_OK) { ok = false; why = "set boot partition failed"; }
    if (!ok) {
        ESP_LOGE(TAG, "OTA failed: %s", why);
        display_backlight(bl);
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, why);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "OTA done; rebooting into %s (it must check in within 90 s or it rolls back)", next->label);
    httpd_resp_sendstr(r, "ok; rebooting\n");
    xTaskCreate(reboot_later, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

/* TEST (ble.c, the ble-test build): GET /ble the scan and the radio's state; POST /ble/scan, /ble/connect?addr=,
 * /ble/disconnect */
static esp_err_t h_ble(httpd_req_t *r) {
    char *b = malloc(3072);
    if (!b) return httpd_resp_send_500(r);
    int n = ble_status_json(b, 3072);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_send(r, b, n);
    free(b);
    return ESP_OK;
}

static esp_err_t h_ble_do(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    const char *err = NULL;
    if (strstr(r->uri, "/ble/scan")) err = ble_scan();
    else if (strstr(r->uri, "/ble/disconnect")) ble_disconnect(false);
    else if (strstr(r->uri, "/ble/forget")) ble_disconnect(true);
    else {
        char q[64], a[24] = "";
        if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "addr", a, sizeof a);
        err = ble_connect(a);
    }
    if (err) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, err); return ESP_OK; }
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* ---- the live view for the page (D2): the slots' cards, the state record and the band scope, from the same data
 * the panel draws from. GET /radio.json; the page asks a few times a second. ---- */
static const char *const CARD_KEYS[] = {"head", "state", "freq", "name", "mode", "tone", "shift", "power", "s"};

static void card_json(cJSON *arr, int line) {
    cJSON *c = cJSON_CreateObject();
    char v[64];
    if (hc_lv_token(line, 1, v, sizeof v) >= 0) cJSON_AddStringToObject(c, "slot", v);
    for (size_t k = 0; k < sizeof CARD_KEYS / sizeof *CARD_KEYS; k++) {
        if (hc_lv_value(line, CARD_KEYS[k], v, sizeof v) < 0) v[0] = 0;
        cJSON_AddStringToObject(c, CARD_KEYS[k], v);
    }
    const char *nums[] = {"meter", "active", "rx", "scan"};
    for (size_t k = 0; k < 4; k++) {
        if (hc_lv_value(line, nums[k], v, sizeof v) < 0) v[0] = 0;
        cJSON_AddNumberToObject(c, nums[k], atoi(v));
    }
    cJSON_AddItemToArray(arr, c);
}

static esp_err_t h_radio_json(httpd_req_t *r) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "connected", radio_connected());
    cJSON_AddStringToObject(o, "status", radio_status());
    cJSON *cards = cJSON_AddArrayToObject(o, "cards");
    if (radio_live_ok()) {
        radio_live_lock();
        for (int i = hc_lv_find("card", 0); i >= 0; i = hc_lv_find("card", i + 1)) card_json(cards, i);
        radio_live_unlock();
    }
    hc_state_t st;
    if (radio_state(&st)) {
        cJSON *j = cJSON_AddObjectToObject(o, "state");
        cJSON_AddNumberToObject(j, "active", st.active);
        cJSON_AddNumberToObject(j, "flags", st.flags);
        cJSON_AddNumberToObject(j, "battery_pct", st.battery_pct);
        cJSON *sl = cJSON_AddArrayToObject(j, "slots");
        for (int i = 0; i < 3; i++) {
            cJSON *x = cJSON_CreateObject();
            cJSON_AddNumberToObject(x, "hz", st.slots[i].hz);
            cJSON_AddNumberToObject(x, "flags", st.slots[i].flags);
            cJSON_AddNumberToObject(x, "mode", st.slots[i].mode);
            cJSON_AddNumberToObject(x, "power", st.slots[i].power);
            cJSON_AddNumberToObject(x, "channel", st.slots[i].channel);
            cJSON_AddNumberToObject(x, "zone", st.slots[i].zone);
            cJSON_AddNumberToObject(x, "dbm", st.slots[i].has_signal ? st.slots[i].dbm : -200);
            cJSON_AddStringToObject(x, "name", st.slots[i].name);
            cJSON_AddItemToArray(sl, x);
        }
    }
    static radio_scope_t sc; /* 0.4 KB: off the handler's stack (one server task) */
    if (radio_scope_get(&sc)) {
        cJSON *j = cJSON_AddObjectToObject(o, "scope");
        cJSON_AddBoolToObject(j, "unsupported", sc.unsupported);
        cJSON_AddNumberToObject(j, "flags", sc.flags);
        cJSON_AddNumberToObject(j, "centre10", sc.centre10);
        cJSON_AddNumberToObject(j, "step10", sc.step10);
        cJSON_AddNumberToObject(j, "bars", sc.bars);
        cJSON_AddNumberToObject(j, "per", sc.per);
        cJSON_AddNumberToObject(j, "listen10", sc.listen10);
        cJSON_AddNumberToObject(j, "sweeps", sc.sweeps);
        cJSON_AddNumberToObject(j, "seq", sc.seq);
        cJSON_AddStringToObject(j, "why", sc.why);
        cJSON *lv = cJSON_AddArrayToObject(j, "levels"); /* dBm + 160 a group, 0 not reachable */
        for (int i = 0; i < sc.nlevels; i++) cJSON_AddItemToArray(lv, cJSON_CreateNumber(sc.levels[i]));
    }
    char *t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    httpd_resp_sendstr(r, t ? t : "{}");
    cJSON_free(t);
    return ESP_OK;
}

/* POST /cmd, the body one line: the radio's text commands the panel itself may send (radio.c's allowlist: slot,
 * set, dump, xb, choices; nothing that writes memory or keys the radio). Waits for the answer, 3 s at most. */
/* one text command to the radio and its answer (the httpd task waits: one at a time). 0: not sent (403 sent) */
static char s_ans[16384]; /* a dump is a few KB */
static int run_cmd(httpd_req_t *r, const char *line, int *rc) {
    bool dump = !strcmp(line, "dump");
    int t = radio_cmd(line, dump ? "# Zones" : NULL);
    if (!t) {
        httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, radio_connected() ? "not a command the panel sends" : "no radio");
        return 0;
    }
    *rc = RC_PENDING;
    s_ans[0] = 0;
    for (int i = 0; i < (dump ? 160 : 60) && *rc == RC_PENDING; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
        *rc = radio_cmd_result(t, s_ans, sizeof s_ans);
    }
    return t;
}
static const char *rc_word(int rc) { return rc == RC_OK ? "ok" : rc == RC_REFUSED ? "refused" : rc == RC_GONE ? "busy" : "timeout"; }

static esp_err_t h_cmd(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char line[129];
    int n = r->content_len < sizeof line - 1 ? httpd_req_recv(r, line, r->content_len) : -1;
    if (n <= 0) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "one command line in the body"); return ESP_OK; }
    line[n] = 0;
    line[strcspn(line, "\r\n")] = 0;
    int rc;
    if (!run_cmd(r, line, &rc)) return ESP_OK;
    const char *ans = s_ans;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", rc_word(rc));
    cJSON_AddStringToObject(o, "text", rc == RC_OK || rc == RC_REFUSED ? ans : "");
    char *s2 = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, s2 ? s2 : "{}");
    cJSON_free(s2);
    return ESP_OK;
}

/* POST /radio/settings?op=list | op=choices&path=0+7+1+1: the radio's settings (its `dump`) and a setting's values
 * (`choices`), parsed as the panel's Settings page does (touchview.c); changing one is /cmd's `set PATH VALUE` */
static esp_err_t h_rsettings(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[96], op[12] = "", path[24] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "op", op, sizeof op);
        httpd_query_key_value(q, "path", path, sizeof path);
    }
    for (char *c = path; *c; c++) if (*c == '+') *c = ' ';
    bool list = !strcmp(op, "list");
    if (!list && (strcmp(op, "choices") || !path[0])) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "op=list|choices&path="); return ESP_OK; }
    char line[48];
    if (list) strcpy(line, "dump");
    else snprintf(line, sizeof line, "choices %s", path);
    int rc;
    if (!run_cmd(r, line, &rc)) return ESP_OK;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "result", rc_word(rc));
    if (rc != RC_OK) cJSON_AddStringToObject(o, "text", rc == RC_REFUSED ? s_ans : "");
    else if (list) {
        cJSON *a = cJSON_AddArrayToObject(o, "items");
        char p[16], name[48], val[48];
        bool note;
        for (int i = 0; tvp_setting(s_ans, i, p, sizeof p, name, sizeof name, val, sizeof val, &note); i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "path", p);
            cJSON_AddStringToObject(it, "name", name);
            cJSON_AddStringToObject(it, "val", val);
            cJSON_AddBoolToObject(it, "radio", note);                       /* changes only on the radio */
            cJSON_AddBoolToObject(it, "blocked", tvp_setting_blocked(p)); /* the panel leaves it to the radio */
            cJSON_AddItemToArray(a, it);
        }
    } else {
        char what[96], v[64];
        bool now;
        if (tvp_choice_typed(s_ans, what, sizeof what)) cJSON_AddStringToObject(o, "typed", what);
        cJSON *a = cJSON_AddArrayToObject(o, "values");
        for (int i = 0; tvp_choice(s_ans, i, v, sizeof v, &now); i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "v", v);
            cJSON_AddBoolToObject(it, "now", now);
            cJSON_AddItemToArray(a, it);
        }
    }
    char *s2 = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, s2 ? s2 : "{}");
    cJSON_free(s2);
    return ESP_OK;
}

/* POST /scope?op=start&centre10=&step10=&bars= | op=stop | op=read: the radio's band scope (LINK-84) */
static esp_err_t h_scope(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[96], op[8] = "", a[16] = "", b[16] = "", c[16] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "op", op, sizeof op);
        httpd_query_key_value(q, "centre10", a, sizeof a);
        httpd_query_key_value(q, "step10", b, sizeof b);
        httpd_query_key_value(q, "bars", c, sizeof c);
    }
    if (!radio_connected()) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "no radio"); return ESP_OK; }
    if (!strcmp(op, "start")) radio_scope_start(strtoul(a, NULL, 10), atoi(b), atoi(c));
    else if (!strcmp(op, "stop")) radio_scope_stop();
    else if (!strcmp(op, "read")) radio_scope_read();
    else { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "op=start|stop|read"); return ESP_OK; }
    httpd_resp_sendstr(r, "ok\n");
    return ESP_OK;
}

/* POST /tune?slot=0..2&hz=&active=1: tune a slot (the scope's tap), its mode kept */
static esp_err_t h_tune(httpd_req_t *r) {
    if (!authorised(r)) return ESP_OK;
    char q[64], sl[4] = "", hz[16] = "", ac[4] = "";
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        httpd_query_key_value(q, "slot", sl, sizeof sl);
        httpd_query_key_value(q, "hz", hz, sizeof hz);
        httpd_query_key_value(q, "active", ac, sizeof ac);
    }
    int s = atoi(sl);
    unsigned long f = strtoul(hz, NULL, 10);
    if (s < 0 || s > 2 || f < 1000000UL || f > 1300000000UL) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "slot=0..2, hz 1 MHz to 1.3 GHz");
        return ESP_OK;
    }
    httpd_resp_sendstr(r, radio_tune(s, f, -1, ac[0] == '1') ? "ok\n" : "busy\n");
    return ESP_OK;
}

static const httpd_uri_t URIS[] = {
    {.uri = "/", .method = HTTP_GET, .handler = h_root},
    {.uri = "/info", .method = HTTP_GET, .handler = h_info},
    {.uri = "/status", .method = HTTP_GET, .handler = h_status},
    {.uri = "/radio.json", .method = HTTP_GET, .handler = h_radio_json},
    {.uri = "/cmd", .method = HTTP_POST, .handler = h_cmd},
    {.uri = "/scope", .method = HTTP_POST, .handler = h_scope},
    {.uri = "/tune", .method = HTTP_POST, .handler = h_tune},
    {.uri = "/radio/settings", .method = HTTP_POST, .handler = h_rsettings},
    {.uri = "/live", .method = HTTP_GET, .handler = h_live},
    {.uri = "/key", .method = HTTP_POST, .handler = h_key},
    {.uri = "/knob", .method = HTTP_POST, .handler = h_knob},
    {.uri = "/ptt", .method = HTTP_POST, .handler = h_ptt},
    {.uri = "/speaker", .method = HTTP_POST, .handler = h_speaker},
    {.uri = "/buttons.json", .method = HTTP_GET, .handler = h_buttons},
    {.uri = "/log", .method = HTTP_GET, .handler = h_log},
    {.uri = "/log/prev", .method = HTTP_GET, .handler = h_log_prev},
    {.uri = "/coredump", .method = HTTP_GET, .handler = h_coredump},
    {.uri = "/coredump/erase", .method = HTTP_POST, .handler = h_coredump_erase},
    {.uri = "/mirror.bmp", .method = HTTP_GET, .handler = h_mirror},
    {.uri = "/backlight", .method = HTTP_POST, .handler = h_backlight},
    {.uri = "/display", .method = HTTP_GET, .handler = h_display},
    {.uri = "/panel.bmp", .method = HTTP_GET, .handler = h_panel_bmp},
    {.uri = "/page", .method = HTTP_POST, .handler = h_page},
    {.uri = "/night", .method = HTTP_POST, .handler = h_night},
    {.uri = "/c6/ota", .method = HTTP_POST, .handler = h_c6_ota},
    {.uri = "/volume", .method = HTTP_POST, .handler = h_volume},
    {.uri = "/audio", .method = HTTP_GET, .handler = h_audio},
    {.uri = "/audio/tone", .method = HTTP_POST, .handler = h_tone},
    {.uri = "/audio/enable", .method = HTTP_POST, .handler = h_audio_enable},
    {.uri = "/settings", .method = HTTP_GET, .handler = h_settings},
    {.uri = "/wifi/scan", .method = HTTP_GET, .handler = h_wifi_scan},
    {.uri = "/wifi/join", .method = HTTP_POST, .handler = h_wifi_join},
    {.uri = "/wifi/enable", .method = HTTP_POST, .handler = h_wifi_enable},
    {.uri = "/net", .method = HTTP_POST, .handler = h_net},
    {.uri = "/radio/debug", .method = HTTP_POST, .handler = h_radio_debug},
    {.uri = "/reboot", .method = HTTP_POST, .handler = h_reboot},
    {.uri = "/wifi", .method = HTTP_POST, .handler = h_wifi},
    {.uri = "/ota", .method = HTTP_POST, .handler = h_ota},
    {.uri = "/ble", .method = HTTP_GET, .handler = h_ble},
    {.uri = "/ble/scan", .method = HTTP_POST, .handler = h_ble_do},
    {.uri = "/ble/connect", .method = HTTP_POST, .handler = h_ble_do},
    {.uri = "/ble/disconnect", .method = HTTP_POST, .handler = h_ble_do},
    {.uri = "/ble/forget", .method = HTTP_POST, .handler = h_ble_do},
    {.uri = "/listen", .method = HTTP_GET, .handler = h_listen, .is_websocket = true WS_OPEN(h_listen)},
    {.uri = "/talk", .method = HTTP_GET, .handler = h_talk, .is_websocket = true WS_OPEN(h_talk)},
    {.uri = "/screen", .method = HTTP_GET, .handler = h_screen, .is_websocket = true WS_OPEN(h_screen)},
};

/* the same pages and sockets on both servers; the Console relay (/bridge) on plain http only (Console's ws://) */
static void register_all(httpd_handle_t s, bool secure) {
    for (size_t i = 0; i < sizeof URIS / sizeof URIS[0]; i++) httpd_register_uri_handler(s, &URIS[i]);
    mcp_register(s);
    if (!secure) {
        httpd_uri_t ws = {.uri = "/bridge", .method = HTTP_GET, .handler = h_bridge, .is_websocket = true,
                          .handle_ws_control_frames = true WS_OPEN(h_bridge)};
        httpd_register_uri_handler(s, &ws);
    }
}

void web_start(void) {
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.max_uri_handlers = 64;
    c.close_fn = sess_closed;
    c.stack_size = 8192;
    c.recv_wait_timeout = 10;
    c.lru_purge_enable = true;
    c.max_open_sockets = 9;
    httpd_handle_t s;
    if (httpd_start(&s, &c) != ESP_OK) {
        ESP_LOGE(TAG, "http server failed");
        return;
    }
    s_srv = s;
    register_all(s, false);
    xTaskCreate(screen_task, "screen", 4096, NULL, 4, NULL);
    s_listen_buf = xStreamBufferCreate(16000, 1); /* half a second */
    xTaskCreate(listen_task, "listen", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "http server on port 80");

    /* https on 443, with the panel's own self-signed certificate (tls.c): browsers allow the mic (/talk) only on a
     * secure page */
    const char *cert, *key;
    if (!tls_identity(&cert, &key)) { ESP_LOGW(TAG, "https: no certificate"); return; }
    httpd_ssl_config_t sc = HTTPD_SSL_CONFIG_DEFAULT();
    sc.servercert = (const uint8_t *)cert;
    sc.servercert_len = strlen(cert) + 1;
    sc.prvtkey_pem = (const uint8_t *)key;
    sc.prvtkey_len = strlen(key) + 1;
    sc.httpd.max_uri_handlers = 64;
    sc.httpd.close_fn = sess_closed;
    sc.httpd.stack_size = 10240;
    sc.httpd.recv_wait_timeout = 10;
    sc.httpd.lru_purge_enable = true;
    sc.httpd.max_open_sockets = 5;
    sc.httpd.ctrl_port = 32769;
    httpd_handle_t ss;
    if (httpd_ssl_start(&ss, &sc) != ESP_OK) { ESP_LOGE(TAG, "https server failed"); return; }
    register_all(ss, true);
    ESP_LOGI(TAG, "https server on port 443");
}

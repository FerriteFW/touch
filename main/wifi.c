#include "wifi.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "wifi";
static esp_netif_t *s_netif;
static wifi_up_cb s_cb;
static volatile bool s_ip;
static bool s_cb_done;
static volatile bool s_inited; /* esp_wifi_init done: nothing asks the co-processor about Wi-Fi before */
static char s_ssid[33];
static int s_fails;
static esp_timer_handle_t s_retry;

/* Wi-Fi can be turned off (NVS "head"/"wifi_off"): Ethernet may carry the head, or the screen may be used with no
 * network at all. Off is off: nothing turns it back on but the On button (the panel's settings page always can). */
static bool s_want_off;         /* the saved choice */
static volatile bool s_running; /* the radio's on */

static void retry(void *arg) {
    if (s_ssid[0] && s_running) esp_wifi_connect();
}

static void radio_on(bool on) {
    if (!s_inited) { s_running = false; return; } /* applied when Wi-Fi comes up */
    if (on == s_running) return;
    s_running = on;
    if (on) {
        ESP_LOGI(TAG, "Wi-Fi on");
        s_fails = 0;
        esp_wifi_start(); /* STA_START connects */
    } else {
        ESP_LOGI(TAG, "Wi-Fi off");
        esp_timer_stop(s_retry);
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_ip = false;
    }
}

bool wifi_enabled(void) { return !s_want_off; }
bool wifi_running(void) { return s_running; }
bool wifi_set_enabled(bool on) {
    s_want_off = !on;
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "wifi_off", s_want_off);
        nvs_commit(h);
        nvs_close(h);
    }
    radio_on(on);
    return true;
}

static void load_creds(wifi_config_t *wc) {
    memset(wc, 0, sizeof *wc);
    nvs_handle_t h;
    size_t n;
    bool ok = false;
    if (nvs_open("wifi", NVS_READONLY, &h) == ESP_OK) {
        n = sizeof wc->sta.ssid;
        if (nvs_get_str(h, "ssid", (char *)wc->sta.ssid, &n) == ESP_OK) {
            n = sizeof wc->sta.password;
            if (nvs_get_str(h, "pass", (char *)wc->sta.password, &n) != ESP_OK) wc->sta.password[0] = 0;
            ok = true;
        }
        nvs_close(h);
    }
    if (!ok) {
        strlcpy((char *)wc->sta.ssid, CONFIG_RM08HEAD_WIFI_SSID, sizeof wc->sta.ssid);
        strlcpy((char *)wc->sta.password, CONFIG_RM08HEAD_WIFI_PASS, sizeof wc->sta.password);
    }
    wc->sta.threshold.authmode = wc->sta.password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc->sta.pmf_cfg.capable = true;
    /* every channel, then the strongest access point with the name (Dec 9: it joined the first one found, a far one
     * at -75 dBm with a near one at -38) */
    wc->sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc->sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    strlcpy(s_ssid, (char *)wc->sta.ssid, sizeof s_ssid);
    ESP_LOGI(TAG, "credentials from %s: ssid \"%s\"", ok ? "NVS" : "build", s_ssid);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_ssid[0]) esp_wifi_connect();
        else ESP_LOGW(TAG, "no Wi-Fi credentials: on the serial console type  wifi <ssid> <password>");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        net_apply(NET_WIFI); /* a static address goes on now (DHCP runs by itself) */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        s_ip = false;
        s_fails++;
        if (!s_running) return; /* turned off */
        ESP_LOGW(TAG, "disconnected (reason %d), retry %d", d->reason, s_fails);
        /* back off up to ~10 s; never give up (the head lives in a car or shack) */
        esp_timer_stop(s_retry);
        esp_timer_start_once(s_retry, s_fails < 5 ? 500000 : 10000000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
        s_ip = true;
        s_fails = 0;
        if (!s_cb_done && s_cb) {
            s_cb_done = true;
            s_cb();
        }
    }
}

/* Wi-Fi up over the co-processor; false: esp_wifi_init refused (the hosted link not ready yet) */
static bool bring_up(void) {
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t e = esp_wifi_init(&cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi didn't start: esp_wifi_init %s (0x%x)", esp_err_to_name(e), e);
        return false;
    }
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    wifi_config_t wc;
    load_creds(&wc);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    nvs_handle_t h;
    uint8_t off = 0;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "wifi_off", &off); nvs_close(h); }
    s_want_off = off;
    if (s_want_off) {
        ESP_LOGI(TAG, "Wi-Fi is set off (On in the panel's settings turns it back on)");
    } else {
        s_running = true;
        ESP_ERROR_CHECK(esp_wifi_start());
    }
    esp_wifi_set_ps(WIFI_PS_NONE); /* low latency for the remote UI */
    s_inited = true;
    return true;
}

/* esp_wifi_init refused: again every 5 s (Ethernet carries on meanwhile) */
static void bring_up_task(void *arg) {
    for (int n = 1;; n++) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        ESP_LOGW(TAG, "Wi-Fi: starting again (%d)", n);
        if (bring_up()) break;
    }
    vTaskDelete(NULL);
}

void wifi_start(wifi_up_cb on_first_ip) {
    s_cb = on_first_ip;
    const esp_timer_create_args_t ta = {.callback = retry, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_retry));
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, CONFIG_RM08HEAD_HOSTNAME);
    if (!bring_up()) xTaskCreate(bring_up_task, "wifi_up", 4096, NULL, 3, NULL);
}

bool wifi_set_creds(const char *ssid, const char *pass) {
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_str(h, "ssid", ssid) == ESP_OK && nvs_set_str(h, "pass", pass) == ESP_OK &&
              nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (!ok) return false;
    ESP_LOGI(TAG, "saved new credentials for \"%s\"; reconnecting", ssid);
    if (!s_inited) { s_want_off = false; return true; } /* used when Wi-Fi comes up */
    wifi_config_t wc;
    load_creds(&wc);
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    s_fails = 0;
    if (!s_running) wifi_set_enabled(true); /* joining a network means wanting Wi-Fi */
    else esp_wifi_connect();
    return true;
}

bool wifi_has_ip(void) { return s_ip; }

void wifi_describe(char *out, size_t n) {
    esp_netif_ip_info_t ip = {0};
    if (s_netif) esp_netif_get_ip_info(s_netif, &ip);
    wifi_ap_record_t ap = {0};
    int rssi = s_inited && s_ip && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    snprintf(out, n, "\"ssid\":\"%s\",\"ip\":\"" IPSTR "\",\"rssi\":%d", s_ssid, IP2STR(&ip.ip), rssi);
}

void wifi_info(char *ssid, size_t sn, char *ip, size_t ipn, int *rssi) {
    esp_netif_ip_info_t a = {0};
    if (s_netif) esp_netif_get_ip_info(s_netif, &a);
    wifi_ap_record_t ap = {0};
    *rssi = s_inited && s_ip && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    snprintf(ssid, sn, "%s", s_ssid);
    if (a.ip.addr) snprintf(ip, ipn, IPSTR, IP2STR(&a.ip));
    else snprintf(ip, ipn, "none yet");
}

esp_netif_t *wifi_netif(void) { return s_netif; }

/* a scan for the settings page: up to max networks, strongest first, each SSID once */
int wifi_scan(wifi_net_t *out, int max) {
    wifi_scan_config_t sc = {.show_hidden = false};
    if (!s_inited || esp_wifi_scan_start(&sc, true) != ESP_OK) return -1;
    uint16_t n = 24;
    wifi_ap_record_t *r = calloc(n, sizeof *r);
    if (!r) return -1;
    esp_wifi_scan_get_ap_records(&n, r);
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        if (!r[i].ssid[0]) continue;
        bool dup = false;
        for (int j = 0; j < k; j++) dup |= !strcmp(out[j].ssid, (char *)r[i].ssid);
        if (dup) continue;
        strlcpy(out[k].ssid, (char *)r[i].ssid, sizeof out[k].ssid);
        out[k].rssi = r[i].rssi;
        out[k].open = r[i].authmode == WIFI_AUTH_OPEN;
        k++;
    }
    free(r);
    return k;
}

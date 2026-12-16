#include "health.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "net.h"
#include "radio.h"
#include "wifi.h"

#define MAX_ALERTS 6
static char s_alerts[MAX_ALERTS][48];
static int s_n;
static radio_stats_t s_prev;
static audio_counters_t s_aprev;
static int64_t s_recovered_at, s_underrun_at, s_bad_at;
static bool s_started;

static void add(const char *fmt, int v) {
    if (s_n < MAX_ALERTS) snprintf(s_alerts[s_n++], sizeof s_alerts[0], fmt, v);
}

void health_tick(void) {
    radio_stats_t st;
    audio_counters_t au;
    radio_stats(&st);
    audio_counters(&au);
    int64_t now = esp_timer_get_time();
    if (s_started) {
        if (st.bulk_recoveries != s_prev.bulk_recoveries) s_recovered_at = now;
        if (au.underruns != s_aprev.underruns) s_underrun_at = now;
        if (st.bulk_bad != s_prev.bulk_bad || st.lost != s_prev.lost || st.hid_bad != s_prev.hid_bad) s_bad_at = now;
    }
    s_prev = st;
    s_aprev = au;
    s_started = true;
    s_n = 0;
    bool radio = radio_connected() && !radio_bridge_active();
    if (radio && radio_fw_too_old()) add("Radio needs Ferrite 0.9.15", 0);
    if (radio && st.mirror == MIRROR_OFF) add("No screen", 0);
    if (radio && st.mirror == MIRROR_HID && st.ep_bulk) add("Slow link", 0);
    if (radio && s_recovered_at && now - s_recovered_at < 60000000) add("Link recovered", 0);
    else if (radio && s_bad_at && now - s_bad_at < 30000000) add("USB errors", 0);
    if (radio && radio_audio_enabled() && !st.audio_streaming) add("No audio", 0);
    if (radio && st.audio_streaming && s_underrun_at && now - s_underrun_at < 10000000) add("Audio gaps", 0);
    char ssid[40], ip[20];
    int rssi = 0;
    bool eth = eth_link_up();
    if (wifi_enabled()) {
        wifi_info(ssid, sizeof ssid, ip, sizeof ip, &rssi);
        if (!rssi && !eth) add("No network", 0);
        else if (rssi && rssi < -75 && !eth) add("Weak Wi-Fi %d", rssi);
    } else if (!eth) add("No network", 0);
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 24 * 1024) add("Low memory", 0);
}

const char *health_alert(void) { return s_n ? s_alerts[0] : ""; }

void health_json(char *out, size_t n) {
    size_t k = snprintf(out, n, "\"alerts\":[");
    for (int i = 0; i < s_n && k < n; i++) k += snprintf(out + k, n - k, "%s\"%s\"", i ? "," : "", s_alerts[i]);
    if (k < n) snprintf(out + k, n - k, "]");
}

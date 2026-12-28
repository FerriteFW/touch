/* The web loader's setup image (see ../CMakeLists.txt). Each start:
 *   1. ask the C6 its firmware version (esp_hosted 2.x host: it talks to what these boards ship with, the 1.x
 *      on Waveshare's 7B included: same RPC numbers and packet header, and 2.x only warns about the version);
 *   2. older than 3.1.0: send it the 3.1.0 image this carries, checked by SHA-256, and restart the C6 into it;
 *   3. mark Ferrite Touch (ota_1) to start, and restart into it.
 * A C6 that doesn't tell its version gets the update anyway: Waveshare's stock C6 firmware (it reports esp_hosted
 * 0.0.0) never answers the version request but takes the update. One that refuses to start an update too (one
 * already on 3.x may not speak to a 2.x host) counts as done: Ferrite Touch shows the C6's version on About, and
 * says so if Wi-Fi can't start. Nothing here touches NVS: settings survive. */
#include <stdio.h>
#include <string.h>

#include "display.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

static const char *TAG = "setup";

extern const uint8_t c6_start[] asm("_binary_network_adapter_esp32c6_3_1_0_bin_start");
extern const uint8_t c6_end[] asm("_binary_network_adapter_esp32c6_3_1_0_bin_end");
#define C6_WANT_MAJOR 3
#define C6_WANT_MINOR 1

#define BG RGB565(0x0B, 0x0D, 0x10)
#define TEXT RGB565(0xF0, 0xF3, 0xF6)
#define SUB RGB565(0x9A, 0xA3, 0xAE)
#define BLUE RGB565(0x4D, 0xA3, 0xFF)
#define LINE RGB565(0x2A, 0x2F, 0x36)
#define WARN RGB565(0xF5, 0xC5, 0x42)

static void say(int row, const char *s, uint16_t c) {
    int y = 250 + row * 50;
    display_fill(80, y, 860, 46, BG);
    display_text_f(FONT_T, 80, y, s, c, BG, 860);
}

static void bar(int done, int total) {
    int w = 860, x = 80, y = 420;
    display_fill(x, y, w, 14, LINE);
    if (total > 0) display_fill(x, y, (int)((long long)w * done / total), 14, BLUE);
}

static bool c6_version(esp_hosted_coprocessor_fwver_t *v, int tries) {
    for (int i = 0; i < tries; i++) {
        if (esp_hosted_get_coprocessor_fwversion(v) == ESP_OK) return true;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return false;
}

/* the image this carries into the C6: C6_OK once it restarts into it, C6_REFUSED if it wouldn't start an update */
enum { C6_FAILED, C6_OK, C6_REFUSED };
static int c6_update(unsigned from_major) {
    size_t n = c6_end - c6_start;
    if (n < 65536 || c6_start[0] != 0xE9 || c6_start[12] != 0x0D) { /* an app image for chip id 0x0D, the C6 */
        say(1, "The Wi-Fi chip image in this setup is damaged.", WARN);
        return C6_FAILED;
    }
    esp_err_t e = esp_hosted_slave_ota_begin();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "C6 OTA begin: %s", esp_err_to_name(e));
        return C6_REFUSED;
    }
    for (size_t at = 0; at < n && e == ESP_OK; at += 1024) {
        size_t k = n - at < 1024 ? n - at : 1024;
        e = esp_hosted_slave_ota_write((uint8_t *)c6_start + at, k);
        if (at % (64 * 1024) == 0) bar(at, n);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "C6 OTA write: %s", esp_err_to_name(e)); /* never ended: the C6 keeps what it has */
        return C6_FAILED;
    }
    bar(n, n);
    if ((e = esp_hosted_slave_ota_end()) != ESP_OK) {
        ESP_LOGE(TAG, "C6 OTA end: %s", esp_err_to_name(e));
        return C6_FAILED;
    }
    if (from_major < 2) {
        /* esp_hosted 1.x (what Waveshare's 7B ships) has no activate: its OTA end sets the new image to boot and
         * restarts the C6 itself 5 s later */
        ESP_LOGI(TAG, "C6 on %u.x: it restarts into the new image by itself", from_major);
        vTaskDelay(pdMS_TO_TICKS(6000));
        return C6_OK;
    }
    e = esp_hosted_slave_ota_activate();
    ESP_LOGW(TAG, "C6 activate: %s", esp_err_to_name(e));
    return e == ESP_OK ? C6_OK : C6_FAILED;
}

static void start_touch(void) {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    esp_app_desc_t d;
    if (!p || esp_ota_get_partition_description(p, &d) != ESP_OK || strcmp(d.project_name, "rm08head")) {
        say(3, "Ferrite Touch isn't installed beside this setup: run the web loader again.", WARN);
        for (;;) vTaskDelay(portMAX_DELAY);
    }
    char b[80];
    snprintf(b, sizeof b, "Starting Ferrite Touch %s", d.version);
    say(3, b, TEXT);
    ESP_ERROR_CHECK(esp_ota_set_boot_partition(p));
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

void app_main(void) {
    ESP_LOGI(TAG, "Ferrite Touch setup %s", esp_app_get_description()->version);
    display_start();
    display_fill(0, 0, DISP_W, DISP_H, BG);
    display_text_f(FONT_MID, 80, 120, "FERRITE TOUCH", TEXT, BG, 0);
    display_text_f(FONT_T, 80, 180, "Setting up", SUB, BG, 0);
    display_backlight(80);

    esp_netif_init();
    esp_event_loop_create_default();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT(); /* brings the C6's link up (no network is joined) */
    esp_err_t e = esp_wifi_init(&cfg);
    if (e != ESP_OK) ESP_LOGW(TAG, "wifi init: %s", esp_err_to_name(e));

    say(0, "Checking the Wi-Fi chip...", SUB);
    esp_hosted_coprocessor_fwver_t v;
    char b[96];
    if (!c6_version(&v, 10)) {
        /* no version: Waveshare's stock C6 firmware, or one on 3.x that won't talk to this 2.x host. Treat it as
         * the old 1.x (OTA end restarts it by itself) and let it decide: it either takes the update or refuses. */
        ESP_LOGW(TAG, "the C6 didn't tell its version: trying the update");
        memset(&v, 0, sizeof v);
        snprintf(b, sizeof b, "Wi-Fi chip firmware: not saying (an older one)");
    } else {
        snprintf(b, sizeof b, "Wi-Fi chip firmware %lu.%lu.%lu", (unsigned long)v.major1, (unsigned long)v.minor1,
                 (unsigned long)v.patch1);
        if (v.major1 > C6_WANT_MAJOR || (v.major1 == C6_WANT_MAJOR && v.minor1 >= C6_WANT_MINOR)) {
            ESP_LOGI(TAG, "%s", b);
            say(0, b, SUB);
            start_touch();
        }
    }
    ESP_LOGI(TAG, "%s", b);
    say(0, b, SUB);
    say(1, "Updating it to 3.1.0. Keep the panel powered: about a minute.", TEXT);
    int r = C6_FAILED;
    for (int attempt = 0; attempt < 3 && r == C6_FAILED; attempt++) r = c6_update(v.major1);
    if (r == C6_REFUSED) {
        ESP_LOGW(TAG, "the C6 wouldn't start an update: taking it as up to date");
        say(1, "The Wi-Fi chip didn't take an update: it may be up to date already.", SUB);
        start_touch();
    }
    if (r != C6_OK) {
        say(2, "The update didn't go through. Unplug the panel, plug it in again, and it tries again.", WARN);
        for (;;) vTaskDelay(portMAX_DELAY);
    }
    say(2, "Done: the Wi-Fi chip restarts into 3.1.0.", TEXT);
    vTaskDelay(pdMS_TO_TICKS(3000));
    start_touch();
}

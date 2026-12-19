/* rm08head: base firmware. Wi-Fi (ESP32-C6 over SDIO), OTA with rollback, live log over TCP, logs and core dumps
 * over HTTP. The display and the RM-08 USB link are built on top of this. */
#include <stdio.h>
#include <string.h>
#include "ble.h"
#include "fwcheck.h"

#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "net.h"
#include "netlog.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "display.h"
#include "radio.h"
#include "ui.h"
#include "web.h"
#include "access.h"
#include "cat.h"
#include "wifi.h"

void console_start(void);

static const char *TAG = "head";
static char s_c6[32] = "?";
static esp_timer_handle_t s_verify_timer;

const char *head_coprocessor_version(void) { return s_c6; }

const char *head_reset_reason(void) {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "task watchdog";
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        default: return "other";
    }
}

/* A fresh OTA image runs as PENDING_VERIFY. If it hasn't reached the network within 90 s we reboot, and the
 * bootloader goes back to the previous image. */
static bool pending_verify(void) {
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
           st == ESP_OTA_IMG_PENDING_VERIFY;
}

/* the other slot holds the web loader's setup image (setup/: it updates the C6, then starts this one) */
static bool after_setup(void) {
    const esp_partition_t *o = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    return o && esp_ota_get_partition_description(o, &d) == ESP_OK && !strcmp(d.project_name, "rm08head-setup");
}

static void verify_timeout(void *arg) {
    ESP_LOGE(TAG, "new image never reached the network: rolling back");
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

/* the radio's USB product in the _rm08head TXT ("Ferrite", "Custm HID" stock, "KD32 Custm HID" bootloader, "none"),
 * and whether the access code is asked, kept current */
static void mdns_radio_txt(void *arg) {
    static char last[48] = "none";
    static int last_tok = -1;
    const char *p = radio_product();
    if (!p || !p[0]) p = "none";
    int tok = access_required();
    if (strcmp(p, last)) {
        strlcpy(last, p, sizeof last);
        mdns_service_txt_item_set("_rm08head", "_tcp", "radio", last);
    }
    if (tok != last_tok) {
        last_tok = tok;
        mdns_service_txt_item_set("_rm08head", "_tcp", "token", tok ? "1" : "0");
    }
}

static void on_network(void) {
    static bool done;
    if (done) return; /* Wi-Fi or Ethernet, whichever comes first */
    done = true;
    esp_hosted_coprocessor_fwver_t v;
    if (esp_hosted_get_coprocessor_fwversion(&v) == ESP_OK) {
        snprintf(s_c6, sizeof s_c6, "%lu.%lu.%lu", (unsigned long)v.major1, (unsigned long)v.minor1,
                 (unsigned long)v.patch1);
        ESP_LOGI(TAG, "ESP32-C6 co-processor firmware %s", s_c6);
    }

    netlog_start_server();
    web_start();
    cat_start();
    ble_start(); /* the ble-test build only (ble.c) */
    fwcheck_start();
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(CONFIG_RM08HEAD_HOSTNAME);
        mdns_instance_name_set("RM-08 remote head");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        /* Console's "Ferrite Touch" finds the relay by this, not by the instance name */
        mdns_txt_item_t txt[] = {{"v", "1"}, {"bridge", "/bridge"}, {"token", access_required() ? "1" : "0"},
                                 {"radio", "none"}};
        mdns_service_add(NULL, "_rm08head", "_tcp", 80, txt, sizeof txt / sizeof txt[0]);
        const esp_timer_create_args_t ta = {.callback = mdns_radio_txt, .name = "mdns_txt"};
        static esp_timer_handle_t t;
        if (!t && esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_periodic(t, 5000000);
    }
    if (pending_verify()) {
        esp_timer_stop(s_verify_timer);
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new image checked in: marked valid");
    }
    ESP_LOGI(TAG, "ready: http://%s.local/  live log: nc %s.local 2323", CONFIG_RM08HEAD_HOSTNAME,
             CONFIG_RM08HEAD_HOSTNAME);
}

void app_main(void) {
    netlog_init();
    const esp_app_desc_t *d = esp_app_get_description();
    ESP_LOGI(TAG, "rm08head %s (%s %s), reset: %s, running from %s", d->version, d->date, d->time,
             head_reset_reason(), esp_ota_get_running_partition()->label);

    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    access_init();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    if (pending_verify() && after_setup()) {
        esp_ota_mark_app_valid_cancel_rollback(); /* installed by the web loader: nothing to go back to */
        ESP_LOGI(TAG, "first start after the setup image: marked valid");
    }
    if (pending_verify()) {
        const esp_timer_create_args_t ta = {.callback = verify_timeout, .name = "ota_verify"};
        esp_timer_create(&ta, &s_verify_timer);
        esp_timer_start_once(s_verify_timer, 90 * 1000000LL);
        ESP_LOGW(TAG, "first boot of a new image: 90 s to reach the network");
    }

    display_start(); /* nothing on a board with no screen (board.h) */
    display_splash();
    radio_start();
#if BOARD_HAS_DISPLAY
    ui_start(); /* the screen's pages and touch */
#endif
    console_start();
#if CONFIG_RM08HEAD_TEST_NO_NETWORK
    ESP_LOGE(TAG, "TEST build: Wi-Fi deliberately not started; this image should roll back");
#else
    wifi_start(on_network);
#if BOARD_HAS_ETH
    eth_start(on_network);
#endif
#endif

}

/* A tiny line console on the USB-C we flash through: the P4's USB-Serial/JTAG, or UART0 behind a USB-UART bridge:
 *   wifi <ssid> <password>    ssid may be "quoted" if it has spaces
 *   info | reboot | log-prev
 * On a board with no screen (board.h) it also stands in for the panel's own Settings, since only someone at the
 * device can type here:
 *   code                      the access code (written to this port only, never to the network log)
 *   rf on|off                 real-RF remote transmit (off: Dry TX only)
 *   cat on|off                the rigctl CAT port */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#if CONFIG_ESP_CONSOLE_UART
#include "driver/uart.h" /* boards whose USB-C is a USB-UART bridge (Waveshare 7B): the console is on UART0 */
#define CON_UART CONFIG_ESP_CONSOLE_UART_NUM
static int con_read(uint8_t *c) { return uart_read_bytes(CON_UART, c, 1, portMAX_DELAY); }
static void con_write(const char *s, size_t n) { uart_write_bytes(CON_UART, s, n); }
static void con_init(void) {
    if (!uart_is_driver_installed(CON_UART)) uart_driver_install(CON_UART, 256, 0, 0, NULL, 0);
}
#else
#include "driver/usb_serial_jtag.h"
static int con_read(uint8_t *c) { return usb_serial_jtag_read_bytes(c, 1, portMAX_DELAY); }
static void con_write(const char *s, size_t n) { usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(100)); }
static void con_init(void) {
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usb_serial_jtag_driver_install(&c);
    }
}
#endif
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "netlog.h"
#include "wifi.h"
#include "net.h"
#include "board.h"
#if !BOARD_HAS_DISPLAY
#include "access.h"
#include "cat.h"
#include "radio.h"
#endif

static const char *TAG = "console";

static char *word(char **p) {
    while (**p == ' ') (*p)++;
    if (!**p) return NULL;
    char *start;
    if (**p == '"') {
        start = ++(*p);
        while (**p && **p != '"') (*p)++;
    } else {
        start = *p;
        while (**p && **p != ' ') (*p)++;
    }
    if (**p) *(*p)++ = 0;
    return start;
}

#if !BOARD_HAS_DISPLAY
static void say(const char *s) { con_write(s, strlen(s)); }
static int on_off(char *v) { return !v ? -1 : !strcmp(v, "on") ? 1 : !strcmp(v, "off") ? 0 : -1; }
#endif

static void run(char *line) {
    char *p = line, *cmd = word(&p);
    if (!cmd) return;
    if (!strcmp(cmd, "wifi")) {
        char *ssid = word(&p);
        while (*p == ' ') p++;
        if (!ssid) { ESP_LOGW(TAG, "usage: wifi <ssid> <password>"); return; }
        wifi_set_creds(ssid, p); /* the rest of the line is the password, spaces and all */
    } else if (!strcmp(cmd, "dhcp")) { /* back to DHCP on both (a static address that locked us out) */
        net_cfg_t c = {0};
        net_set_cfg(NET_WIFI, &c);
        net_set_cfg(NET_ETH, &c);
        ESP_LOGI(TAG, "Wi-Fi and Ethernet back to DHCP");
    } else if (!strcmp(cmd, "reboot")) {
        esp_restart();
    } else if (!strcmp(cmd, "info")) {
        char w[160];
        wifi_describe(w, sizeof w);
        ESP_LOGI(TAG, "%s", w);
    } else if (!strcmp(cmd, "log-prev")) {
        char *b = NULL;
        size_t n = netlog_snapshot(1, &b);
        if (b) { fwrite(b, 1, n, stdout); free(b); }
#if !BOARD_HAS_DISPLAY
    } else if (!strcmp(cmd, "code")) {
        say("access code: "); say(access_code()); say("\r\n"); /* not ESP_LOG: that goes to the network log too */
    } else if (!strcmp(cmd, "rf")) {
        int v = on_off(word(&p));
        if (v >= 0) radio_set_ptt_rf(v);
        ESP_LOGI(TAG, "remote transmit: %s", radio_ptt_rf() ? "real RF" : "Dry TX only");
    } else if (!strcmp(cmd, "cat")) {
        int v = on_off(word(&p));
        if (v >= 0) cat_set_enabled(v);
        ESP_LOGI(TAG, "CAT (rigctl, port 4532): %s", cat_enabled() ? "on" : "off");
#endif
    } else {
        ESP_LOGW(TAG, "commands: wifi <ssid> <password> | dhcp | info | reboot | log-prev%s",
                 BOARD_HAS_DISPLAY ? "" : " | code | rf on|off | cat on|off");
    }
}

static void task(void *arg) {
    char line[160];
    size_t n = 0;
    for (;;) {
        uint8_t c;
        if (con_read(&c) != 1) continue;
        if (c == '\r' || c == '\n') {
            line[n] = 0;
            if (n) run(line);
            n = 0;
        } else if (n < sizeof line - 1) {
            line[n++] = c;
        }
    }
}

void console_start(void) {
    con_init();
    xTaskCreate(task, "console", 4096, NULL, 2, NULL);
}

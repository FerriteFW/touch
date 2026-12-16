#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef void (*wifi_up_cb)(void);
/* Station mode with the credentials saved in NVS (else the build's defaults). Retries forever. */
void wifi_start(wifi_up_cb on_first_ip);
/* Save new credentials to NVS and reconnect with them. */
bool wifi_set_creds(const char *ssid, const char *pass);
bool wifi_has_ip(void);
/* JSON fragment: "ssid":..,"ip":..,"rssi":.. */
void wifi_describe(char *out, size_t n);
void wifi_info(char *ssid, size_t sn, char *ip, size_t ipn, int *rssi); /* rssi 0: not connected */
#include "esp_netif.h"
esp_netif_t *wifi_netif(void);
typedef struct { char ssid[33]; int rssi; bool open; } wifi_net_t;
int wifi_scan(wifi_net_t *out, int max); /* blocks ~2-3 s; -1 on failure */
/* Wi-Fi on or off (saved): off for Ethernet only, or for the screen with no network at all */
bool wifi_set_enabled(bool on);
bool wifi_enabled(void); /* the saved choice */
bool wifi_running(void); /* on now */

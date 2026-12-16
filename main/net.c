#include "net.h"
#include "board.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_event.h"
#include "esp_log.h"
#include "lwip/inet.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "wifi.h"

static const char *TAG = "net";
static esp_netif_t *s_eth_netif;
static esp_eth_handle_t s_eth;
static volatile bool s_link;
static volatile int s_speed;
static void (*s_cb)(void);
static volatile uint32_t s_eth_rx; /* frames in: the header icon's activity light */

uint32_t eth_activity(void) { return s_eth_rx; }

static esp_err_t __attribute__((unused)) eth_input(esp_eth_handle_t h, uint8_t *buf, uint32_t len, void *priv) {
    s_eth_rx++;
    return esp_netif_receive((esp_netif_t *)priv, buf, len, NULL); /* the glue's own path, counted */
}

esp_netif_t *net_netif(int iface) { return iface == NET_ETH ? s_eth_netif : wifi_netif(); }

static const char *ns(int iface) { return iface == NET_ETH ? "ip_eth" : "ip_wifi"; }

void net_get_cfg(int iface, net_cfg_t *c) {
    memset(c, 0, sizeof *c);
    nvs_handle_t h;
    if (nvs_open(ns(iface), NVS_READONLY, &h) != ESP_OK) return;
    uint8_t st = 0;
    nvs_get_u8(h, "static", &st);
    c->static_ip = st;
    nvs_get_u32(h, "ip", &c->ip);
    nvs_get_u32(h, "mask", &c->mask);
    nvs_get_u32(h, "gw", &c->gw);
    nvs_get_u32(h, "dns", &c->dns);
    nvs_close(h);
    if (c->static_ip && (!c->ip || !c->mask)) c->static_ip = false; /* never apply half a setting */
}

void net_apply(int iface) {
    esp_netif_t *n = net_netif(iface);
    if (!n) return;
    net_cfg_t c;
    net_get_cfg(iface, &c);
    if (c.static_ip) {
        esp_netif_dhcpc_stop(n);
        esp_netif_ip_info_t ip = {.ip.addr = c.ip, .netmask.addr = c.mask, .gw.addr = c.gw};
        esp_netif_set_ip_info(n, &ip);
        if (c.dns) {
            esp_netif_dns_info_t d = {.ip.u_addr.ip4.addr = c.dns, .ip.type = ESP_IPADDR_TYPE_V4};
            esp_netif_set_dns_info(n, ESP_NETIF_DNS_MAIN, &d);
        }
        ESP_LOGI(TAG, "%s: static " IPSTR, iface == NET_ETH ? "ethernet" : "wifi", IP2STR(&ip.ip));
    } else {
        esp_netif_dhcp_status_t st;
        if (esp_netif_dhcpc_get_status(n, &st) == ESP_OK && st != ESP_NETIF_DHCP_STARTED) {
            esp_netif_ip_info_t zero = {0};
            esp_netif_set_ip_info(n, &zero);
            esp_netif_dhcpc_start(n);
            ESP_LOGI(TAG, "%s: DHCP", iface == NET_ETH ? "ethernet" : "wifi");
        }
    }
}

bool net_set_cfg(int iface, const net_cfg_t *c) {
    nvs_handle_t h;
    if (nvs_open(ns(iface), NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "static", c->static_ip) == ESP_OK && nvs_set_u32(h, "ip", c->ip) == ESP_OK &&
              nvs_set_u32(h, "mask", c->mask) == ESP_OK && nvs_set_u32(h, "gw", c->gw) == ESP_OK &&
              nvs_set_u32(h, "dns", c->dns) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) net_apply(iface);
    return ok;
}

void net_ip_str(int iface, char *out, size_t n) {
    esp_netif_t *nf = net_netif(iface);
    esp_netif_ip_info_t ip = {0};
    if (nf) esp_netif_get_ip_info(nf, &ip);
    if (ip.ip.addr && (iface != NET_ETH || s_link)) snprintf(out, n, IPSTR, IP2STR(&ip.ip));
    else out[0] = 0;
}

bool eth_link_up(void) { return s_link; }
int eth_speed_mbps(void) { return s_link ? s_speed : 0; }

static void __attribute__((unused)) on_eth(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == ETH_EVENT && id == ETHERNET_EVENT_CONNECTED) {
        eth_speed_t sp = ETH_SPEED_10M;
        esp_eth_ioctl(s_eth, ETH_CMD_G_SPEED, &sp);
        s_speed = sp == ETH_SPEED_100M ? 100 : 10;
        s_link = true;
        ESP_LOGI(TAG, "ethernet: link up, %d Mbps", s_speed);
        net_apply(NET_ETH);
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        s_link = false;
        ESP_LOGI(TAG, "ethernet: link down");
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "ethernet: got ip " IPSTR, IP2STR(&e->ip_info.ip));
        if (s_cb) s_cb();
    }
}

void eth_start(void (*on_first_ip)(void)) {
#if !BOARD_HAS_ETH
    (void)on_first_ip; /* this board has no Ethernet */
#else
    s_cb = on_first_ip;
    esp_netif_config_t nc = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&nc);
    esp_netif_set_hostname(s_eth_netif, CONFIG_RM08HEAD_HOSTNAME);
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG(); /* the P4's defaults are this board's pins */
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac, &mac_cfg);
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = BOARD_ETH_PHY_ADDR;
    phy_cfg.reset_gpio_num = BOARD_ETH_PHY_RST;
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_cfg);
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    if (!mac || !phy || esp_eth_driver_install(&cfg, &s_eth) != ESP_OK) {
        ESP_LOGE(TAG, "ethernet: driver failed (no PHY?)");
        return;
    }
    esp_netif_attach(s_eth_netif, esp_eth_new_netif_glue(s_eth));
    esp_eth_update_input_path(s_eth, eth_input, s_eth_netif);
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_eth, NULL);
    if (esp_eth_start(s_eth) != ESP_OK) ESP_LOGE(TAG, "ethernet: start failed");
    else ESP_LOGI(TAG, "ethernet: started (IP101 at address 1)");
#endif
}

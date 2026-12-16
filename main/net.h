#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_netif.h"

/* The head's two ways onto the network: Wi-Fi (the C6, wifi.c) and the built-in Ethernet port (IP101 on the P4's
 * EMAC: MDC 31, MDIO 52, PHY reset 51, 50 MHz clock in on 50). Each has DHCP or a static address, kept in NVS. */
enum { NET_WIFI, NET_ETH };
typedef struct {
    bool static_ip;
    uint32_t ip, mask, gw, dns; /* network byte order, as esp_ip4_addr_t */
} net_cfg_t;

void eth_start(void (*on_first_ip)(void));
bool eth_link_up(void);
int eth_speed_mbps(void); /* 0: no link */
uint32_t eth_activity(void); /* frames received so far: changes while there is traffic */
esp_netif_t *net_netif(int iface);

void net_get_cfg(int iface, net_cfg_t *c);
bool net_set_cfg(int iface, const net_cfg_t *c); /* saves and applies */
void net_apply(int iface);                       /* the interface came up: put its static address on it */
/* "192.168.1.20" or "" when the interface has none */
void net_ip_str(int iface, char *out, size_t n);

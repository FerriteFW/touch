/* TEST: a Ferrite radio over Bluetooth LE through the C6 (ble.c, the transport; radio.c runs the link over it).
 * Only the ble-test build has it; elsewhere these do nothing. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void ble_start(void);                      /* after the network is up: the hosted link carries HCI */
const char *ble_scan(void);                /* NULL: started */
const char *ble_connect(const char *addr); /* "XX:XX:XX:XX:XX:XX"; NULL: connecting (saved once it works) */
void ble_disconnect(bool forget);          /* forget: not connected to again */
int ble_status_json(char *o, size_t n);
bool ble_link_ready(void);                 /* connected, FFE1's notifications on */
bool ble_link_write(const uint8_t *b, size_t n); /* paced; false: not connected */

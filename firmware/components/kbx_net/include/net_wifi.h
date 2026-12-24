/*
 * kombify box - Wi-Fi station with two kept networks.
 *
 * The box keeps two networks, tries the one that worked last first and changes
 * to the other when it is gone: two tries each, then both in turn. A new
 * network waits beside them. It is tried at once and, as long as it has not
 * answered, again when the link is lost, before the older network. So a
 * password can be handed over before the router changes. Only when the box has
 * an address on it does it replace a kept network: the one of the same name,
 * else the older one.
 *
 * Provisioning uses the CDC channel:
 *   KBX wifi <ssid>|<password>   hand over a network and connect
 *   KBX wifi?                    report current status into the log
 *   KBX wifi clear               forget every network
 * Without stored credentials the module stays passive — the box is then a
 * pure USB device.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Initialize NVS/netif/Wi-Fi and connect if a network is in NVS.
 * Without one: no Wi-Fi start, ESP_OK. Call before every other function. */
esp_err_t net_wifi_init(void);

/* Store a new network beside the kept ones and try it at once. If it does not
 * answer, the box returns to a kept network by itself. */
esp_err_t net_wifi_set_credentials(const char *ssid, const char *password);

/* The same for a network the account sent (wifi_handover.h): the box also
 * remembers under this id (at most 31 characters) whether it has joined it. */
esp_err_t net_wifi_hand_over(const char *id, const char *ssid, const char *password);

typedef enum {
    NET_WIFI_HANDOVER_NONE,         /* never taken, or cleared or replaced before the box joined it */
    NET_WIFI_HANDOVER_WAITING,
    NET_WIFI_HANDOVER_JOINED,
} net_wifi_handover_t;
net_wifi_handover_t net_wifi_handover(const char *id);

/* Forget every network and stop Wi-Fi. */
esp_err_t net_wifi_clear_credentials(void);

/* true once an IP has been obtained. ip_out (optional, >=16 bytes)
 * receives the IPv4 address as a string. */
bool net_wifi_is_connected(char *ip_out, size_t ip_out_len);

/* Wi-Fi power save for a voice turn: on = no modem sleep (the uplink socket
 * needs ACKs within tens of ms, not the ~110 ms of DTIM sleep), off = the
 * default modem-sleep mode. Ignored while Bluetooth is on (coexistence needs
 * power save). */
void net_wifi_set_low_latency(bool on);

/* SSID the box is connected to or trying to connect to (empty while it knows
 * no network). */
const char *net_wifi_ssid(void);

/* Toggle the Wi-Fi radio WITHOUT clearing NVS credentials (unlike
 * net_wifi_clear_credentials). Off: disconnect + stop STA + halt reconnect
 * backoff. On: restart STA (connects with stored credentials if present).
 * For the UI switch. */
esp_err_t net_wifi_set_enabled(bool enabled);
bool net_wifi_is_enabled(void);

/* Log current status (SSID configured? connected? IP?). */
void net_wifi_log_status(void);

/* Stop + deinit the wifi driver so OTA SHA has internal RAM. Credentials stay. */
void net_wifi_release_ram(void);

// ESP32-MCP: networking: Wi-Fi station, setup access point, captive DNS, mDNS.
#pragma once
#include <stdbool.h>

typedef enum { NET_SETUP_AP, NET_CONNECTING, NET_ONLINE } net_state_t;

void net_start(const char *hostname);
net_state_t net_state(void);
bool net_ap_active(void);
const char *net_ip(void);          // station IP when online, else the AP IP
const char *net_ssid(void);        // configured network name ("" when none)
void net_set_hostname(const char *hostname);

// Save new credentials and connect. Returns immediately; watch net_state().
void net_connect(const char *ssid, const char *pass);
bool net_last_connect_failed(void);

// Wi-Fi scan for the setup page and Improv. Returns a malloc'd JSON array.
char *net_scan_json(void);
typedef void (*net_scan_cb)(const char *ssid, int rssi, bool secure, void *ctx);
int net_scan(net_scan_cb cb, void *ctx);

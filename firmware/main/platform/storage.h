// ESP32-MCP: persistent settings in NVS.
#pragma once
#include <stdbool.h>
#include <stddef.h>

void storage_init(void);

// Returns a malloc'd string or NULL.
char *storage_get_str(const char *key);
bool storage_set_str(const char *key, const char *value);
bool storage_get_blob(const char *key, void *buf, size_t len);
bool storage_set_blob(const char *key, const void *buf, size_t len);
void storage_erase(const char *key);
void storage_factory_reset(void);

#define KEY_CONFIG "config"
#define KEY_WIFI_SSID "wifi_ssid"
#define KEY_WIFI_PASS "wifi_pass"
#define KEY_ADMIN "admin"        // blob: 16-byte salt + 32-byte PBKDF2 hash
#define KEY_TOKEN_MAIN "tok_main"
#define KEY_TOKEN_RO "tok_ro"

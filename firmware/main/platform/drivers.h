// ESP32-MCP: sensor drivers (all bit-banged or on the I2C master driver).
#pragma once
#include "parts.h"

void drv_dht_read(part_t *p, reading_t *out);
void drv_ds18b20_read(part_t *p, reading_t *out);
void drv_i2c_begin(void);
void drv_i2c_end(void);
void drv_i2c_read(part_t *p, reading_t *out);

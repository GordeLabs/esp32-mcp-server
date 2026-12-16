// ESP32-MCP: the platform interface. The ESP32 build implements it in platform/,
// the host test build implements it in host/hal_fake.c.
#pragma once
#include "parts.h"

int64_t hal_now_ms(void);
void hal_sleep_ms(int ms);
// State lock: short critical sections over outputs, cache and log. Recursive.
void hal_lock(void);
void hal_unlock(void);
// I/O lock: held while sensors are read and while the config is swapped, so slow
// sensor reads never block agents. Recursive.
void hal_io_lock(void);
void hal_io_unlock(void);

// Returns NULL when the pin is fine, or a short reason it is not.
const char *hal_pin_problem(int pin, bool output);
// Returns NULL when the pin can read analog values, or a reason it cannot.
const char *hal_adc_problem(int pin);

// Hardware setup for all configured parts. Called after config load/replace.
void hal_parts_begin(part_t *parts, int count);
void hal_parts_end(part_t *parts, int count);

// Drive an output to a level (0..100, servo: angle). Must be fast and non-blocking.
void hal_output_write(part_t *p, float level);
// Read a sensor or input. May block for a few ms (DHT, DS18B20).
void hal_part_read(part_t *p, reading_t *out);

// Arm/disarm a one-shot timer for part index i; on expiry the platform calls control_timer_fired(i).
void hal_timer_arm(int index, int ms);
void hal_timer_cancel(int index);

// Device facts used by describe / the UI.
const char *hal_chip_name(void);
const char *hal_device_name(void);
void hal_board_stats(reading_t *out); // uptime, rssi, free heap, chip temp

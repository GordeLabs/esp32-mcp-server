// ESP32-MCP: part model shared by the portable core and the platform layer.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define MAX_PARTS 16
#define MAX_CHANNELS 4
#define ID_LEN 24
#define LABEL_LEN 48
#define UNIT_LEN 12

typedef enum {
    PT_RELAY,
    PT_GPIO_OUT,
    PT_PWM,
    PT_SERVO,
    PT_DIGITAL_IN,
    PT_ANALOG,
    PT_COUNTER,
    PT_DHT11,
    PT_DHT22,
    PT_DS18B20,
    PT_BME280,
    PT_BMP280,
    PT_SHT3X,
    PT_AHT20,
    PT__COUNT
} part_type_t;

typedef enum { ACCESS_CONTROL, ACCESS_READ, ACCESS_HIDDEN } access_t;

typedef struct {
    char id[ID_LEN];
    char label[LABEL_LEN];
    part_type_t type;
    int pin;            // main GPIO (-1 if not used)
    int sda, scl;       // I2C parts
    uint8_t addr;       // I2C address (0 = driver default)
    bool active_low;    // outputs: logic inverted; digital in: report inverted
    bool pullup;        // inputs
    int max_on_s;       // outputs: auto-off after this many seconds (0 = no limit)
    int boot_level;     // outputs: level at boot, 0..100 (relay: 0 or 100)
    int freq_hz;        // pwm frequency
    access_t access;
    char unit[UNIT_LEN];
    bool has_map;
    float map[4];       // analog: raw_lo, raw_hi, out_lo, out_hi
    char interlock[ID_LEN]; // output that may never be on together with this one

    // runtime state, owned by control.c
    float level;        // outputs: 0..100 (relay: 0 or 100; servo: angle 0..180)
    int64_t off_at_ms;  // 0 = no pending auto-off
    int64_t rl_window_ms;
    int rl_count;
} part_t;

typedef struct {
    int count;
    struct {
        const char *name;   // "temperature", "humidity", "pressure", "value", "state", "level", "count"
        double value;
        const char *unit;   // points to static string or part->unit
    } ch[MAX_CHANNELS];
    bool ok;
    char error[64];
} reading_t;

const char *part_type_name(part_type_t t);
bool part_type_from_name(const char *s, part_type_t *out);
bool part_is_output(const part_t *p);
bool part_is_i2c(const part_t *p);
const char *part_kind(const part_t *p); // "sensor" | "input" | "output"

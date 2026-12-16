// ESP32-MCP host build: a fake board so the MCP core can be tested on a PC.
// Time is simulated: it only moves when hal_sleep_ms() or fake_advance() is called.
#include <stdio.h>
#include <string.h>
#include "hal.h"
#include "device.h"
#include "hal_fake.h"

static int64_t s_now = 1000;
static int64_t s_timer_at[MAX_PARTS];
float fake_output_level[64];
int fake_output_writes;

int64_t hal_now_ms(void) { return s_now; }
void hal_lock(void) {}
void hal_unlock(void) {}
void hal_io_lock(void) {}
void hal_io_unlock(void) {}

static void fire_due(void)
{
    for (int i = 0; i < MAX_PARTS; i++) {
        if (s_timer_at[i] && s_timer_at[i] <= s_now) {
            s_timer_at[i] = 0;
            control_timer_fired(i);
        }
    }
}

void fake_advance(int64_t ms)
{
    // step in 10 ms increments so timers fire at the right simulated time
    int64_t end = s_now + ms;
    while (s_now < end) {
        int64_t step = end - s_now < 10 ? end - s_now : 10;
        s_now += step;
        fire_due();
        if ((s_now % 2000) < step) dev_sample();
    }
}

void hal_sleep_ms(int ms) { fake_advance(ms); }

const char *hal_pin_problem(int pin, bool output)
{
    if (pin < 0 || pin > 39) return "does not exist on this chip";
    if (pin >= 6 && pin <= 11) return "is wired to the flash chip; using it will crash the board";
    if (output && pin >= 34) return "is input-only and cannot drive an output";
    return NULL;
}

const char *hal_adc_problem(int pin)
{
    return (pin >= 32 && pin <= 39) ? NULL : "has no analog input (use GPIO 32-39)";
}

void hal_parts_begin(part_t *parts, int count) { (void)parts; (void)count; }
void hal_parts_end(part_t *parts, int count) { (void)parts; (void)count; }

void hal_output_write(part_t *p, float level)
{
    if (p->pin >= 0 && p->pin < 64) fake_output_level[p->pin] = level;
    fake_output_writes++;
}

void hal_part_read(part_t *p, reading_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ok = true;
    double t = 21.5 + (double)((s_now / 60000) % 5) * 0.1;
    switch (p->type) {
    case PT_DHT22: case PT_DHT11: case PT_SHT3X: case PT_AHT20:
        out->count = 2;
        out->ch[0].name = "temperature"; out->ch[0].value = t; out->ch[0].unit = "C";
        out->ch[1].name = "humidity"; out->ch[1].value = 48.25; out->ch[1].unit = "%";
        break;
    case PT_BME280:
        out->count = 3;
        out->ch[0].name = "temperature"; out->ch[0].value = t; out->ch[0].unit = "C";
        out->ch[1].name = "humidity"; out->ch[1].value = 48.25; out->ch[1].unit = "%";
        out->ch[2].name = "pressure"; out->ch[2].value = 1013.2; out->ch[2].unit = "hPa";
        break;
    case PT_BMP280:
        out->count = 2;
        out->ch[0].name = "temperature"; out->ch[0].value = t; out->ch[0].unit = "C";
        out->ch[1].name = "pressure"; out->ch[1].value = 1013.2; out->ch[1].unit = "hPa";
        break;
    case PT_DS18B20:
        out->count = 1;
        out->ch[0].name = "temperature"; out->ch[0].value = 19.75; out->ch[0].unit = "C";
        break;
    case PT_DIGITAL_IN:
        out->count = 1;
        out->ch[0].name = "state"; out->ch[0].value = p->active_low ? 0 : 1; out->ch[0].unit = "";
        break;
    case PT_COUNTER:
        out->count = 1;
        out->ch[0].name = "count"; out->ch[0].value = 42; out->ch[0].unit = "";
        break;
    case PT_ANALOG: {
        double raw = 2048;
        out->count = 2;
        if (p->has_map) {
            out->ch[0].name = "value";
            out->ch[0].value = p->map[2] + (raw - p->map[0]) * (p->map[3] - p->map[2]) / (p->map[1] - p->map[0]);
            out->ch[0].unit = p->unit;
        } else {
            out->ch[0].name = "voltage"; out->ch[0].value = 1.65; out->ch[0].unit = "V";
        }
        out->ch[1].name = "raw"; out->ch[1].value = raw; out->ch[1].unit = "";
        break;
    }
    default:
        out->ok = false;
        snprintf(out->error, sizeof(out->error), "not a sensor");
    }
}

void hal_timer_arm(int index, int ms) { s_timer_at[index] = s_now + ms; }
void hal_timer_cancel(int index) { s_timer_at[index] = 0; }

const char *hal_chip_name(void) { return "host-sim"; }
const char *hal_device_name(void) { return "esp32-mcp-test"; }

void hal_board_stats(reading_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ok = true;
    out->count = 3;
    out->ch[0].name = "uptime_s"; out->ch[0].value = (double)(s_now / 1000); out->ch[0].unit = "s";
    out->ch[1].name = "wifi_rssi"; out->ch[1].value = -55; out->ch[1].unit = "dBm";
    out->ch[2].name = "free_heap_kb"; out->ch[2].value = 180; out->ch[2].unit = "KB";
}

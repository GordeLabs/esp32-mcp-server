// ESP32-MCP: ESP32 implementation of hal.h.
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "esp_mac.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "hal.h"
#include "device.h"
#include "drivers.h"

static const char *TAG = "hal";
static SemaphoreHandle_t s_mutex;
static esp_timer_handle_t s_timers[MAX_PARTS];
static char s_devname[24];

int64_t hal_now_ms(void) { return esp_timer_get_time() / 1000; }
void hal_sleep_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms > 0 ? ms : 1)); }

void hal_lock(void)
{
    if (!s_mutex) s_mutex = xSemaphoreCreateRecursiveMutex();
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
}

void hal_unlock(void) { xSemaphoreGiveRecursive(s_mutex); }

static SemaphoreHandle_t s_io_mutex;

void hal_io_lock(void)
{
    if (!s_io_mutex) s_io_mutex = xSemaphoreCreateRecursiveMutex();
    xSemaphoreTakeRecursive(s_io_mutex, portMAX_DELAY);
}

void hal_io_unlock(void) { xSemaphoreGiveRecursive(s_io_mutex); }

// ------------------------------------------------------------------ pins

static bool is_flash_pin(int pin)
{
#if CONFIG_IDF_TARGET_ESP32
    return pin >= 6 && pin <= 11;
#elif CONFIG_IDF_TARGET_ESP32S2 || CONFIG_IDF_TARGET_ESP32S3
    return pin >= 26 && pin <= 32;
#elif CONFIG_IDF_TARGET_ESP32C3
    return pin >= 12 && pin <= 17;
#elif CONFIG_IDF_TARGET_ESP32C6
    return pin >= 24 && pin <= 30;
#else
    return false;
#endif
}

const char *hal_pin_problem(int pin, bool output)
{
    if (pin < 0 || !GPIO_IS_VALID_GPIO(pin)) return "does not exist on this chip";
    if (is_flash_pin(pin)) return "is wired to the flash chip; using it will crash the board";
    if (output && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) return "is input-only and cannot drive an output";
    return NULL;
}

const char *hal_adc_problem(int pin)
{
    adc_unit_t unit;
    adc_channel_t ch;
    if (adc_oneshot_io_to_channel(pin, &unit, &ch) != ESP_OK) return "has no analog input on this chip";
    if (unit != ADC_UNIT_1) return "is on ADC2, which cannot be read while Wi-Fi is on; pick an ADC1 pin";
    return NULL;
}

// ------------------------------------------------------------------ analog

static adc_oneshot_unit_handle_t s_adc1;
static adc_cali_handle_t s_cali[SOC_ADC_MAX_CHANNEL_NUM];

static void analog_begin(part_t *p)
{
    adc_unit_t unit;
    adc_channel_t ch;
    if (adc_oneshot_io_to_channel(p->pin, &unit, &ch) != ESP_OK || unit != ADC_UNIT_1) return;
    if (!s_adc1) {
        adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1};
        if (adc_oneshot_new_unit(&ucfg, &s_adc1) != ESP_OK) return;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(s_adc1, ch, &ccfg);
    if (!s_cali[ch]) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t c = {.unit_id = ADC_UNIT_1, .chan = ch, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
        adc_cali_create_scheme_curve_fitting(&c, &s_cali[ch]);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_line_fitting_config_t c = {.unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
        adc_cali_create_scheme_line_fitting(&c, &s_cali[ch]);
#endif
    }
}

static void analog_read(part_t *p, reading_t *out)
{
    adc_unit_t unit;
    adc_channel_t ch;
    if (!s_adc1 || adc_oneshot_io_to_channel(p->pin, &unit, &ch) != ESP_OK) {
        snprintf(out->error, sizeof(out->error), "analog input not available");
        return;
    }
    int sum = 0, raw = 0;
#if CONFIG_ESP32MCP_QEMU
    // QEMU does not emulate the SAR ADC (a read never completes); use a fixed mid-scale value.
    sum = 2048 * 8;
#else
    for (int i = 0; i < 8; i++) {
        if (adc_oneshot_read(s_adc1, ch, &raw) != ESP_OK) {
            snprintf(out->error, sizeof(out->error), "ADC read failed");
            return;
        }
        sum += raw;
    }
#endif
    raw = sum / 8;
    out->ok = true;
    out->count = 2;
    if (p->has_map) {
        double v = p->map[2] + (raw - p->map[0]) * (p->map[3] - p->map[2]) / (p->map[1] - p->map[0]);
        double lo = fmin(p->map[2], p->map[3]), hi = fmax(p->map[2], p->map[3]);
        out->ch[0].name = "value";
        out->ch[0].value = fmin(hi, fmax(lo, v));
        out->ch[0].unit = p->unit;
    } else {
        int mv = 0;
        if (s_cali[ch] && adc_cali_raw_to_voltage(s_cali[ch], raw, &mv) == ESP_OK) {
            out->ch[0].value = mv / 1000.0;
        } else {
            out->ch[0].value = raw * 3.3 / 4095.0;
        }
        out->ch[0].name = "voltage";
        out->ch[0].unit = "V";
    }
    out->ch[1].name = "raw";
    out->ch[1].value = raw;
    out->ch[1].unit = "";
}

// ------------------------------------------------------------------ counter

static volatile uint32_t s_counts[GPIO_NUM_MAX];
static bool s_isr_installed;

static void IRAM_ATTR count_isr(void *arg)
{
    s_counts[(int)(intptr_t)arg]++;
}

// ------------------------------------------------------------------ PWM / servo

#define LEDC_TIMERS 4
static struct {
    int freq;
    int bits;
} s_ledc_timer[LEDC_TIMERS];
static int s_ledc_chan_of_part[MAX_PARTS];
static int s_ledc_timer_of_part[MAX_PARTS];
static int s_ledc_next_chan;

static int bits_for(int freq)
{
    int bits = 1;
    while (bits < 13 && (80000000.0 / freq) >= (double)(1u << (bits + 1))) bits++;
    return bits;
}

static void pwm_begin(part_t *p, int index)
{
    int t = -1;
    for (int i = 0; i < LEDC_TIMERS; i++) {
        if (s_ledc_timer[i].freq == p->freq_hz) {
            t = i;
            break;
        }
        if (s_ledc_timer[i].freq == 0) {
            t = i;
            s_ledc_timer[i].freq = p->freq_hz;
            s_ledc_timer[i].bits = bits_for(p->freq_hz);
            ledc_timer_config_t tc = {
                .speed_mode = LEDC_LOW_SPEED_MODE,
                .duty_resolution = s_ledc_timer[i].bits,
                .timer_num = (ledc_timer_t)i,
                .freq_hz = p->freq_hz,
                .clk_cfg = LEDC_AUTO_CLK,
            };
            if (ledc_timer_config(&tc) != ESP_OK) ESP_LOGE(TAG, "%s: LEDC timer failed", p->id);
            break;
        }
    }
    if (t < 0 || s_ledc_next_chan >= SOC_LEDC_CHANNEL_NUM) {
        ESP_LOGE(TAG, "%s: out of PWM channels (max %d frequencies, %d channels)", p->id, LEDC_TIMERS, SOC_LEDC_CHANNEL_NUM);
        s_ledc_chan_of_part[index] = -1;
        return;
    }
    int ch = s_ledc_next_chan++;
    s_ledc_chan_of_part[index] = ch;
    s_ledc_timer_of_part[index] = t;
    ledc_channel_config_t cc = {
        .gpio_num = p->pin,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = (ledc_channel_t)ch,
        .timer_sel = (ledc_timer_t)t,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = p->active_low ? 1 : 0,
    };
    ledc_channel_config(&cc);
}

// ------------------------------------------------------------------ parts

static part_t *s_parts;
static int s_count;

void hal_parts_begin(part_t *parts, int count)
{
    s_parts = parts;
    s_count = count;
    memset(s_ledc_timer, 0, sizeof(s_ledc_timer));
    s_ledc_next_chan = 0;
    bool need_i2c = false;
    for (int i = 0; i < count; i++) {
        part_t *p = &parts[i];
        switch (p->type) {
        case PT_RELAY:
        case PT_GPIO_OUT:
            gpio_reset_pin(p->pin);
            gpio_set_level(p->pin, p->active_low ? 1 : 0); // off before enabling the driver
            gpio_set_direction(p->pin, GPIO_MODE_OUTPUT);
            break;
        case PT_PWM:
        case PT_SERVO:
            pwm_begin(p, i);
            break;
        case PT_DIGITAL_IN:
            gpio_reset_pin(p->pin);
            gpio_set_direction(p->pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode(p->pin, p->pullup ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
            break;
        case PT_COUNTER:
            gpio_reset_pin(p->pin);
            gpio_set_direction(p->pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode(p->pin, p->pullup ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
            gpio_set_intr_type(p->pin, p->active_low ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE);
            if (!s_isr_installed) {
                gpio_install_isr_service(0);
                s_isr_installed = true;
            }
            s_counts[p->pin] = 0;
            gpio_isr_handler_add(p->pin, count_isr, (void *)(intptr_t)p->pin);
            break;
        case PT_ANALOG:
            analog_begin(p);
            break;
        case PT_DHT11:
        case PT_DHT22:
        case PT_DS18B20:
            gpio_reset_pin(p->pin);
            gpio_set_direction(p->pin, GPIO_MODE_INPUT_OUTPUT_OD);
            gpio_set_pull_mode(p->pin, GPIO_PULLUP_ONLY);
            gpio_set_level(p->pin, 1);
            break;
        default:
            if (part_is_i2c(p)) need_i2c = true;
            break;
        }
    }
    if (need_i2c) drv_i2c_begin();
}

void hal_parts_end(part_t *parts, int count)
{
    for (int i = 0; i < count; i++) {
        part_t *p = &parts[i];
        if (p->type == PT_COUNTER) gpio_isr_handler_remove(p->pin);
        if ((p->type == PT_PWM || p->type == PT_SERVO) && s_ledc_chan_of_part[i] >= 0) {
            ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)s_ledc_chan_of_part[i], p->active_low ? 1 : 0);
        }
        if (p->pin >= 0 && !part_is_output(p)) gpio_reset_pin(p->pin);
    }
    drv_i2c_end();
    s_parts = NULL;
    s_count = 0;
}

void hal_output_write(part_t *p, float level)
{
    int index = (int)(p - s_parts);
    switch (p->type) {
    case PT_RELAY:
    case PT_GPIO_OUT:
        gpio_set_level(p->pin, (level > 0) ^ p->active_low);
        break;
    case PT_PWM:
    case PT_SERVO: {
        if (index < 0 || index >= s_count || s_ledc_chan_of_part[index] < 0) return;
        int t = s_ledc_timer_of_part[index];
        uint32_t max = (1u << s_ledc_timer[t].bits) - 1;
        uint32_t duty;
        if (p->type == PT_PWM) {
            duty = (uint32_t)(max * (level / 100.0f));
        } else {
            // 0..180 degrees -> 500..2500 us pulse inside the period
            float us = 500.0f + 2000.0f * (level / 180.0f);
            float period_us = 1000000.0f / p->freq_hz;
            duty = (uint32_t)(max * (us / period_us));
        }
        ledc_channel_t ch = (ledc_channel_t)s_ledc_chan_of_part[index];
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, ch);
        break;
    }
    default:
        break;
    }
}

void hal_part_read(part_t *p, reading_t *out)
{
    memset(out, 0, sizeof(*out));
    switch (p->type) {
    case PT_DIGITAL_IN:
        out->ok = true;
        out->count = 1;
        out->ch[0].name = "state";
        out->ch[0].value = gpio_get_level(p->pin) ^ (p->active_low ? 1 : 0);
        out->ch[0].unit = "";
        break;
    case PT_COUNTER:
        out->ok = true;
        out->count = 1;
        out->ch[0].name = "count";
        out->ch[0].value = s_counts[p->pin];
        out->ch[0].unit = "";
        break;
    case PT_ANALOG:
        analog_read(p, out);
        break;
    case PT_DHT11:
    case PT_DHT22:
        drv_dht_read(p, out);
        break;
    case PT_DS18B20:
        drv_ds18b20_read(p, out);
        break;
    default:
        if (part_is_i2c(p)) drv_i2c_read(p, out);
        else snprintf(out->error, sizeof(out->error), "not readable");
        break;
    }
}

// ------------------------------------------------------------------ timers

static void timer_cb(void *arg)
{
    control_timer_fired((int)(intptr_t)arg);
}

void hal_timer_arm(int index, int ms)
{
    if (index < 0 || index >= MAX_PARTS) return;
    if (!s_timers[index]) {
        esp_timer_create_args_t a = {.callback = timer_cb, .arg = (void *)(intptr_t)index, .name = "autooff"};
        esp_timer_create(&a, &s_timers[index]);
    }
    esp_timer_stop(s_timers[index]);
    esp_timer_start_once(s_timers[index], (uint64_t)ms * 1000);
}

void hal_timer_cancel(int index)
{
    if (index >= 0 && index < MAX_PARTS && s_timers[index]) esp_timer_stop(s_timers[index]);
}

// ------------------------------------------------------------------ device facts

const char *hal_chip_name(void)
{
    return CONFIG_IDF_TARGET;
}

const char *hal_device_name(void)
{
    if (!s_devname[0]) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(s_devname, sizeof(s_devname), "esp32-mcp-%02x%02x", mac[4], mac[5]);
    }
    return s_devname;
}

#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_tsens;
#endif

void hal_board_stats(reading_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ok = true;
    int n = 0;
    out->ch[n].name = "uptime_s";
    out->ch[n].value = (double)(esp_timer_get_time() / 1000000);
    out->ch[n++].unit = "s";
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        out->ch[n].name = "wifi_rssi";
        out->ch[n].value = ap.rssi;
        out->ch[n++].unit = "dBm";
    }
    out->ch[n].name = "free_heap_kb";
    out->ch[n].value = heap_caps_get_free_size(MALLOC_CAP_DEFAULT) / 1024;
    out->ch[n++].unit = "KB";
#if SOC_TEMP_SENSOR_SUPPORTED
    if (n < MAX_CHANNELS) {
        if (!s_tsens) {
            temperature_sensor_config_t c = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
            if (temperature_sensor_install(&c, &s_tsens) == ESP_OK) temperature_sensor_enable(s_tsens);
        }
        float t;
        if (s_tsens && temperature_sensor_get_celsius(s_tsens, &t) == ESP_OK) {
            out->ch[n].name = "chip_temp";
            out->ch[n].value = t;
            out->ch[n++].unit = "C";
        }
    }
#endif
    out->count = n;
}

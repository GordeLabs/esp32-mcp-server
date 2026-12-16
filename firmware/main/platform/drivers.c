// ESP32-MCP: sensor drivers.
//  - DHT11/DHT22: single-wire, bit-banged with interrupts off for ~5 ms
//  - DS18B20: 1-Wire, bit-banged; conversion runs between samples so reads never block 750 ms
//  - BME280/BMP280, SHT3x, AHT20: I2C master driver, buses shared by pin pair
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "soc/soc_caps.h"
#include "drivers.h"

static const char *TAG = "drv";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void fail(reading_t *out, const char *msg)
{
    out->ok = false;
    snprintf(out->error, sizeof(out->error), "%s", msg);
}

static void set_temp(reading_t *out, int i, double c)
{
    out->ch[i].name = "temperature";
    out->ch[i].value = c;
    out->ch[i].unit = "C";
}

static void set_hum(reading_t *out, int i, double rh)
{
    out->ch[i].name = "humidity";
    out->ch[i].value = rh < 0 ? 0 : rh > 100 ? 100 : rh;
    out->ch[i].unit = "%";
}

// ================================================================== DHT

// Wait while the pin is at `level`; returns microseconds waited, or -1 on timeout.
static int IRAM_ATTR wait_while(int pin, int level, int timeout_us)
{
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(pin) == level) {
        if (esp_timer_get_time() - start > timeout_us) return -1;
    }
    return (int)(esp_timer_get_time() - start);
}

void drv_dht_read(part_t *p, reading_t *out)
{
    uint8_t b[5] = {0};
    int pin = p->pin;

    gpio_set_level(pin, 0);
    if (p->type == PT_DHT11) vTaskDelay(pdMS_TO_TICKS(20));
    else esp_rom_delay_us(1200);

    bool ok = true;
    portENTER_CRITICAL(&s_mux);
    gpio_set_level(pin, 1);
    esp_rom_delay_us(30);
    if (wait_while(pin, 1, 100) < 0 || wait_while(pin, 0, 100) < 0 || wait_while(pin, 1, 100) < 0) {
        ok = false;
    } else {
        for (int i = 0; i < 40; i++) {
            if (wait_while(pin, 0, 80) < 0) {
                ok = false;
                break;
            }
            int high = wait_while(pin, 1, 100);
            if (high < 0) {
                ok = false;
                break;
            }
            if (high > 40) b[i / 8] |= (uint8_t)(1 << (7 - (i % 8)));
        }
    }
    portEXIT_CRITICAL(&s_mux);
    gpio_set_level(pin, 1);

    if (!ok) return fail(out, "no answer from the DHT sensor; check wiring and pull-up");
    if ((uint8_t)(b[0] + b[1] + b[2] + b[3]) != b[4]) return fail(out, "DHT checksum error");

    double t, h;
    if (p->type == PT_DHT11) {
        h = b[0] + b[1] / 10.0;
        t = (b[2] & 0x7f) + b[3] / 10.0;
        if (b[2] & 0x80) t = -t;
    } else {
        h = ((b[0] << 8) | b[1]) / 10.0;
        t = (((b[2] & 0x7f) << 8) | b[3]) / 10.0;
        if (b[2] & 0x80) t = -t;
    }
    out->ok = true;
    out->count = 2;
    set_temp(out, 0, t);
    set_hum(out, 1, h);
}

// ================================================================== DS18B20 (1-Wire)

static bool ow_reset(int pin)
{
    gpio_set_level(pin, 0);
    esp_rom_delay_us(480);
    portENTER_CRITICAL(&s_mux);
    gpio_set_level(pin, 1);
    esp_rom_delay_us(70);
    bool present = gpio_get_level(pin) == 0;
    portEXIT_CRITICAL(&s_mux);
    esp_rom_delay_us(410);
    return present;
}

static void ow_write_bit(int pin, int bit)
{
    portENTER_CRITICAL(&s_mux);
    gpio_set_level(pin, 0);
    esp_rom_delay_us(bit ? 6 : 60);
    gpio_set_level(pin, 1);
    esp_rom_delay_us(bit ? 64 : 10);
    portEXIT_CRITICAL(&s_mux);
}

static int ow_read_bit(int pin)
{
    portENTER_CRITICAL(&s_mux);
    gpio_set_level(pin, 0);
    esp_rom_delay_us(3);
    gpio_set_level(pin, 1);
    esp_rom_delay_us(10);
    int bit = gpio_get_level(pin);
    portEXIT_CRITICAL(&s_mux);
    esp_rom_delay_us(53);
    return bit;
}

static void ow_write(int pin, uint8_t v)
{
    for (int i = 0; i < 8; i++) ow_write_bit(pin, (v >> i) & 1);
}

static uint8_t ow_read(int pin)
{
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint8_t)(ow_read_bit(pin) << i);
    return v;
}

static uint8_t crc8_maxim(const uint8_t *d, int n)
{
    uint8_t crc = 0;
    for (int i = 0; i < n; i++) {
        uint8_t in = d[i];
        for (int j = 0; j < 8; j++) {
            uint8_t mix = (crc ^ in) & 1;
            crc >>= 1;
            if (mix) crc ^= 0x8C;
            in >>= 1;
        }
    }
    return crc;
}

static bool s_ds_started[GPIO_NUM_MAX];

void drv_ds18b20_read(part_t *p, reading_t *out)
{
    int pin = p->pin;
    if (!s_ds_started[pin]) {
        if (!ow_reset(pin)) return fail(out, "no DS18B20 found; check wiring and the 4.7k pull-up");
        ow_write(pin, 0xCC); // skip ROM: one sensor per pin
        ow_write(pin, 0x44); // start conversion
        s_ds_started[pin] = true;
        return fail(out, "first conversion running");
    }
    s_ds_started[pin] = false;
    if (!ow_reset(pin)) return fail(out, "DS18B20 stopped answering");
    ow_write(pin, 0xCC);
    ow_write(pin, 0xBE); // read scratchpad
    uint8_t s[9];
    for (int i = 0; i < 9; i++) s[i] = ow_read(pin);
    // start the next conversion right away so the next sample is ready
    if (ow_reset(pin)) {
        ow_write(pin, 0xCC);
        ow_write(pin, 0x44);
        s_ds_started[pin] = true;
    }
    if (crc8_maxim(s, 8) != s[8]) return fail(out, "DS18B20 CRC error");
    int16_t raw = (int16_t)((s[1] << 8) | s[0]);
    double c = raw / 16.0;
    if (c == 85.0) return fail(out, "DS18B20 returned its power-on value; check power");
    out->ok = true;
    out->count = 1;
    set_temp(out, 0, c);
}

// ================================================================== I2C

#ifdef SOC_HP_I2C_NUM
#define I2C_PORTS SOC_HP_I2C_NUM
#else
#define I2C_PORTS SOC_I2C_NUM
#endif

static struct {
    int sda, scl;
    i2c_master_bus_handle_t bus;
} s_bus[I2C_PORTS];

typedef struct {
    const part_t *part;
    i2c_master_dev_handle_t dev;
    uint8_t addr;
    bool ready;
    // BME280/BMP280 calibration
    uint16_t T1, P1;
    int16_t T2, T3, P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3;
    int16_t H2, H4, H5;
    int8_t H6;
    bool has_hum;
} i2c_dev_t;

static i2c_dev_t s_dev[MAX_PARTS];

void drv_i2c_begin(void)
{
    memset(s_dev, 0, sizeof(s_dev));
}

void drv_i2c_end(void)
{
    for (int i = 0; i < MAX_PARTS; i++) {
        if (s_dev[i].dev) i2c_master_bus_rm_device(s_dev[i].dev);
    }
    memset(s_dev, 0, sizeof(s_dev));
    for (int i = 0; i < I2C_PORTS; i++) {
        if (s_bus[i].bus) i2c_del_master_bus(s_bus[i].bus);
        s_bus[i].bus = NULL;
    }
}

static i2c_master_bus_handle_t bus_for(int sda, int scl)
{
    for (int i = 0; i < I2C_PORTS; i++) {
        if (s_bus[i].bus && s_bus[i].sda == sda && s_bus[i].scl == scl) return s_bus[i].bus;
    }
    for (int i = 0; i < I2C_PORTS; i++) {
        if (s_bus[i].bus) continue;
        i2c_master_bus_config_t c = {
            .i2c_port = i,
            .sda_io_num = sda,
            .scl_io_num = scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        if (i2c_new_master_bus(&c, &s_bus[i].bus) != ESP_OK) {
            ESP_LOGE(TAG, "I2C bus on %d/%d failed", sda, scl);
            return NULL;
        }
        s_bus[i].sda = sda;
        s_bus[i].scl = scl;
        return s_bus[i].bus;
    }
    ESP_LOGE(TAG, "this chip has only %d I2C bus(es)", I2C_PORTS);
    return NULL;
}

static esp_err_t rd(i2c_dev_t *d, uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(d->dev, &reg, 1, buf, n, 100);
}

static esp_err_t wr(i2c_dev_t *d, uint8_t reg, uint8_t v)
{
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(d->dev, b, 2, 100);
}

static uint8_t default_addr(part_type_t t, int attempt)
{
    switch (t) {
    case PT_BME280:
    case PT_BMP280: return attempt ? 0x77 : 0x76;
    case PT_SHT3X: return attempt ? 0x45 : 0x44;
    case PT_AHT20: return 0x38;
    default: return 0;
    }
}

static esp_err_t attach(i2c_dev_t *d, const part_t *p)
{
    i2c_master_bus_handle_t bus = bus_for(p->sda, p->scl);
    if (!bus) return ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        uint8_t addr = p->addr ? p->addr : default_addr(p->type, attempt);
        if (attempt && (p->addr || addr == default_addr(p->type, 0))) break;
        if (i2c_master_probe(bus, addr, 50) != ESP_OK) continue;
        i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 100000};
        if (i2c_master_bus_add_device(bus, &dc, &d->dev) != ESP_OK) return ESP_FAIL;
        d->addr = addr;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

static i2c_dev_t *dev_for(const part_t *p)
{
    for (int i = 0; i < MAX_PARTS; i++) {
        if (s_dev[i].part == p) return &s_dev[i];
    }
    for (int i = 0; i < MAX_PARTS; i++) {
        if (!s_dev[i].part) {
            s_dev[i].part = p;
            return &s_dev[i];
        }
    }
    return NULL;
}

static uint16_t u16le(const uint8_t *b) { return (uint16_t)(b[0] | (b[1] << 8)); }
static int16_t s16le(const uint8_t *b) { return (int16_t)(b[0] | (b[1] << 8)); }

static esp_err_t bme_setup(i2c_dev_t *d, const part_t *p)
{
    uint8_t id = 0;
    if (rd(d, 0xD0, &id, 1) != ESP_OK) return ESP_FAIL;
    if (id != 0x60 && id != 0x58 && id != 0x56 && id != 0x57) return ESP_ERR_INVALID_RESPONSE;
    d->has_hum = (id == 0x60);
    uint8_t c[26];
    if (rd(d, 0x88, c, 26) != ESP_OK) return ESP_FAIL;
    d->T1 = u16le(c + 0);
    d->T2 = s16le(c + 2);
    d->T3 = s16le(c + 4);
    d->P1 = u16le(c + 6);
    d->P2 = s16le(c + 8);
    d->P3 = s16le(c + 10);
    d->P4 = s16le(c + 12);
    d->P5 = s16le(c + 14);
    d->P6 = s16le(c + 16);
    d->P7 = s16le(c + 18);
    d->P8 = s16le(c + 20);
    d->P9 = s16le(c + 22);
    d->H1 = c[25];
    if (d->has_hum) {
        uint8_t h[7];
        if (rd(d, 0xE1, h, 7) != ESP_OK) return ESP_FAIL;
        d->H2 = s16le(h);
        d->H3 = h[2];
        d->H4 = (int16_t)((int8_t)h[3] * 16 | (h[4] & 0x0F));
        d->H5 = (int16_t)((int8_t)h[5] * 16 | (h[4] >> 4));
        d->H6 = (int8_t)h[6];
        wr(d, 0xF2, 0x01); // humidity x1 (must be written before ctrl_meas)
    }
    wr(d, 0xF5, 0xA0); // standby 1000 ms, filter off
    wr(d, 0xF4, 0x27); // temp x1, pressure x1, normal mode
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

static void bme_read(i2c_dev_t *d, const part_t *p, reading_t *out)
{
    uint8_t b[8];
    if (rd(d, 0xF7, b, d->has_hum ? 8 : 6) != ESP_OK) return fail(out, "sensor stopped answering on I2C");
    int32_t adc_P = (b[0] << 12) | (b[1] << 4) | (b[2] >> 4);
    int32_t adc_T = (b[3] << 12) | (b[4] << 4) | (b[5] >> 4);
    if (adc_T == 0x80000) return fail(out, "measurement not ready");

    double v1 = (adc_T / 16384.0 - d->T1 / 1024.0) * d->T2;
    double v2 = (adc_T / 131072.0 - d->T1 / 8192.0) * (adc_T / 131072.0 - d->T1 / 8192.0) * d->T3;
    double t_fine = v1 + v2;
    double T = t_fine / 5120.0;

    v1 = t_fine / 2.0 - 64000.0;
    v2 = v1 * v1 * d->P6 / 32768.0;
    v2 = v2 + v1 * d->P5 * 2.0;
    v2 = v2 / 4.0 + d->P4 * 65536.0;
    v1 = (d->P3 * v1 * v1 / 524288.0 + d->P2 * v1) / 524288.0;
    v1 = (1.0 + v1 / 32768.0) * d->P1;
    double P = 0;
    if (v1 != 0) {
        P = 1048576.0 - adc_P;
        P = (P - v2 / 4096.0) * 6250.0 / v1;
        v1 = d->P9 * P * P / 2147483648.0;
        v2 = P * d->P8 / 32768.0;
        P = P + (v1 + v2 + d->P7) / 16.0;
    }

    out->ok = true;
    int n = 0;
    set_temp(out, n++, T);
    if (d->has_hum && p->type == PT_BME280) {
        int32_t adc_H = (b[6] << 8) | b[7];
        double h = t_fine - 76800.0;
        h = (adc_H - (d->H4 * 64.0 + d->H5 / 16384.0 * h)) *
            (d->H2 / 65536.0 * (1.0 + d->H6 / 67108864.0 * h * (1.0 + d->H3 / 67108864.0 * h)));
        h = h * (1.0 - d->H1 * h / 524288.0);
        set_hum(out, n++, h);
    }
    out->ch[n].name = "pressure";
    out->ch[n].value = P / 100.0;
    out->ch[n++].unit = "hPa";
    out->count = n;
}

static uint8_t crc8_sht(const uint8_t *d, int n)
{
    uint8_t crc = 0xFF;
    for (int i = 0; i < n; i++) {
        crc ^= d[i];
        for (int j = 0; j < 8; j++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
    }
    return crc;
}

static void sht_read(i2c_dev_t *d, reading_t *out)
{
    uint8_t cmd[2] = {0x24, 0x00}; // single shot, high repeatability, no clock stretching
    if (i2c_master_transmit(d->dev, cmd, 2, 100) != ESP_OK) return fail(out, "SHT3x stopped answering");
    vTaskDelay(pdMS_TO_TICKS(16));
    uint8_t b[6];
    if (i2c_master_receive(d->dev, b, 6, 100) != ESP_OK) return fail(out, "SHT3x read failed");
    if (crc8_sht(b, 2) != b[2] || crc8_sht(b + 3, 2) != b[5]) return fail(out, "SHT3x CRC error");
    out->ok = true;
    out->count = 2;
    set_temp(out, 0, -45.0 + 175.0 * ((b[0] << 8) | b[1]) / 65535.0);
    set_hum(out, 1, 100.0 * ((b[3] << 8) | b[4]) / 65535.0);
}

static esp_err_t aht_setup(i2c_dev_t *d)
{
    uint8_t st = 0;
    if (i2c_master_receive(d->dev, &st, 1, 100) != ESP_OK) return ESP_FAIL;
    if (!(st & 0x08)) {
        uint8_t init[3] = {0xBE, 0x08, 0x00};
        i2c_master_transmit(d->dev, init, 3, 100);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

static void aht_read(i2c_dev_t *d, reading_t *out)
{
    uint8_t trig[3] = {0xAC, 0x33, 0x00};
    if (i2c_master_transmit(d->dev, trig, 3, 100) != ESP_OK) return fail(out, "AHT20 stopped answering");
    vTaskDelay(pdMS_TO_TICKS(80));
    uint8_t b[7];
    if (i2c_master_receive(d->dev, b, 7, 100) != ESP_OK) return fail(out, "AHT20 read failed");
    if (b[0] & 0x80) return fail(out, "AHT20 busy");
    if (crc8_sht(b, 6) != b[6]) return fail(out, "AHT20 CRC error");
    uint32_t rh = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
    uint32_t t = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
    out->ok = true;
    out->count = 2;
    set_temp(out, 0, t * 200.0 / 1048576.0 - 50.0);
    set_hum(out, 1, rh * 100.0 / 1048576.0);
}

void drv_i2c_read(part_t *p, reading_t *out)
{
    i2c_dev_t *d = dev_for(p);
    if (!d) return fail(out, "too many I2C parts");
    if (!d->ready) {
        if (!d->dev) {
            esp_err_t e = attach(d, p);
            if (e == ESP_ERR_NOT_FOUND) return fail(out, "nothing answers on I2C; check SDA/SCL wiring and address");
            if (e != ESP_OK) return fail(out, "I2C setup failed");
        }
        esp_err_t e = ESP_OK;
        if (p->type == PT_BME280 || p->type == PT_BMP280) e = bme_setup(d, p);
        else if (p->type == PT_AHT20) e = aht_setup(d);
        if (e == ESP_ERR_INVALID_RESPONSE) return fail(out, "a different chip answers at this address");
        if (e != ESP_OK) return fail(out, "sensor did not accept setup");
        d->ready = true;
    }
    switch (p->type) {
    case PT_BME280:
    case PT_BMP280: bme_read(d, p, out); break;
    case PT_SHT3X: sht_read(d, out); break;
    case PT_AHT20: aht_read(d, out); break;
    default: fail(out, "not an I2C sensor"); break;
    }
    if (!out->ok) d->ready = false; // re-run setup next time (sensor may have been replugged)
}

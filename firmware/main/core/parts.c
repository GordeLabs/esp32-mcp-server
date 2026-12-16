#include <string.h>
#include "parts.h"

static const char *const TYPE_NAMES[PT__COUNT] = {
    [PT_RELAY] = "relay",
    [PT_GPIO_OUT] = "gpio_out",
    [PT_PWM] = "pwm",
    [PT_SERVO] = "servo",
    [PT_DIGITAL_IN] = "digital_in",
    [PT_ANALOG] = "analog",
    [PT_COUNTER] = "counter",
    [PT_DHT11] = "dht11",
    [PT_DHT22] = "dht22",
    [PT_DS18B20] = "ds18b20",
    [PT_BME280] = "bme280",
    [PT_BMP280] = "bmp280",
    [PT_SHT3X] = "sht3x",
    [PT_AHT20] = "aht20",
};

const char *part_type_name(part_type_t t)
{
    return (t >= 0 && t < PT__COUNT) ? TYPE_NAMES[t] : "unknown";
}

bool part_type_from_name(const char *s, part_type_t *out)
{
    if (!s) return false;
    for (int i = 0; i < PT__COUNT; i++) {
        if (strcmp(s, TYPE_NAMES[i]) == 0) {
            *out = (part_type_t)i;
            return true;
        }
    }
    return false;
}

bool part_is_output(const part_t *p)
{
    return p->type == PT_RELAY || p->type == PT_GPIO_OUT || p->type == PT_PWM || p->type == PT_SERVO;
}

bool part_is_i2c(const part_t *p)
{
    return p->type == PT_BME280 || p->type == PT_BMP280 || p->type == PT_SHT3X || p->type == PT_AHT20;
}

const char *part_kind(const part_t *p)
{
    if (part_is_output(p)) return "output";
    if (p->type == PT_DIGITAL_IN || p->type == PT_COUNTER) return "input";
    return "sensor";
}

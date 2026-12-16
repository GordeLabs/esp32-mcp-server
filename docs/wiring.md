# Wiring notes

## Pins to avoid

The Parts editor refuses these pins, but it helps to know about them when you plan the wiring:

- **Flash pins** (ESP32: GPIO 6–11; S2/S3: 26–32; C3: 12–17; C6: 24–30). Using them crashes the board.
- **Input-only pins** (ESP32: GPIO 34–39). These work for sensors but can't drive a relay.
- **Analog with Wi-Fi.** Only ADC1 pins work while Wi-Fi is on (ESP32: GPIO 32–39).
- **Strapping pins** (ESP32: GPIO 0, 2, 5, 12, 15) work, but a relay on them can click at boot.

## Relays

Most cheap relay modules switch **on when the input is low**. If yours does, tick **active low** (the
4-channel preset already has it set). Power the module from 5 V, connect its GND to the ESP32 GND, and
drive IN1…IN4 from GPIO pins.

## I2C sensors (BME280, BMP280, SHT3x, AHT20)

Connect SDA and SCL (the presets use GPIO 21 and 22 on ESP32), 3.3 V and GND. Several I2C sensors can
share the same two pins. If a reading says "nothing answers on I2C", check the wiring and the sensor's
address.

## DHT11, DHT22 and DS18B20

Each one uses a single data pin with a 4.7–10 kΩ pull-up resistor to 3.3 V. Many breakout boards
already have the resistor.

## Analog sensors

Analog readings run from 0 to 3.3 V. To get useful units, add a map such as `[3000, 1200, 0, 100]`,
which means a raw value of 3000 reads as 0 % and 1200 reads as 100 %. A capacitive soil sensor reads
higher when the soil is dry, so its map runs backwards like this one.

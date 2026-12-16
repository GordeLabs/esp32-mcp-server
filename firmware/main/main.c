// ESP32-MCP firmware entry point.
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "driver/gpio.h"
#include "sdkconfig.h"
#include "config.h"
#include "device.h"
#include "hal.h"
#include "storage.h"
#include "auth.h"
#include "net.h"
#include "web.h"
#include "improv.h"
#include "version.h"

static const char *TAG = "esp32-mcp";

#if CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C6
#define BOOT_BUTTON 9
#else
#define BOOT_BUTTON 0
#endif

static device_config_t s_boot_cfg; // large; keep off the stack

static void load_config(void)
{
    config_default(&s_boot_cfg, hal_device_name());
    char *json = storage_get_str(KEY_CONFIG);
    if (json) {
        char errs[512];
        if (config_parse(json, &s_boot_cfg, errs, sizeof(errs)) != 0) {
            ESP_LOGE(TAG, "stored config is invalid, starting with no parts:\n%s", errs);
            config_default(&s_boot_cfg, hal_device_name());
        }
        free(json);
    }
}

static bool pin_in_use(int pin)
{
    const device_config_t *c = dev_config();
    for (int i = 0; i < c->count; i++) {
        const part_t *p = &c->parts[i];
        if (p->pin == pin || p->sda == pin || p->scl == pin) return true;
    }
    return false;
}

// Hold the BOOT button for 10 s to wipe Wi-Fi, password, tokens and config.
static void button_poll(int *held_ms)
{
#if CONFIG_ESP32MCP_QEMU
    return;
#endif
    static bool seen_released;
    if (pin_in_use(BOOT_BUTTON)) return;
    int level = gpio_get_level(BOOT_BUTTON);
    if (level == 1) seen_released = true;
    if (!seen_released) return; // a pin stuck low at power-up must never wipe the board
    if (level == 0) {
        *held_ms += 100;
        if (*held_ms == 3000) ESP_LOGW(TAG, "keep holding BOOT for a factory reset");
        if (*held_ms >= 10000) {
            ESP_LOGW(TAG, "factory reset");
            storage_factory_reset();
            esp_restart();
        }
    } else {
        *held_ms = 0;
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "%s %s on %s", ESP32MCP_NAME, ESP32MCP_VERSION, hal_chip_name());
    storage_init();
    auth_init();
    load_config();
    dev_init(&s_boot_cfg); // outputs go to their boot state as early as possible
    evlog_add("system", "started, %d parts", s_boot_cfg.count);

    net_start(s_boot_cfg.name);
    web_start();
    improv_start();

    if (!pin_in_use(BOOT_BUTTON)) {
        gpio_set_direction(BOOT_BUTTON, GPIO_MODE_INPUT);
        gpio_set_pull_mode(BOOT_BUTTON, GPIO_PULLUP_ONLY);
    }

    int ticks = 0, held = 0;
    bool marked_valid = false;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(100));
        button_poll(&held);
        if (++ticks % 20 == 0) dev_sample(); // every 2 s
        if (!marked_valid && ticks >= 300) {
            // Running fine for 30 s after an update: keep this firmware (otherwise the bootloader rolls back).
            esp_ota_mark_app_valid_cancel_rollback();
            marked_valid = true;
        }
    }
}

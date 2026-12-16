// ESP32-MCP: Improv Wi-Fi over serial (https://www.improv-wifi.com/serial/).
// Lets the install page send Wi-Fi credentials over the same USB cable used for flashing.
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"
#if SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#endif
#include "improv.h"
#include "net.h"
#include "version.h"
#include "hal.h"

static const char *TAG = "improv";

enum { TYPE_STATE = 1, TYPE_ERROR = 2, TYPE_RPC = 3, TYPE_RESULT = 4 };
enum { ST_READY = 2, ST_PROVISIONING = 3, ST_PROVISIONED = 4 };
enum { ERR_NONE = 0, ERR_INVALID = 1, ERR_UNKNOWN_CMD = 2, ERR_CONNECT = 3, ERR_UNKNOWN = 0xFF };
enum { CMD_WIFI = 1, CMD_STATE = 2, CMD_INFO = 3, CMD_SCAN = 4 };

typedef enum { PORT_UART, PORT_USB } port_t;

static void port_write(port_t port, const uint8_t *b, size_t n)
{
#if SOC_USB_SERIAL_JTAG_SUPPORTED
    if (port == PORT_USB) {
        usb_serial_jtag_write_bytes(b, n, pdMS_TO_TICKS(50));
        return;
    }
#endif
#if CONFIG_ESP_CONSOLE_UART
    uart_write_bytes(CONFIG_ESP_CONSOLE_UART_NUM, b, n);
#endif
}

static void send_packet(port_t port, uint8_t type, const uint8_t *data, uint8_t len)
{
    uint8_t buf[11 + 255];
    memcpy(buf, "IMPROV", 6);
    buf[6] = 1;
    buf[7] = type;
    buf[8] = len;
    if (len) memcpy(buf + 9, data, len);
    uint8_t sum = 0;
    for (int i = 0; i < 9 + len; i++) sum += buf[i];
    buf[9 + len] = sum;
    buf[10 + len] = '\n';
    port_write(port, buf, 11 + len);
}

static void send_state(port_t port, uint8_t st)
{
    send_packet(port, TYPE_STATE, &st, 1);
}

static void send_error(port_t port, uint8_t err)
{
    send_packet(port, TYPE_ERROR, &err, 1);
}

// RPC result: command, total length, then length-prefixed strings.
static void send_result(port_t port, uint8_t cmd, const char *const *strs, int n)
{
    uint8_t data[250];
    int pos = 2;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(strs[i]);
        if (pos + 1 + l > sizeof(data)) break;
        data[pos++] = (uint8_t)l;
        memcpy(data + pos, strs[i], l);
        pos += l;
    }
    data[0] = cmd;
    data[1] = (uint8_t)(pos - 2);
    send_packet(port, TYPE_RESULT, data, (uint8_t)pos);
}

static void send_url(port_t port, uint8_t cmd)
{
    char url[48];
    snprintf(url, sizeof(url), "http://%s/", net_ip());
    const char *s[] = {url};
    send_result(port, cmd, s, 1);
}

static const char *chip_family(void)
{
#if CONFIG_IDF_TARGET_ESP32
    return "ESP32";
#elif CONFIG_IDF_TARGET_ESP32S2
    return "ESP32-S2";
#elif CONFIG_IDF_TARGET_ESP32S3
    return "ESP32-S3";
#elif CONFIG_IDF_TARGET_ESP32C3
    return "ESP32-C3";
#elif CONFIG_IDF_TARGET_ESP32C6
    return "ESP32-C6";
#else
    return CONFIG_IDF_TARGET;
#endif
}

typedef struct {
    port_t port;
} scan_ctx_t;

static void scan_cb(const char *ssid, int rssi, bool secure, void *arg)
{
    scan_ctx_t *c = arg;
    char r[8];
    snprintf(r, sizeof(r), "%d", rssi);
    const char *s[] = {ssid, r, secure ? "YES" : "NO"};
    send_result(c->port, CMD_SCAN, s, 3);
}

static void handle_rpc(port_t port, const uint8_t *d, uint8_t len)
{
    if (len < 2 || d[1] != len - 2) {
        send_error(port, ERR_INVALID);
        return;
    }
    uint8_t cmd = d[0];
    const uint8_t *p = d + 2;
    uint8_t plen = d[1];
    switch (cmd) {
    case CMD_WIFI: {
        if (plen < 1 || p[0] + 1 > plen) {
            send_error(port, ERR_INVALID);
            return;
        }
        char ssid[33] = {0}, pass[65] = {0};
        uint8_t sl = p[0];
        memcpy(ssid, p + 1, sl < 32 ? sl : 32);
        if (1 + sl < plen) {
            uint8_t pl = p[1 + sl];
            if (2 + sl + pl > plen) {
                send_error(port, ERR_INVALID);
                return;
            }
            memcpy(pass, p + 2 + sl, pl < 64 ? pl : 64);
        }
        send_error(port, ERR_NONE);
        send_state(port, ST_PROVISIONING);
        net_connect(ssid, pass);
        for (int i = 0; i < 300 && net_state() != NET_ONLINE; i++) vTaskDelay(pdMS_TO_TICKS(100));
        if (net_state() == NET_ONLINE) {
            send_state(port, ST_PROVISIONED);
            send_url(port, CMD_WIFI);
        } else {
            send_error(port, ERR_CONNECT);
            send_state(port, ST_READY);
        }
        break;
    }
    case CMD_STATE:
        if (net_state() == NET_ONLINE) {
            send_state(port, ST_PROVISIONED);
            send_url(port, CMD_STATE);
        } else {
            send_state(port, ST_READY);
        }
        break;
    case CMD_INFO: {
        const char *s[] = {ESP32MCP_NAME, ESP32MCP_VERSION, chip_family(), hal_device_name()};
        send_result(port, CMD_INFO, s, 4);
        break;
    }
    case CMD_SCAN: {
        scan_ctx_t c = {.port = port};
        net_scan(scan_cb, &c);
        send_result(port, CMD_SCAN, NULL, 0);
        break;
    }
    default:
        send_error(port, ERR_UNKNOWN_CMD);
        break;
    }
}

typedef struct {
    uint8_t buf[9 + 256 + 1];
    int pos;
} parser_t;

static void feed(parser_t *ps, port_t port, uint8_t c)
{
    static const char hdr[] = "IMPROV";
    if (ps->pos < 6) {
        if (c == (uint8_t)hdr[ps->pos]) {
            ps->buf[ps->pos++] = c;
        } else if (c == 'I') {
            ps->buf[0] = c;
            ps->pos = 1;
        } else {
            ps->pos = 0;
        }
        return;
    }
    ps->buf[ps->pos++] = c;
    if (ps->pos == 7 && c != 1) {
        ps->pos = 0; // unsupported version
        return;
    }
    if (ps->pos < 9) return;
    uint8_t len = ps->buf[8];
    if (ps->pos < 9 + len + 1) return;
    uint8_t sum = 0;
    for (int i = 0; i < 9 + len; i++) sum += ps->buf[i];
    uint8_t type = ps->buf[7];
    bool ok = sum == ps->buf[9 + len];
    ps->pos = 0;
    if (!ok) {
        send_error(port, ERR_INVALID);
        return;
    }
    if (type == TYPE_RPC) handle_rpc(port, ps->buf + 9, len);
}

static void improv_task(void *arg)
{
#if CONFIG_ESP_CONSOLE_UART
    static parser_t uart_ps;
#endif
#if SOC_USB_SERIAL_JTAG_SUPPORTED
    static parser_t usb_ps;
#endif
    uint8_t chunk[64];
    while (true) {
        bool idle = true;
#if CONFIG_ESP_CONSOLE_UART
        int n = uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, chunk, sizeof(chunk), pdMS_TO_TICKS(20));
        for (int i = 0; i < n; i++) feed(&uart_ps, PORT_UART, chunk[i]);
        if (n > 0) idle = false;
#endif
#if SOC_USB_SERIAL_JTAG_SUPPORTED
        int m = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(20));
        for (int i = 0; i < m; i++) feed(&usb_ps, PORT_USB, chunk[i]);
        if (m > 0) idle = false;
#endif
        if (idle) vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void improv_start(void)
{
#if CONFIG_ESP_CONSOLE_UART
    if (!uart_is_driver_installed(CONFIG_ESP_CONSOLE_UART_NUM)) {
        uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 512, 0, 0, NULL, 0);
    }
#endif
#if SOC_USB_SERIAL_JTAG_SUPPORTED
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usb_serial_jtag_driver_install(&c);
    }
#endif
    xTaskCreate(improv_task, "improv", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "listening for Improv Wi-Fi on the serial port");
}

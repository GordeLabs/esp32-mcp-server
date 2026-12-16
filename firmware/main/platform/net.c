#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "cJSON.h"
#include "sdkconfig.h"
#if CONFIG_ESP32MCP_QEMU
#include "esp_eth.h"
#endif
#include "net.h"
#include "storage.h"
#include "version.h"

static const char *TAG = "net";

static esp_netif_t *s_sta, *s_ap;
static volatile net_state_t s_state = NET_SETUP_AP;
static volatile bool s_ap_on, s_connect_failed;
static char s_ip[16] = "192.168.4.1";
static char s_ssid[33];
static char s_host[33];
static int s_retries;
static esp_timer_handle_t s_ap_off_timer, s_reconnect_timer;
static bool s_mdns_up;

net_state_t net_state(void) { return s_state; }
bool net_ap_active(void) { return s_ap_on; }
const char *net_ip(void) { return s_ip; }
const char *net_ssid(void) { return s_ssid; }
bool net_last_connect_failed(void) { return s_connect_failed; }

// ------------------------------------------------------------------ mDNS

static void mdns_announce(void)
{
    if (!s_mdns_up) {
        if (mdns_init() != ESP_OK) return;
        s_mdns_up = true;
    }
    mdns_hostname_set(s_host);
    mdns_instance_name_set("ESP32-MCP board");
    mdns_service_remove_all();
    mdns_txt_item_t txt[] = {
        {"path", "/mcp"},
        {"fw", ESP32MCP_VERSION},
        {"auth", "bearer"},
    };
    mdns_service_add(NULL, "_mcp", "_tcp", 80, txt, 3);
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
}

void net_set_hostname(const char *hostname)
{
    snprintf(s_host, sizeof(s_host), "%s", hostname);
    if (s_sta) esp_netif_set_hostname(s_sta, s_host);
    if (s_mdns_up) mdns_announce();
}

// ------------------------------------------------------------------ captive DNS

// Answers every A query with the AP address so phones open the setup page.
static void dns_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "captive DNS bind failed");
        if (sock >= 0) close(sock);
        vTaskDelete(NULL);
        return;
    }
    struct timeval tv = {.tv_sec = 1};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    uint8_t buf[512];
    while (true) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) {
            if (!s_ap_on) break;
            continue;
        }
        if (n < 12) continue;
        // find end of the question name
        int q = 12;
        while (q < n && buf[q]) q += buf[q] + 1;
        q += 5; // zero byte + qtype + qclass
        if (q > n) continue;
        uint16_t qtype = (buf[q - 4] << 8) | buf[q - 3];
        buf[2] = 0x84 | (buf[2] & 0x01); // response, authoritative, keep RD
        buf[3] = 0x80;                   // RA, no error
        buf[6] = 0;
        buf[7] = (qtype == 1) ? 1 : 0; // one answer for A queries
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        int len = q;
        if (qtype == 1) {
            uint8_t ans[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 4, 1};
            memcpy(buf + q, ans, sizeof(ans));
            len += sizeof(ans);
        }
        sendto(sock, buf, len, 0, (struct sockaddr *)&from, fl);
    }
    close(sock);
    vTaskDelete(NULL);
}

// ------------------------------------------------------------------ Wi-Fi

static void ap_start(void)
{
    if (s_ap_on) return;
    wifi_config_t ap = {0};
    size_t sl = strnlen(s_host, sizeof(ap.ap.ssid));
    memcpy(ap.ap.ssid, s_host, sl);
    ap.ap.ssid_len = sl;
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN; // setup only; the web page still needs the admin password once claimed
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    s_ap_on = true;
    xTaskCreate(dns_task, "dns", 3072, NULL, 4, NULL);
    ESP_LOGI(TAG, "setup access point \"%s\" is on, open http://192.168.4.1", s_host);
}

static void ap_stop_cb(void *arg)
{
    if (s_state != NET_ONLINE || !s_ap_on) return;
    s_ap_on = false;
    esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_LOGI(TAG, "setup access point off");
}

static void reconnect_cb(void *arg)
{
    if (s_ssid[0] && s_state != NET_ONLINE) esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_ssid[0]) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_state == NET_ONLINE) ESP_LOGW(TAG, "Wi-Fi lost, reconnecting");
        s_state = s_ssid[0] ? NET_CONNECTING : NET_SETUP_AP;
        s_retries++;
        if (s_retries == 6) {
            s_connect_failed = true;
            ap_start(); // can't reach the network: open the setup AP alongside
        }
        if (s_ssid[0]) {
            int64_t delay_ms = s_retries < 6 ? 1000 : 10000;
            esp_timer_stop(s_reconnect_timer);
            esp_timer_start_once(s_reconnect_timer, delay_ms * 1000);
        }
    } else if (base == IP_EVENT && (id == IP_EVENT_STA_GOT_IP || id == IP_EVENT_ETH_GOT_IP)) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_state = NET_ONLINE;
        s_retries = 0;
        s_connect_failed = false;
        ESP_LOGI(TAG, "online: http://%s/  (http://%s.local/)", s_ip, s_host);
        mdns_announce();
        if (s_ap_on) esp_timer_start_once(s_ap_off_timer, 120LL * 1000000); // give the setup page time to redirect
    }
}

void net_connect(const char *ssid, const char *pass)
{
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    storage_set_str(KEY_WIFI_SSID, ssid);
    storage_set_str(KEY_WIFI_PASS, pass ? pass : "");
    wifi_config_t sta = {0};
    snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%s", ssid);
    snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%s", pass ? pass : "");
    sta.sta.threshold.authmode = (pass && pass[0]) ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
    s_retries = 0;
    s_connect_failed = false;
    s_state = NET_CONNECTING;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    esp_wifi_connect();
}

int net_scan(net_scan_cb cb, void *ctx)
{
    wifi_scan_config_t sc = {.show_hidden = false};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return 0;
    uint16_t n = 20;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    if (!recs) return 0;
    esp_wifi_scan_get_ap_records(&n, recs);
    int count = 0;
    for (int i = 0; i < n; i++) {
        if (!recs[i].ssid[0]) continue;
        bool dup = false;
        for (int j = 0; j < i; j++) dup |= strcmp((char *)recs[i].ssid, (char *)recs[j].ssid) == 0;
        if (dup) continue;
        cb((char *)recs[i].ssid, recs[i].rssi, recs[i].authmode != WIFI_AUTH_OPEN, ctx);
        count++;
    }
    free(recs);
    return count;
}

static void scan_json_cb(const char *ssid, int rssi, bool secure, void *ctx)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ssid", ssid);
    cJSON_AddNumberToObject(o, "rssi", rssi);
    cJSON_AddBoolToObject(o, "secure", secure);
    cJSON_AddItemToArray((cJSON *)ctx, o);
}

char *net_scan_json(void)
{
    cJSON *arr = cJSON_CreateArray();
    net_scan(scan_json_cb, arr);
    char *s = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return s;
}

#if CONFIG_ESP32MCP_QEMU
static void eth_start(void)
{
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *eth_netif = esp_netif_new(&cfg);
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.autonego_timeout_ms = 100;
    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_dp83848(&phy_config);
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    ESP_ERROR_CHECK(esp_eth_driver_install(&config, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth)));
    esp_netif_set_hostname(eth_netif, s_host);
    ESP_ERROR_CHECK(esp_eth_start(eth));
    s_state = NET_CONNECTING;
    snprintf(s_ssid, sizeof(s_ssid), "qemu-ethernet");
}
#endif

void net_start(const char *hostname)
{
    snprintf(s_host, sizeof(s_host), "%s", hostname);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_timer_create_args_t ta = {.callback = ap_stop_cb, .name = "apoff"};
    esp_timer_create(&ta, &s_ap_off_timer);
    esp_timer_create_args_t rc = {.callback = reconnect_cb, .name = "reconn"};
    esp_timer_create(&rc, &s_reconnect_timer);

#if CONFIG_ESP32MCP_QEMU
    eth_start();
    return;
#endif

    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, s_host);
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM); // we keep credentials ourselves
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);

    char *ssid = storage_get_str(KEY_WIFI_SSID);
    char *pass = storage_get_str(KEY_WIFI_PASS);
    esp_wifi_set_mode(WIFI_MODE_STA);
    if (ssid && ssid[0]) {
        snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
        wifi_config_t sta = {0};
        snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%s", ssid);
        snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%s", pass ? pass : "");
        esp_wifi_set_config(WIFI_IF_STA, &sta);
        s_state = NET_CONNECTING;
    } else {
        ap_start();
        s_state = NET_SETUP_AP;
    }
    free(ssid);
    free(pass);
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

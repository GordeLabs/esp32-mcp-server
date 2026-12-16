// ESP32-MCP: HTTP server.
//   POST /mcp            MCP Streamable HTTP endpoint (token in Authorization: Bearer ...)
//   POST /mcp/<token>    same, token in the path for clients that cannot send headers
//   GET  /               web UI (setup, parts, connect, settings)
//   /api/...             JSON API used by the web UI
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_mac.h"
#include "cJSON.h"
#include "web.h"
#include "auth.h"
#include "net.h"
#include "storage.h"
#include "config.h"
#include "device.h"
#include "mcp.h"
#include "hal.h"
#include "version.h"

static const char *TAG = "web";

extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[] asm("_binary_index_html_gz_end");
extern const uint8_t presets_json_gz_start[] asm("_binary_presets_json_gz_start");
extern const uint8_t presets_json_gz_end[] asm("_binary_presets_json_gz_end");

#define MAX_BODY (16 * 1024)

// ------------------------------------------------------------------ helpers

static char *read_body(httpd_req_t *req, size_t max)
{
    if (req->content_len > max) return NULL;
    char *buf = malloc(req->content_len + 1);
    if (!buf) return NULL;
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        got += (size_t)r;
    }
    buf[got] = 0;
    return buf;
}

static char *header(httpd_req_t *req, const char *name)
{
    size_t n = httpd_req_get_hdr_value_len(req, name);
    if (n == 0) return NULL;
    char *v = malloc(n + 1);
    if (v && httpd_req_get_hdr_value_str(req, name, v, n + 1) != ESP_OK) {
        free(v);
        v = NULL;
    }
    return v;
}

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_cjson(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *s = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    esp_err_t e = send_json(req, status, s ? s : "{}");
    free(s);
    return e;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", msg);
    return send_cjson(req, status, o);
}

static bool get_cookie(httpd_req_t *req, const char *name, char *out, size_t n)
{
    return httpd_req_get_cookie_val(req, name, out, &n) == ESP_OK;
}

static bool logged_in(httpd_req_t *req)
{
    char sid[SESSION_LEN + 4];
    if (!get_cookie(req, "emcp_s", sid, sizeof(sid))) return false;
    return auth_session_valid(sid);
}

// State-changing API calls must carry X-ESP32-MCP: 1. Browsers cannot add custom headers
// cross-origin without a CORS preflight, which this server never approves.
static bool csrf_ok(httpd_req_t *req)
{
    char v[4];
    return httpd_req_get_hdr_value_str(req, "X-ESP32-MCP", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
}

// Setup is open only until someone claims the board with a password.
static bool admin(httpd_req_t *req)
{
    return !auth_claimed() || logged_in(req);
}

static esp_err_t need_admin(httpd_req_t *req)
{
    return send_error(req, "401 Unauthorized", "log in first");
}

static void set_session_cookie(httpd_req_t *req, const char *sid)
{
    static char cookie[96];
    snprintf(cookie, sizeof(cookie), "emcp_s=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=604800", sid);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
}

// ------------------------------------------------------------------ MCP endpoint

// Origin must be absent (non-browser clients) or match the Host we were reached at.
static bool origin_ok(httpd_req_t *req)
{
    char *origin = header(req, "Origin");
    if (!origin) return true;
    char *host = header(req, "Host");
    bool ok = false;
    if (host) {
        const char *o = strstr(origin, "://");
        o = o ? o + 3 : origin;
        ok = strcasecmp(o, host) == 0;
    }
    free(origin);
    free(host);
    return ok;
}

static esp_err_t mcp_post(httpd_req_t *req)
{
    if (!origin_ok(req)) return send_json(req, "403 Forbidden",
        "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32600,\"message\":\"Origin not allowed\"}}");

    // token from the header, or from the path /mcp/<token>
    char tok[TOKEN_LEN + 8] = {0};
    char *authz = header(req, "Authorization");
    if (authz && strncasecmp(authz, "Bearer ", 7) == 0) snprintf(tok, sizeof(tok), "%s", authz + 7);
    free(authz);
    if (!tok[0] && strncmp(req->uri, "/mcp/", 5) == 0) {
        snprintf(tok, sizeof(tok), "%s", req->uri + 5);
        char *q = strchr(tok, '?');
        if (q) *q = 0;
    }
    token_kind_t kind = auth_attempt_allowed() ? auth_check_token(tok) : TOKEN_NONE;
    if (kind == TOKEN_NONE) {
        if (tok[0]) auth_note_failure();
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer realm=\"ESP32-MCP\"");
        return send_json(req, "401 Unauthorized",
            "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32001,\"message\":\"Missing or wrong token. Copy it from the board's web page, Connect tab.\"}}");
    }

    char *body = read_body(req, MAX_BODY);
    if (!body) return send_json(req, "413 Payload Too Large",
        "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32600,\"message\":\"Body too large or unreadable\"}}");

    mcp_http_t h = {
        .protocol_version = header(req, "MCP-Protocol-Version"),
        .method = header(req, "Mcp-Method"),
        .name = header(req, "Mcp-Name"),
    };
    mcp_caller_t caller = {
        .read_only = kind == TOKEN_READ_ONLY,
        .token_name = kind == TOKEN_READ_ONLY ? "read-only token" : "main token",
    };
    int status = 200;
    char *out = mcp_handle(body, req->content_len, &caller, &h, &status);
    free(body);
    free((void *)h.protocol_version);
    free((void *)h.method);
    free((void *)h.name);

    if (!out) {
        httpd_resp_set_status(req, "202 Accepted");
        return httpd_resp_send(req, NULL, 0);
    }
    const char *st = status == 400 ? "400 Bad Request" : status == 404 ? "404 Not Found" : "200 OK";
    esp_err_t e = send_json(req, st, out);
    free(out);
    return e;
}

static esp_err_t mcp_other(httpd_req_t *req)
{
    httpd_resp_set_status(req, "405 Method Not Allowed");
    httpd_resp_set_hdr(req, "Allow", "POST");
    return httpd_resp_send(req, NULL, 0);
}

// ------------------------------------------------------------------ UI

static bool captive_redirect(httpd_req_t *req)
{
    if (!net_ap_active()) return false;
    char *host = header(req, "Host");
    bool foreign = host && strcmp(host, "192.168.4.1") != 0 && !strstr(host, ".local") &&
                   strcmp(host, net_ip()) != 0;
    free(host);
    if (!foreign) return false;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return true;
}

static esp_err_t ui_get(httpd_req_t *req)
{
    if (captive_redirect(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
                       "default-src 'self'; style-src 'self' 'unsafe-inline'; script-src 'self' 'unsafe-inline'; frame-ancestors 'none'");
    return httpd_resp_send(req, (const char *)index_html_gz_start, index_html_gz_end - index_html_gz_start);
}

static esp_err_t presets_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)presets_json_gz_start, presets_json_gz_end - presets_json_gz_start);
}

static esp_err_t favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t err)
{
    if (captive_redirect(req)) return ESP_OK;
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    return ESP_FAIL;
}

// ------------------------------------------------------------------ API: public

static esp_err_t api_state(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "firmware", ESP32MCP_VERSION);
    cJSON_AddStringToObject(o, "chip", hal_chip_name());
    cJSON_AddStringToObject(o, "name", dev_config()->name);
    cJSON_AddBoolToObject(o, "claimed", auth_claimed());
    cJSON_AddBoolToObject(o, "logged_in", logged_in(req));
    cJSON *w = cJSON_AddObjectToObject(o, "wifi");
    net_state_t ns = net_state();
    cJSON_AddStringToObject(w, "state", ns == NET_ONLINE ? "online" : ns == NET_CONNECTING ? "connecting" : "setup");
    cJSON_AddStringToObject(w, "ssid", net_ssid());
    cJSON_AddStringToObject(w, "ip", net_ip());
    cJSON_AddBoolToObject(w, "setup_ap", net_ap_active());
    cJSON_AddBoolToObject(w, "failed", net_last_connect_failed());
    return send_cjson(req, "200 OK", o);
}

static esp_err_t api_claim(httpd_req_t *req)
{
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    if (auth_claimed()) return send_error(req, "409 Conflict", "this board already has a password");
    char *body = read_body(req, 1024);
    cJSON *in = body ? cJSON_Parse(body) : NULL;
    free(body);
    const cJSON *pw = cJSON_GetObjectItem(in, "password");
    if (!cJSON_IsString(pw) || strlen(pw->valuestring) < 8) {
        cJSON_Delete(in);
        return send_error(req, "400 Bad Request", "password must be at least 8 characters");
    }
    bool ok = auth_set_password(pw->valuestring);
    cJSON_Delete(in);
    if (!ok) return send_error(req, "500 Internal Server Error", "could not save the password");
    char sid[SESSION_LEN];
    auth_session_new(sid);
    set_session_cookie(req, sid);
    evlog_add("web", "board claimed");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t api_login(httpd_req_t *req)
{
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    if (!auth_attempt_allowed()) return send_error(req, "429 Too Many Requests", "too many attempts, wait a minute");
    char *body = read_body(req, 1024);
    cJSON *in = body ? cJSON_Parse(body) : NULL;
    free(body);
    const cJSON *pw = cJSON_GetObjectItem(in, "password");
    bool ok = cJSON_IsString(pw) && auth_check_password(pw->valuestring);
    cJSON_Delete(in);
    if (!ok) {
        auth_note_failure();
        return send_error(req, "401 Unauthorized", "wrong password");
    }
    char sid[SESSION_LEN];
    auth_session_new(sid);
    set_session_cookie(req, sid);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t api_logout(httpd_req_t *req)
{
    char sid[SESSION_LEN + 4];
    if (get_cookie(req, "emcp_s", sid, sizeof(sid))) auth_session_drop(sid);
    httpd_resp_set_hdr(req, "Set-Cookie", "emcp_s=; Path=/; Max-Age=0");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

// ------------------------------------------------------------------ API: admin

static esp_err_t api_config_get(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    char *s = config_to_json(dev_config());
    esp_err_t e = send_json(req, "200 OK", s ? s : "{}");
    free(s);
    return e;
}

static esp_err_t api_config_put(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    char *body = read_body(req, MAX_BODY);
    if (!body) return send_error(req, "413 Payload Too Large", "config too large");
    static device_config_t cfg; // large; keep off the stack
    char errs[1024];
    int n = config_parse(body, &cfg, errs, sizeof(errs));
    free(body);
    if (n > 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON *arr = cJSON_AddArrayToObject(o, "problems");
        char *line = strtok(errs, "\n");
        while (line) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(line));
            line = strtok(NULL, "\n");
        }
        return send_cjson(req, "422 Unprocessable Entity", o);
    }
    char *json = config_to_json(&cfg);
    bool saved = json && storage_set_str(KEY_CONFIG, json);
    free(json);
    if (!saved) return send_error(req, "500 Internal Server Error", "could not save config");
    bool renamed = strcmp(cfg.name, dev_config()->name) != 0;
    dev_apply(&cfg);
    if (renamed) net_set_hostname(cfg.name);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static cJSON *reading_obj(part_t *p)
{
    reading_t r;
    int64_t age = dev_read(p, &r);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", p->id);
    cJSON_AddStringToObject(o, "label", p->label);
    cJSON_AddStringToObject(o, "type", part_type_name(p->type));
    cJSON_AddStringToObject(o, "kind", part_kind(p));
    cJSON_AddBoolToObject(o, "ok", r.ok);
    if (!r.ok) cJSON_AddStringToObject(o, "error", r.error);
    cJSON *v = cJSON_AddArrayToObject(o, "values");
    for (int c = 0; c < r.count; c++) {
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "name", r.ch[c].name);
        cJSON_AddNumberToObject(x, "value", r.ch[c].value);
        cJSON_AddStringToObject(x, "unit", r.ch[c].unit ? r.ch[c].unit : "");
        cJSON_AddItemToArray(v, x);
    }
    if (part_is_output(p)) {
        cJSON_AddNumberToObject(o, "level", p->level);
        int left = control_auto_off_in(p);
        if (left >= 0) cJSON_AddNumberToObject(o, "auto_off_in_s", left);
    }
    cJSON_AddNumberToObject(o, "age_ms", (double)age);
    return o;
}

static esp_err_t api_readings(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    const device_config_t *cfg = dev_config();
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < cfg->count; i++) cJSON_AddItemToArray(arr, reading_obj((part_t *)&cfg->parts[i]));
    reading_t b;
    hal_board_stats(&b);
    cJSON *board = cJSON_CreateObject();
    for (int c = 0; c < b.count; c++) cJSON_AddNumberToObject(board, b.ch[c].name, b.ch[c].value);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddItemToObject(o, "parts", arr);
    cJSON_AddItemToObject(o, "board", board);
    return send_cjson(req, "200 OK", o);
}

static esp_err_t api_control(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    char *body = read_body(req, 1024);
    cJSON *in = body ? cJSON_Parse(body) : NULL;
    free(body);
    const cJSON *id = cJSON_GetObjectItem(in, "id");
    part_t *p = cJSON_IsString(id) ? dev_find(id->valuestring) : NULL;
    if (!p) {
        cJSON_Delete(in);
        return send_error(req, "404 Not Found", "no such part");
    }
    const cJSON *st = cJSON_GetObjectItem(in, "state");
    const cJSON *lv = cJSON_GetObjectItem(in, "level");
    const cJSON *ms = cJSON_GetObjectItem(in, "pulse_ms");
    char msg[200];
    who_t who = {.kind = WHO_WEB, .name = "web"};
    ctl_result_t rc;
    if (cJSON_IsNumber(ms)) rc = control_pulse(p, (int)ms->valuedouble, who, msg, sizeof(msg));
    else rc = control_set(p, cJSON_IsString(st) ? st->valuestring : NULL, cJSON_IsNumber(lv) ? lv->valuedouble : -1, 0, who, msg, sizeof(msg));
    cJSON_Delete(in);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", rc == CTL_OK);
    cJSON_AddStringToObject(o, "message", msg);
    return send_cjson(req, rc == CTL_OK ? "200 OK" : "409 Conflict", o);
}

static esp_err_t api_tokens(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "main", auth_token(TOKEN_MAIN));
    cJSON_AddStringToObject(o, "read_only", auth_token(TOKEN_READ_ONLY));
    cJSON_AddStringToObject(o, "host", dev_config()->name);
    cJSON_AddStringToObject(o, "ip", net_ip());
    return send_cjson(req, "200 OK", o);
}

static esp_err_t api_tokens_rotate(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    char q[48] = {0}, which[16] = {0};
    httpd_req_get_url_query_str(req, q, sizeof(q));
    httpd_query_key_value(q, "which", which, sizeof(which));
    token_kind_t k = strcmp(which, "read_only") == 0 ? TOKEN_READ_ONLY : TOKEN_MAIN;
    auth_rotate(k);
    evlog_add("web", "%s token replaced; old one no longer works", k == TOKEN_MAIN ? "main" : "read-only");
    return api_tokens(req);
}

static esp_err_t api_log(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    char *s = evlog_to_json();
    esp_err_t e = send_json(req, "200 OK", s ? s : "[]");
    free(s);
    return e;
}

static esp_err_t api_scan(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    char *s = net_scan_json();
    esp_err_t e = send_json(req, "200 OK", s ? s : "[]");
    free(s);
    return e;
}

static esp_err_t api_wifi(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    char *body = read_body(req, 512);
    cJSON *in = body ? cJSON_Parse(body) : NULL;
    free(body);
    const cJSON *ssid = cJSON_GetObjectItem(in, "ssid");
    const cJSON *pass = cJSON_GetObjectItem(in, "password");
    if (!cJSON_IsString(ssid) || !ssid->valuestring[0] || strlen(ssid->valuestring) > 32) {
        cJSON_Delete(in);
        return send_error(req, "400 Bad Request", "Wi-Fi name is required");
    }
    net_connect(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "");
    cJSON_Delete(in);
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static void reboot_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

static esp_err_t api_reboot(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    send_json(req, "200 OK", "{\"ok\":true}");
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t api_factory_reset(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    storage_factory_reset();
    send_json(req, "200 OK", "{\"ok\":true}");
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t api_ota(httpd_req_t *req)
{
    if (!admin(req)) return need_admin(req);
    if (!csrf_ok(req)) return send_error(req, "403 Forbidden", "missing X-ESP32-MCP header");
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return send_error(req, "500 Internal Server Error", "no OTA partition");
    if (req->content_len > part->size) return send_error(req, "413 Payload Too Large", "firmware too large");
    esp_ota_handle_t ota;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "could not start update");
    }
    char *buf = malloc(4096);
    size_t left = req->content_len;
    bool ok = buf != NULL;
    bool header_checked = false;
    while (ok && left > 0) {
        int r = httpd_req_recv(req, buf, left < 4096 ? left : 4096);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            ok = false;
            break;
        }
        if (!header_checked) {
            // reject images built for another chip before writing anything
            if (r < (int)(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)) ||
                ((esp_image_header_t *)buf)->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
                ok = false;
                break;
            }
            header_checked = true;
        }
        if (esp_ota_write(ota, buf, r) != ESP_OK) ok = false;
        left -= (size_t)r;
    }
    free(buf);
    if (!ok) {
        esp_ota_abort(ota);
        return send_error(req, "400 Bad Request", "upload failed or the file is not ESP32-MCP firmware for this chip");
    }
    if (esp_ota_end(ota) != ESP_OK || esp_ota_set_boot_partition(part) != ESP_OK) {
        return send_error(req, "400 Bad Request", "firmware image is invalid");
    }
    evlog_add("web", "firmware updated, restarting");
    send_json(req, "200 OK", "{\"ok\":true}");
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

// ------------------------------------------------------------------ server

static void reg(httpd_handle_t s, const char *uri, httpd_method_t m, esp_err_t (*fn)(httpd_req_t *))
{
    httpd_uri_t u = {.uri = uri, .method = m, .handler = fn};
    if (httpd_register_uri_handler(s, &u) != ESP_OK) ESP_LOGE(TAG, "could not register %s", uri);
}

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 32;
    cfg.stack_size = 10240;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 8;
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 10;
    httpd_handle_t s = NULL;
    if (httpd_start(&s, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start");
        return;
    }
    reg(s, "/mcp", HTTP_POST, mcp_post);
    reg(s, "/mcp/*", HTTP_POST, mcp_post);
    reg(s, "/mcp", HTTP_GET, mcp_other);
    reg(s, "/mcp", HTTP_DELETE, mcp_other);
    reg(s, "/mcp/*", HTTP_GET, mcp_other);
    reg(s, "/mcp/*", HTTP_DELETE, mcp_other);

    reg(s, "/api/state", HTTP_GET, api_state);
    reg(s, "/api/claim", HTTP_POST, api_claim);
    reg(s, "/api/login", HTTP_POST, api_login);
    reg(s, "/api/logout", HTTP_POST, api_logout);
    reg(s, "/api/config", HTTP_GET, api_config_get);
    reg(s, "/api/config", HTTP_PUT, api_config_put);
    reg(s, "/api/readings", HTTP_GET, api_readings);
    reg(s, "/api/control", HTTP_POST, api_control);
    reg(s, "/api/tokens", HTTP_GET, api_tokens);
    reg(s, "/api/tokens/rotate", HTTP_POST, api_tokens_rotate);
    reg(s, "/api/log", HTTP_GET, api_log);
    reg(s, "/api/wifi/scan", HTTP_GET, api_scan);
    reg(s, "/api/wifi", HTTP_POST, api_wifi);
    reg(s, "/api/reboot", HTTP_POST, api_reboot);
    reg(s, "/api/factory-reset", HTTP_POST, api_factory_reset);
    reg(s, "/api/ota", HTTP_POST, api_ota);
    reg(s, "/presets.json", HTTP_GET, presets_get);
    reg(s, "/", HTTP_GET, ui_get);
    reg(s, "/favicon.ico", HTTP_GET, favicon);
    httpd_register_err_handler(s, HTTPD_404_NOT_FOUND, not_found);
    ESP_LOGI(TAG, "HTTP server up: MCP at /mcp");
}

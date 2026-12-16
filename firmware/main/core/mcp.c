// ESP32-MCP: MCP server logic. Five tools generated from the live config:
// describe, read, set, pulse, history. Plus one resource per visible part.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "cJSON.h"
#include "mcp.h"
#include "device.h"
#include "hal.h"
#include "version.h"

#define ERR_PARSE -32700
#define ERR_INVALID_REQUEST -32600
#define ERR_METHOD_NOT_FOUND -32601
#define ERR_INVALID_PARAMS -32602

#define ERR_HEADER_MISMATCH -32020
#define ERR_UNSUPPORTED_VERSION -32022

#define MODERN_VERSION "2026-07-28"
static const char *const VERSIONS[] = {"2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
#define N_VERSIONS (sizeof(VERSIONS) / sizeof(VERSIONS[0]))

bool mcp_version_supported(const char *v)
{
    if (!v) return true;
    for (size_t i = 0; i < N_VERSIONS; i++) {
        if (strcmp(v, VERSIONS[i]) == 0) return true;
    }
    return false;
}

static double round2(double v)
{
    return round(v * 100.0) / 100.0;
}

// ------------------------------------------------------------------ helpers

static bool visible(const part_t *p)
{
    return p->access != ACCESS_HIDDEN;
}

static bool controllable(const part_t *p, const mcp_caller_t *c)
{
    return !c->read_only && part_is_output(p) && p->access == ACCESS_CONTROL;
}

static bool pulsable(const part_t *p, const mcp_caller_t *c)
{
    return controllable(p, c) && (p->type == PT_RELAY || p->type == PT_GPIO_OUT);
}

static const char *channels_hint(const part_t *p)
{
    switch (p->type) {
    case PT_DHT11: case PT_DHT22: case PT_SHT3X: case PT_AHT20: return "temperature C, humidity %";
    case PT_BME280: return "temperature C, humidity %, pressure hPa";
    case PT_BMP280: return "temperature C, pressure hPa";
    case PT_DS18B20: return "temperature C";
    case PT_DIGITAL_IN: return "state 0/1";
    case PT_COUNTER: return "count";
    case PT_ANALOG: return p->has_map ? (p->unit[0] ? p->unit : "value") : "voltage V";
    case PT_RELAY: case PT_GPIO_OUT: return "on/off";
    case PT_PWM: return "level 0-100%";
    case PT_SERVO: return "angle 0-180";
    default: return "";
    }
}

static cJSON *id_enum(const mcp_caller_t *c, bool (*want)(const part_t *, const mcp_caller_t *), bool add_board)
{
    cJSON *arr = cJSON_CreateArray();
    const device_config_t *cfg = dev_config();
    for (int i = 0; i < cfg->count; i++) {
        if (want(&cfg->parts[i], c)) cJSON_AddItemToArray(arr, cJSON_CreateString(cfg->parts[i].id));
    }
    if (add_board) cJSON_AddItemToArray(arr, cJSON_CreateString("board"));
    return arr;
}

static bool want_visible(const part_t *p, const mcp_caller_t *c)
{
    (void)c;
    return visible(p);
}

static bool want_history(const part_t *p, const mcp_caller_t *c)
{
    (void)c;
    return visible(p);
}

static void parts_list_text(char *buf, size_t n, const mcp_caller_t *c, bool (*want)(const part_t *, const mcp_caller_t *))
{
    const device_config_t *cfg = dev_config();
    size_t used = 0;
    buf[0] = 0;
    for (int i = 0; i < cfg->count && used + 8 < n; i++) {
        const part_t *p = &cfg->parts[i];
        if (!want(p, c)) continue;
        int w;
        if (part_is_output(p) && p->max_on_s > 0 && p->type != PT_SERVO) {
            w = snprintf(buf + used, n - used, "%s%s (%s, %s, auto-off after %d s)", used ? "; " : "", p->id, p->label,
                         channels_hint(p), p->max_on_s);
        } else {
            w = snprintf(buf + used, n - used, "%s%s (%s, %s)", used ? "; " : "", p->id, p->label, channels_hint(p));
        }
        if (w < 0) break;
        used += (size_t)w;
        if (used >= n) {
            buf[n - 1] = 0;
            break;
        }
    }
    if (!buf[0]) snprintf(buf, n, "none configured yet");
}

static cJSON *tool(const char *name, const char *title, const char *desc, cJSON *schema, bool read_only, bool destructive)
{
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "name", name);
    cJSON_AddStringToObject(t, "title", title);
    cJSON_AddStringToObject(t, "description", desc);
    cJSON_AddItemToObject(t, "inputSchema", schema);
    cJSON *ann = cJSON_AddObjectToObject(t, "annotations");
    cJSON_AddStringToObject(ann, "title", title);
    cJSON_AddBoolToObject(ann, "readOnlyHint", read_only);
    if (!read_only) cJSON_AddBoolToObject(ann, "destructiveHint", destructive);
    cJSON_AddBoolToObject(ann, "idempotentHint", read_only);
    cJSON_AddBoolToObject(ann, "openWorldHint", false);
    return t;
}

static cJSON *schema_object(void)
{
    cJSON *s = cJSON_CreateObject();
    cJSON_AddStringToObject(s, "type", "object");
    cJSON_AddObjectToObject(s, "properties");
    cJSON_AddBoolToObject(s, "additionalProperties", false);
    return s;
}

static cJSON *prop(cJSON *schema, const char *name, const char *type, const char *desc)
{
    cJSON *p = cJSON_AddObjectToObject(cJSON_GetObjectItem(schema, "properties"), name);
    cJSON_AddStringToObject(p, "type", type);
    cJSON_AddStringToObject(p, "description", desc);
    return p;
}

static void required(cJSON *schema, const char *a, const char *b)
{
    cJSON *r = cJSON_AddArrayToObject(schema, "required");
    if (a) cJSON_AddItemToArray(r, cJSON_CreateString(a));
    if (b) cJSON_AddItemToArray(r, cJSON_CreateString(b));
}

static int count_where(const mcp_caller_t *c, bool (*want)(const part_t *, const mcp_caller_t *))
{
    const device_config_t *cfg = dev_config();
    int n = 0;
    for (int i = 0; i < cfg->count; i++) n += want(&cfg->parts[i], c) ? 1 : 0;
    return n;
}

// ------------------------------------------------------------------ tools/list

static cJSON *tools_list(const mcp_caller_t *c)
{
    char parts_txt[900];
    char desc[1200];
    cJSON *tools = cJSON_CreateArray();

    cJSON_AddItemToArray(tools, tool("describe", "Describe this board",
        "List this ESP32 board's sensors, inputs and outputs with their ids, labels, units and safety limits, "
        "plus firmware, Wi-Fi signal and uptime. Call this first when you are unsure what the board can do.",
        schema_object(), true, false));

    parts_list_text(parts_txt, sizeof(parts_txt), c, want_visible);
    snprintf(desc, sizeof(desc),
             "Read current values from the board. Leave ids empty to read everything. "
             "Each value has its unit and how old it is (age_ms). Parts: %s; board (uptime, Wi-Fi signal, free memory).",
             parts_txt);
    cJSON *s = schema_object();
    cJSON *ids = prop(s, "ids", "array", "Part ids to read. Omit to read all parts.");
    cJSON *items = cJSON_AddObjectToObject(ids, "items");
    cJSON_AddStringToObject(items, "type", "string");
    cJSON_AddItemToObject(items, "enum", id_enum(c, want_visible, true));
    cJSON_AddItemToArray(tools, tool("read", "Read sensors and outputs", desc, s, true, false));

    if (count_where(c, controllable) > 0) {
        parts_list_text(parts_txt, sizeof(parts_txt), c, controllable);
        snprintf(desc, sizeof(desc),
                 "Switch or set an output. Relays: state on, off or toggle. PWM: state on with level 0-100. "
                 "Servo: level is the angle 0-180. for_s turns it off again after that many seconds. "
                 "Safety limits on the board may cap for_s or refuse the change; the reply says so. Outputs: %s.",
                 parts_txt);
        s = schema_object();
        cJSON *idp = prop(s, "id", "string", "Output to change.");
        cJSON_AddItemToObject(idp, "enum", id_enum(c, controllable, false));
        cJSON *st = prop(s, "state", "string", "on, off or toggle. Optional when level is given.");
        cJSON *en = cJSON_AddArrayToObject(st, "enum");
        cJSON_AddItemToArray(en, cJSON_CreateString("on"));
        cJSON_AddItemToArray(en, cJSON_CreateString("off"));
        cJSON_AddItemToArray(en, cJSON_CreateString("toggle"));
        cJSON *lv = prop(s, "level", "number", "PWM level 0-100, or servo angle 0-180.");
        cJSON_AddNumberToObject(lv, "minimum", 0);
        cJSON_AddNumberToObject(lv, "maximum", 180);
        cJSON *fs = prop(s, "for_s", "integer", "Turn off again after this many seconds.");
        cJSON_AddNumberToObject(fs, "minimum", 1);
        cJSON_AddNumberToObject(fs, "maximum", 86400);
        required(s, "id", NULL);
        cJSON_AddItemToArray(tools, tool("set", "Switch an output", desc, s, false, true));
    }

    if (count_where(c, pulsable) > 0) {
        s = schema_object();
        cJSON *idp = prop(s, "id", "string", "Relay or GPIO output to pulse.");
        cJSON_AddItemToObject(idp, "enum", id_enum(c, pulsable, false));
        cJSON *ms = prop(s, "ms", "integer", "How long to stay on, in milliseconds.");
        cJSON_AddNumberToObject(ms, "minimum", 10);
        cJSON_AddNumberToObject(ms, "maximum", 5000);
        required(s, "id", "ms");
        cJSON_AddItemToArray(tools, tool("pulse", "Pulse an output",
            "Turn a relay or GPIO output on for a short time (10-5000 ms), then off. Use for gate openers, "
            "doorbells, momentary buttons and resets. Returns after the pulse has ended.",
            s, false, true));
    }

    s = schema_object();
    cJSON *idp = prop(s, "id", "string", "Part to get history for.");
    cJSON_AddItemToObject(idp, "enum", id_enum(c, want_history, false));
    cJSON *mn = prop(s, "minutes", "integer", "How far back to look, 1-60 minutes. Default 60.");
    cJSON_AddNumberToObject(mn, "minimum", 1);
    cJSON_AddNumberToObject(mn, "maximum", 60);
    prop(s, "channel", "string", "Which value, e.g. temperature or humidity. Default: the first one.");
    required(s, "id", NULL);
    cJSON_AddItemToArray(tools, tool("history", "Recent history",
        "Min, max, mean and one sample per minute for the last hour of a sensor or output, kept in the board's memory "
        "since it last restarted.", s, true, false));

    cJSON *res = cJSON_CreateObject();
    cJSON_AddItemToObject(res, "tools", tools);
    return res;
}

// ------------------------------------------------------------------ tool calls

static cJSON *text_result(const char *text, bool is_error)
{
    cJSON *r = cJSON_CreateObject();
    cJSON *content = cJSON_AddArrayToObject(r, "content");
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "type", "text");
    cJSON_AddStringToObject(t, "text", text);
    cJSON_AddItemToArray(content, t);
    if (is_error) cJSON_AddBoolToObject(r, "isError", true);
    return r;
}

static cJSON *json_result(cJSON *data)
{
    char *txt = cJSON_PrintUnformatted(data);
    cJSON *r = text_result(txt ? txt : "{}", false);
    free(txt);
    cJSON_AddItemToObject(r, "structuredContent", data);
    return r;
}

static cJSON *errorf_result(const char *fmt, const char *a, const char *b)
{
    char msg[256];
    snprintf(msg, sizeof(msg), fmt, a ? a : "", b ? b : "");
    return text_result(msg, true);
}

static void valid_ids_text(char *buf, size_t n, const mcp_caller_t *c, bool (*want)(const part_t *, const mcp_caller_t *))
{
    const device_config_t *cfg = dev_config();
    size_t used = 0;
    buf[0] = 0;
    for (int i = 0; i < cfg->count; i++) {
        if (!want(&cfg->parts[i], c)) continue;
        int w = snprintf(buf + used, n - used, "%s%s", used ? ", " : "", cfg->parts[i].id);
        if (w < 0 || (size_t)w >= n - used) break;
        used += (size_t)w;
    }
    if (!buf[0]) snprintf(buf, n, "(none)");
}

static cJSON *reading_json(part_t *p)
{
    reading_t r;
    int64_t age = dev_read(p, &r);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", p->id);
    cJSON_AddStringToObject(o, "label", p->label);
    cJSON_AddStringToObject(o, "kind", part_kind(p));
    if (!r.ok) {
        cJSON_AddStringToObject(o, "error", r.error[0] ? r.error : "read failed");
        return o;
    }
    cJSON *vals = cJSON_AddObjectToObject(o, "values");
    cJSON *units = cJSON_AddObjectToObject(o, "units");
    for (int c = 0; c < r.count; c++) {
        if (p->type == PT_RELAY || p->type == PT_GPIO_OUT || (p->type == PT_DIGITAL_IN)) {
            cJSON_AddBoolToObject(vals, r.ch[c].name, r.ch[c].value != 0);
        } else {
            cJSON_AddNumberToObject(vals, r.ch[c].name, round2(r.ch[c].value));
        }
        if (r.ch[c].unit && r.ch[c].unit[0]) cJSON_AddStringToObject(units, r.ch[c].name, r.ch[c].unit);
    }
    if (part_is_output(p)) {
        int left = control_auto_off_in(p);
        if (left >= 0) cJSON_AddNumberToObject(o, "auto_off_in_s", left);
    }
    cJSON_AddNumberToObject(o, "age_ms", (double)(age < 0 ? 0 : age));
    return o;
}

static cJSON *board_json(void)
{
    reading_t r;
    hal_board_stats(&r);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", "board");
    cJSON_AddStringToObject(o, "label", "Board health");
    cJSON_AddStringToObject(o, "kind", "board");
    cJSON *vals = cJSON_AddObjectToObject(o, "values");
    cJSON *units = cJSON_AddObjectToObject(o, "units");
    for (int c = 0; c < r.count; c++) {
        cJSON_AddNumberToObject(vals, r.ch[c].name, round2(r.ch[c].value));
        if (r.ch[c].unit && r.ch[c].unit[0]) cJSON_AddStringToObject(units, r.ch[c].name, r.ch[c].unit);
    }
    cJSON_AddNumberToObject(o, "age_ms", 0);
    return o;
}

static cJSON *call_describe(const mcp_caller_t *c)
{
    const device_config_t *cfg = dev_config();
    cJSON *d = cJSON_CreateObject();
    cJSON *dev = cJSON_AddObjectToObject(d, "device");
    cJSON_AddStringToObject(dev, "name", cfg->name);
    cJSON_AddStringToObject(dev, "firmware", ESP32MCP_NAME " " ESP32MCP_VERSION);
    cJSON_AddStringToObject(dev, "chip", hal_chip_name());
    cJSON_AddBoolToObject(dev, "read_only_access", c->read_only);
    cJSON *parts = cJSON_AddArrayToObject(d, "parts");
    for (int i = 0; i < cfg->count; i++) {
        const part_t *p = &cfg->parts[i];
        if (!visible(p)) continue;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", p->id);
        cJSON_AddStringToObject(o, "label", p->label);
        cJSON_AddStringToObject(o, "type", part_type_name(p->type));
        cJSON_AddStringToObject(o, "kind", part_kind(p));
        cJSON_AddStringToObject(o, "values", channels_hint(p));
        cJSON_AddBoolToObject(o, "agent_can_control", controllable(p, c));
        if (part_is_output(p) && p->type != PT_SERVO) cJSON_AddNumberToObject(o, "max_on_s", p->max_on_s);
        if (p->interlock[0]) cJSON_AddStringToObject(o, "never_on_together_with", p->interlock);
        cJSON_AddItemToArray(parts, o);
    }
    cJSON_AddItemToObject(d, "board", board_json());
    if (cfg->count == 0) {
        cJSON_AddStringToObject(d, "note", "No parts are configured yet. The owner adds them on the board's web page.");
    }
    return json_result(d);
}

static cJSON *call_read(const cJSON *args, const mcp_caller_t *c)
{
    const device_config_t *cfg = dev_config();
    const cJSON *ids = cJSON_GetObjectItemCaseSensitive(args, "ids");
    cJSON *list = cJSON_CreateArray();
    if (!ids || !cJSON_IsArray(ids) || cJSON_GetArraySize(ids) == 0) {
        for (int i = 0; i < cfg->count; i++) {
            part_t *p = (part_t *)&cfg->parts[i];
            if (visible(p)) cJSON_AddItemToArray(list, reading_json(p));
        }
        cJSON_AddItemToArray(list, board_json());
    } else {
        const cJSON *it;
        cJSON_ArrayForEach(it, ids) {
            if (!cJSON_IsString(it)) continue;
            if (strcmp(it->valuestring, "board") == 0) {
                cJSON_AddItemToArray(list, board_json());
                continue;
            }
            part_t *p = dev_find(it->valuestring);
            if (!p || !visible(p)) {
                char valid[400];
                valid_ids_text(valid, sizeof(valid), c, want_visible);
                cJSON_Delete(list);
                return errorf_result("No part called \"%s\". Valid ids: %s, board.", it->valuestring, valid);
            }
            cJSON_AddItemToArray(list, reading_json(p));
        }
    }
    cJSON *d = cJSON_CreateObject();
    cJSON_AddItemToObject(d, "readings", list);
    return json_result(d);
}

static part_t *find_arg(const cJSON *args, const char *key, const mcp_caller_t *c,
                        bool (*want)(const part_t *, const mcp_caller_t *), cJSON **err)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(args, key);
    if (!cJSON_IsString(v)) {
        *err = errorf_result("\"%s\" is required.%s", key, "");
        return NULL;
    }
    part_t *p = dev_find(v->valuestring);
    if (!p || !want(p, c)) {
        char valid[400];
        valid_ids_text(valid, sizeof(valid), c, want);
        *err = errorf_result("\"%s\" is not available here. Valid ids: %s.", v->valuestring, valid);
        return NULL;
    }
    return p;
}

static cJSON *control_reply(part_t *p, ctl_result_t rc, const char *msg)
{
    if (rc != CTL_OK) return text_result(msg, true);
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "result", msg);
    cJSON_AddItemToObject(d, "now", reading_json(p));
    return json_result(d);
}

static who_t agent_who(const mcp_caller_t *c)
{
    who_t w = {.kind = WHO_AGENT, .name = c->token_name ? c->token_name : "agent"};
    return w;
}

static cJSON *call_set(const cJSON *args, const mcp_caller_t *c)
{
    cJSON *err = NULL;
    part_t *p = find_arg(args, "id", c, controllable, &err);
    if (!p) return err;
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(args, "state");
    const cJSON *lv = cJSON_GetObjectItemCaseSensitive(args, "level");
    const cJSON *fs = cJSON_GetObjectItemCaseSensitive(args, "for_s");
    if (st && !cJSON_IsString(st)) return text_result("state must be \"on\", \"off\" or \"toggle\".", true);
    if (lv && !cJSON_IsNumber(lv)) return text_result("level must be a number.", true);
    if (fs && !cJSON_IsNumber(fs)) return text_result("for_s must be a whole number of seconds.", true);
    char msg[200];
    ctl_result_t rc = control_set(p, st ? st->valuestring : NULL, lv ? lv->valuedouble : -1, fs ? (int)fs->valuedouble : 0,
                                  agent_who(c), msg, sizeof(msg));
    return control_reply(p, rc, msg);
}

static cJSON *call_pulse(const cJSON *args, const mcp_caller_t *c)
{
    cJSON *err = NULL;
    part_t *p = find_arg(args, "id", c, pulsable, &err);
    if (!p) return err;
    const cJSON *ms = cJSON_GetObjectItemCaseSensitive(args, "ms");
    if (!cJSON_IsNumber(ms)) return text_result("ms is required: how long to stay on, 10-5000.", true);
    char msg[200];
    ctl_result_t rc = control_pulse(p, (int)ms->valuedouble, agent_who(c), msg, sizeof(msg));
    return control_reply(p, rc, msg);
}

static cJSON *call_history(const cJSON *args, const mcp_caller_t *c)
{
    cJSON *err = NULL;
    part_t *p = find_arg(args, "id", c, want_history, &err);
    if (!p) return err;
    const cJSON *mn = cJSON_GetObjectItemCaseSensitive(args, "minutes");
    int minutes = cJSON_IsNumber(mn) ? (int)mn->valuedouble : 60;
    if (minutes < 1) minutes = 1;
    if (minutes > 60) minutes = 60;

    reading_t r;
    dev_read(p, &r);
    int ch = 0;
    const cJSON *chn = cJSON_GetObjectItemCaseSensitive(args, "channel");
    if (cJSON_IsString(chn) && r.ok) {
        ch = -1;
        for (int k = 0; k < r.count; k++) {
            if (strcmp(r.ch[k].name, chn->valuestring) == 0) ch = k;
        }
        if (ch < 0) {
            char names[96] = "";
            for (int k = 0; k < r.count; k++) {
                strncat(names, k ? ", " : "", sizeof(names) - strlen(names) - 1);
                strncat(names, r.ch[k].name, sizeof(names) - strlen(names) - 1);
            }
            return errorf_result("No channel \"%s\". This part has: %s.", chn->valuestring, names);
        }
    }

    double vals[HISTORY_SLOTS];
    int64_t ages[HISTORY_SLOTS];
    int n = dev_history(p, ch, minutes, vals, ages, HISTORY_SLOTS);
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "id", p->id);
    cJSON_AddStringToObject(d, "channel", r.ok && ch < r.count ? r.ch[ch].name : "value");
    if (r.ok && ch < r.count && r.ch[ch].unit && r.ch[ch].unit[0]) cJSON_AddStringToObject(d, "unit", r.ch[ch].unit);
    cJSON_AddNumberToObject(d, "minutes", minutes);
    if (n == 0) {
        cJSON_AddStringToObject(d, "note", "No history yet. The board keeps one sample per minute since it last restarted.");
        return json_result(d);
    }
    double mn_v = vals[0], mx_v = vals[0], sum = 0;
    cJSON *samples = cJSON_CreateArray();
    for (int k = 0; k < n; k++) {
        if (vals[k] < mn_v) mn_v = vals[k];
        if (vals[k] > mx_v) mx_v = vals[k];
        sum += vals[k];
        cJSON *s = cJSON_CreateObject();
        cJSON_AddNumberToObject(s, "ago_s", (double)(ages[k] / 1000));
        cJSON_AddNumberToObject(s, "value", round2(vals[k]));
        cJSON_AddItemToArray(samples, s);
    }
    cJSON_AddNumberToObject(d, "min", round2(mn_v));
    cJSON_AddNumberToObject(d, "max", round2(mx_v));
    cJSON_AddNumberToObject(d, "mean", round2(sum / n));
    cJSON_AddItemToObject(d, "samples", samples);
    return json_result(d);
}

// ------------------------------------------------------------------ resources

static cJSON *resources_list(void)
{
    const device_config_t *cfg = dev_config();
    cJSON *arr = cJSON_CreateArray();
    char uri[96];
    for (int i = 0; i < cfg->count; i++) {
        const part_t *p = &cfg->parts[i];
        if (!visible(p)) continue;
        cJSON *o = cJSON_CreateObject();
        snprintf(uri, sizeof(uri), "esp32-mcp://%s/%s", cfg->name, p->id);
        cJSON_AddStringToObject(o, "uri", uri);
        cJSON_AddStringToObject(o, "name", p->id);
        cJSON_AddStringToObject(o, "title", p->label);
        cJSON_AddStringToObject(o, "description", channels_hint(p));
        cJSON_AddStringToObject(o, "mimeType", "application/json");
        cJSON_AddItemToArray(arr, o);
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "resources", arr);
    return r;
}

static cJSON *resources_read(const cJSON *params, int *err_code, const char **err_msg)
{
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(params, "uri");
    const device_config_t *cfg = dev_config();
    char prefix[64];
    snprintf(prefix, sizeof(prefix), "esp32-mcp://%s/", cfg->name);
    part_t *p = NULL;
    if (cJSON_IsString(u) && strncmp(u->valuestring, prefix, strlen(prefix)) == 0) {
        p = dev_find(u->valuestring + strlen(prefix));
    }
    if (!p || !visible(p)) {
        *err_code = -32002;
        *err_msg = "Resource not found";
        return NULL;
    }
    cJSON *reading = reading_json(p);
    char *txt = cJSON_PrintUnformatted(reading);
    cJSON_Delete(reading);
    cJSON *r = cJSON_CreateObject();
    cJSON *contents = cJSON_AddArrayToObject(r, "contents");
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "uri", u->valuestring);
    cJSON_AddStringToObject(c, "mimeType", "application/json");
    cJSON_AddStringToObject(c, "text", txt ? txt : "{}");
    free(txt);
    cJSON_AddItemToArray(contents, c);
    return r;
}

// ------------------------------------------------------------------ dispatch

static const char *instructions_text(char *buf, size_t n)
{
    snprintf(buf, n,
             "This server is a physical ESP32 board named \"%s\" with real sensors and switches. "
             "Call describe to see what is connected. Outputs control real devices: switch them only when the user asks, "
             "and report the board's reply, including any safety refusal.", dev_config()->name);
    return buf;
}

static cJSON *capabilities(void)
{
    cJSON *caps = cJSON_CreateObject();
    cJSON *tools = cJSON_AddObjectToObject(caps, "tools");
    cJSON_AddBoolToObject(tools, "listChanged", false);
    cJSON *res = cJSON_AddObjectToObject(caps, "resources");
    cJSON_AddBoolToObject(res, "subscribe", false);
    cJSON_AddBoolToObject(res, "listChanged", false);
    return caps;
}

static cJSON *server_info(void)
{
    cJSON *info = cJSON_CreateObject();
    cJSON_AddStringToObject(info, "name", "esp32-mcp");
    char title[80];
    snprintf(title, sizeof(title), "ESP32-MCP: %s", dev_config()->name);
    cJSON_AddStringToObject(info, "title", title);
    cJSON_AddStringToObject(info, "version", ESP32MCP_VERSION);
    return info;
}

// Legacy era (2024-11-05 .. 2025-11-25): initialize handshake.
static cJSON *initialize(const cJSON *params)
{
    const cJSON *pv = cJSON_GetObjectItemCaseSensitive(params, "protocolVersion");
    const char *ver = MCP_LATEST_HANDSHAKE_VERSION;
    if (cJSON_IsString(pv) && mcp_version_supported(pv->valuestring) && strcmp(pv->valuestring, MODERN_VERSION) != 0) {
        ver = pv->valuestring;
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "protocolVersion", ver);
    cJSON_AddItemToObject(r, "capabilities", capabilities());
    cJSON_AddItemToObject(r, "serverInfo", server_info());
    char instr[320];
    cJSON_AddStringToObject(r, "instructions", instructions_text(instr, sizeof(instr)));
    return r;
}

// Modern era (2026-07-28): server/discover.
static cJSON *discover(void)
{
    cJSON *r = cJSON_CreateObject();
    cJSON *sv = cJSON_AddArrayToObject(r, "supportedVersions");
    for (size_t i = 0; i < N_VERSIONS; i++) cJSON_AddItemToArray(sv, cJSON_CreateString(VERSIONS[i]));
    cJSON_AddItemToObject(r, "capabilities", capabilities());
    cJSON *meta = cJSON_AddObjectToObject(r, "_meta");
    cJSON_AddItemToObject(meta, "io.modelcontextprotocol/serverInfo", server_info());
    char instr[320];
    cJSON_AddStringToObject(r, "instructions", instructions_text(instr, sizeof(instr)));
    return r;
}

static cJSON *rpc_error_data(const cJSON *id, int code, const char *msg, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "jsonrpc", "2.0");
    cJSON_AddItemToObject(o, "id", id ? cJSON_Duplicate(id, true) : cJSON_CreateNull());
    cJSON *e = cJSON_AddObjectToObject(o, "error");
    cJSON_AddNumberToObject(e, "code", code);
    cJSON_AddStringToObject(e, "message", msg);
    if (data) cJSON_AddItemToObject(e, "data", data);
    return o;
}

static cJSON *rpc_error(const cJSON *id, int code, const char *msg)
{
    return rpc_error_data(id, code, msg, NULL);
}

static cJSON *rpc_result(const cJSON *id, cJSON *result)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "jsonrpc", "2.0");
    cJSON_AddItemToObject(o, "id", cJSON_Duplicate(id, true));
    cJSON_AddItemToObject(o, "result", result);
    return o;
}

typedef struct {
    bool modern;     // request uses the 2026-07-28 per-request envelope
    int status;      // HTTP status for this reply
} reply_ctx_t;

// In the modern era every result says it is complete; cacheable ones also say how long.
static cJSON *modern_result(const reply_ctx_t *rc, cJSON *result, bool cacheable)
{
    if (rc->modern) {
        cJSON_AddStringToObject(result, "resultType", "complete");
        if (cacheable) {
            cJSON_AddNumberToObject(result, "ttlMs", 0);
            cJSON_AddStringToObject(result, "cacheScope", "private");
        }
    }
    return result;
}

static bool header_matches(const char *header, const char *body)
{
    if (!header) return false;
    // Base64 sentinel values (=?base64?...?=) only appear for non-ASCII names; ours never are.
    return body && strcmp(header, body) == 0;
}

// Returns a response object, or NULL for notifications / client responses.
static cJSON *handle_one(const cJSON *msg, const mcp_caller_t *c, const mcp_http_t *http, reply_ctx_t *rc)
{
    rc->status = 200;
    if (!cJSON_IsObject(msg)) return rpc_error(NULL, ERR_INVALID_REQUEST, "Invalid Request");
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(msg, "method");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(msg, "id");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(msg, "params");

    if (!method) {
        // a response from the client (we never send requests): accept and ignore
        if (cJSON_GetObjectItem(msg, "result") || cJSON_GetObjectItem(msg, "error")) return NULL;
        return rpc_error(id, ERR_INVALID_REQUEST, "Invalid Request");
    }
    if (!cJSON_IsString(method)) return rpc_error(id, ERR_INVALID_REQUEST, "Invalid Request");
    if (id && !cJSON_IsString(id) && !cJSON_IsNumber(id)) {
        rc->status = 400;
        return rpc_error(NULL, ERR_INVALID_REQUEST, "id must be a string or number");
    }
    if (!id) return NULL; // notification: nothing to answer

    const char *m = method->valuestring;

    // Which era is this request from? 2026-07-28 requests carry their version in params._meta.
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(params, "_meta");
    const cJSON *mv = cJSON_GetObjectItemCaseSensitive(meta, "io.modelcontextprotocol/protocolVersion");
    const char *hv = http ? http->protocol_version : NULL;
    if (cJSON_IsString(mv) || (hv && (strcmp(hv, MODERN_VERSION) == 0 || !mcp_version_supported(hv))) ||
        strcmp(m, "server/discover") == 0) {
        rc->modern = true;
        const char *ver = cJSON_IsString(mv) ? mv->valuestring : hv;
        if (!ver || !mcp_version_supported(ver) || (strcmp(ver, MODERN_VERSION) != 0 && cJSON_IsString(mv))) {
            if (ver && strcmp(ver, MODERN_VERSION) != 0 && mcp_version_supported(ver) && strcmp(m, "server/discover") != 0) {
                // an older version inside a modern envelope: treat as legacy
                rc->modern = false;
            } else if (ver && strcmp(ver, MODERN_VERSION) != 0) {
                rc->status = 400;
                cJSON *data = cJSON_CreateObject();
                cJSON *sup = cJSON_AddArrayToObject(data, "supported");
                for (size_t i = 0; i < N_VERSIONS; i++) cJSON_AddItemToArray(sup, cJSON_CreateString(VERSIONS[i]));
                cJSON_AddStringToObject(data, "requested", ver);
                return rpc_error_data(id, ERR_UNSUPPORTED_VERSION, "Unsupported protocol version", data);
            }
        }
        if (rc->modern && http) {
            const char *problem = NULL;
            if (!hv) problem = "MCP-Protocol-Version header is missing";
            else if (cJSON_IsString(mv) && strcmp(hv, mv->valuestring) != 0) problem = "MCP-Protocol-Version header does not match _meta";
            else if (!header_matches(http->method, m)) problem = "Mcp-Method header is missing or does not match the body";
            else if (strcmp(m, "tools/call") == 0 || strcmp(m, "resources/read") == 0) {
                const cJSON *nm = cJSON_GetObjectItemCaseSensitive(params, strcmp(m, "tools/call") == 0 ? "name" : "uri");
                if (!cJSON_IsString(nm) || !header_matches(http->name, nm->valuestring)) {
                    problem = "Mcp-Name header is missing or does not match the body";
                }
            }
            if (problem) {
                rc->status = 400;
                return rpc_error(id, ERR_HEADER_MISMATCH, problem);
            }
        }
    }

    if (strcmp(m, "server/discover") == 0) return rpc_result(id, modern_result(rc, discover(), true));
    if (strcmp(m, "initialize") == 0 && !rc->modern) return rpc_result(id, initialize(params));
    if (strcmp(m, "ping") == 0) return rpc_result(id, modern_result(rc, cJSON_CreateObject(), false));
    if (strcmp(m, "tools/list") == 0) return rpc_result(id, modern_result(rc, tools_list(c), true));
    if (strcmp(m, "resources/list") == 0) return rpc_result(id, modern_result(rc, resources_list(), true));
    if (strcmp(m, "resources/templates/list") == 0) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddArrayToObject(r, "resourceTemplates");
        return rpc_result(id, modern_result(rc, r, true));
    }
    if (strcmp(m, "resources/read") == 0) {
        int code = 0;
        const char *emsg = NULL;
        cJSON *r = resources_read(params, &code, &emsg);
        if (!r && rc->modern) rc->status = 404;
        return r ? rpc_result(id, modern_result(rc, r, true)) : rpc_error(id, code, emsg);
    }
    if (strcmp(m, "tools/call") == 0) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
        const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
        if (!cJSON_IsString(name)) return rpc_error(id, ERR_INVALID_PARAMS, "params.name is required");
        if (args && !cJSON_IsObject(args)) return rpc_error(id, ERR_INVALID_PARAMS, "params.arguments must be an object");
        const char *n = name->valuestring;
        cJSON *r = NULL;
        if (strcmp(n, "describe") == 0) r = call_describe(c);
        else if (strcmp(n, "read") == 0) r = call_read(args, c);
        else if (strcmp(n, "history") == 0) r = call_history(args, c);
        else if (strcmp(n, "set") == 0 && count_where(c, controllable) > 0) r = call_set(args, c);
        else if (strcmp(n, "pulse") == 0 && count_where(c, pulsable) > 0) r = call_pulse(args, c);
        else if ((strcmp(n, "set") == 0 || strcmp(n, "pulse") == 0) && c->read_only) {
            r = text_result("This connection uses a read-only token, so it cannot switch outputs.", true);
        } else {
            return rpc_error(id, ERR_INVALID_PARAMS, "Unknown tool");
        }
        return rpc_result(id, modern_result(rc, r, false));
    }
    if (rc->modern) rc->status = 404;
    return rpc_error(id, ERR_METHOD_NOT_FOUND, "Method not found");
}

char *mcp_handle(const char *body, size_t len, const mcp_caller_t *caller, const mcp_http_t *http, int *http_status)
{
    cJSON *in = cJSON_ParseWithLength(body, len);
    cJSON *out = NULL;
    if (!in) {
        out = rpc_error(NULL, ERR_PARSE, "Parse error");
        *http_status = 400;
    } else if (cJSON_IsArray(in)) {
        // JSON-RPC batch (2025-03-26 clients). Answer the requests in it.
        if (cJSON_GetArraySize(in) == 0) {
            out = rpc_error(NULL, ERR_INVALID_REQUEST, "Empty batch");
            *http_status = 400;
        } else {
            out = cJSON_CreateArray();
            const cJSON *it;
            cJSON_ArrayForEach(it, in) {
                reply_ctx_t rc = {0};
                cJSON *r = handle_one(it, caller, NULL, &rc);
                if (r) cJSON_AddItemToArray(out, r);
            }
            if (cJSON_GetArraySize(out) == 0) {
                cJSON_Delete(out);
                out = NULL;
            }
            *http_status = out ? 200 : 202;
        }
    } else {
        reply_ctx_t rc = {0};
        out = handle_one(in, caller, http, &rc);
        *http_status = out ? rc.status : 202;
    }
    cJSON_Delete(in);
    if (!out) return NULL;
    char *s = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    return s;
}

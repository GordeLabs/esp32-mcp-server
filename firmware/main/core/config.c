// ESP32-MCP: config document parsing and validation.
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include "cJSON.h"
#include "config.h"
#include "hal.h"

#define DEFAULT_MAX_ON_S 600

typedef struct {
    char *buf;
    size_t len;
    int count;
} errs_t;

static void problem(errs_t *e, const char *fmt, ...)
{
    e->count++;
    if (!e->buf || e->len == 0) return;
    size_t used = strlen(e->buf);
    if (used + 2 >= e->len) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->buf + used, e->len - used - 1, fmt, ap);
    va_end(ap);
    used = strlen(e->buf);
    if (used + 1 < e->len) {
        e->buf[used] = '\n';
        e->buf[used + 1] = 0;
    }
}

static bool valid_id(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= ID_LEN) return false;
    if (!islower((unsigned char)s[0])) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!(islower((unsigned char)c) || isdigit((unsigned char)c) || c == '_')) return false;
    }
    return true;
}

static bool valid_hostname(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= NAME_LEN) return false;
    if (s[0] == '-' || s[n - 1] == '-') return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!(islower((unsigned char)c) || isdigit((unsigned char)c) || c == '-')) return false;
    }
    return true;
}

static int get_int(const cJSON *o, const char *key, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? (int)v->valuedouble : def;
}

static bool get_bool(const cJSON *o, const char *key, bool def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
}

static const char *get_str(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static const char *default_unit(part_type_t t)
{
    switch (t) {
    case PT_SERVO: return "deg";
    case PT_PWM: return "%";
    default: return "";
    }
}

static void check_pin(errs_t *e, const part_t *p, const char *what, int pin, bool output)
{
    if (pin < 0) {
        problem(e, "%s: \"%s\" is required", p->id, what);
        return;
    }
    const char *why = hal_pin_problem(pin, output);
    if (why) problem(e, "%s: GPIO %d %s", p->id, pin, why);
}

void config_default(device_config_t *cfg, const char *default_name)
{
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->name, sizeof(cfg->name), "%s", default_name);
}

int config_parse(const char *json, device_config_t *out, char *errbuf, size_t errlen)
{
    errs_t e = {.buf = errbuf, .len = errlen, .count = 0};
    if (errbuf && errlen) errbuf[0] = 0;

    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        problem(&e, "config is not a JSON object");
        cJSON_Delete(root);
        return e.count;
    }

    device_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    const char *name = get_str(root, "name");
    if (!name) {
        problem(&e, "\"name\" is required (lowercase letters, digits and dashes)");
    } else if (!valid_hostname(name)) {
        problem(&e, "name \"%s\": use 1-32 lowercase letters, digits and dashes", name);
    } else {
        snprintf(cfg.name, sizeof(cfg.name), "%s", name);
    }

    const cJSON *parts = cJSON_GetObjectItemCaseSensitive(root, "parts");
    if (parts && !cJSON_IsArray(parts)) {
        problem(&e, "\"parts\" must be a list");
        parts = NULL;
    }
    int n = parts ? cJSON_GetArraySize(parts) : 0;
    if (n > MAX_PARTS) {
        problem(&e, "too many parts: %d (max %d)", n, MAX_PARTS);
        n = MAX_PARTS;
    }

    for (int i = 0; i < n; i++) {
        const cJSON *o = cJSON_GetArrayItem(parts, i);
        part_t *p = &cfg.parts[cfg.count];
        memset(p, 0, sizeof(*p));
        p->pin = p->sda = p->scl = -1;

        if (!cJSON_IsObject(o)) {
            problem(&e, "part %d is not an object", i + 1);
            continue;
        }
        const char *id = get_str(o, "id");
        if (!id || !valid_id(id)) {
            problem(&e, "part %d: \"id\" must be 1-23 chars of a-z, 0-9, _ and start with a letter", i + 1);
            continue;
        }
        snprintf(p->id, sizeof(p->id), "%s", id);
        for (int j = 0; j < cfg.count; j++) {
            if (strcmp(cfg.parts[j].id, id) == 0) problem(&e, "%s: id is used twice", id);
        }

        const char *type = get_str(o, "type");
        if (!type || !part_type_from_name(type, &p->type)) {
            problem(&e, "%s: unknown type \"%s\"", id, type ? type : "");
            continue;
        }

        const char *label = get_str(o, "label");
        snprintf(p->label, sizeof(p->label), "%s", label ? label : id);
        const char *unit = get_str(o, "unit");
        snprintf(p->unit, sizeof(p->unit), "%s", unit ? unit : default_unit(p->type));

        const char *agent = get_str(o, "agent");
        if (!agent || strcmp(agent, "control") == 0) {
            p->access = part_is_output(p) ? ACCESS_CONTROL : ACCESS_READ;
        } else if (strcmp(agent, "read") == 0) {
            p->access = ACCESS_READ;
        } else if (strcmp(agent, "hidden") == 0) {
            p->access = ACCESS_HIDDEN;
        } else {
            problem(&e, "%s: agent must be \"control\", \"read\" or \"hidden\"", id);
        }

        p->active_low = get_bool(o, "active_low", false);
        p->pullup = get_bool(o, "pullup", p->type == PT_DIGITAL_IN || p->type == PT_COUNTER);

        if (part_is_i2c(p)) {
            const cJSON *bus = cJSON_GetObjectItemCaseSensitive(o, "i2c");
            p->sda = get_int(bus, "sda", -1);
            p->scl = get_int(bus, "scl", -1);
            int addr = get_int(bus, "addr", 0);
            if (addr < 0 || addr > 0x7f) problem(&e, "%s: i2c addr must be 0..127", id);
            p->addr = (uint8_t)addr;
            check_pin(&e, p, "i2c.sda", p->sda, true);
            check_pin(&e, p, "i2c.scl", p->scl, true);
            if (p->sda >= 0 && p->sda == p->scl) problem(&e, "%s: sda and scl must differ", id);
        } else {
            p->pin = get_int(o, "pin", -1);
            check_pin(&e, p, "pin", p->pin, part_is_output(p));
            if (p->type == PT_ANALOG && p->pin >= 0 && !hal_pin_problem(p->pin, false)) {
                const char *why = hal_adc_problem(p->pin);
                if (why) problem(&e, "%s: GPIO %d %s", id, p->pin, why);
            }
        }

        if (part_is_output(p)) {
            int def = (p->type == PT_RELAY || p->type == PT_GPIO_OUT) ? DEFAULT_MAX_ON_S : 0;
            p->max_on_s = get_int(o, "max_on_s", def);
            if (p->max_on_s < 0 || p->max_on_s > 86400) problem(&e, "%s: max_on_s must be 0..86400", id);

            const cJSON *boot = cJSON_GetObjectItemCaseSensitive(o, "boot");
            if (!boot || (cJSON_IsString(boot) && strcmp(boot->valuestring, "off") == 0)) {
                p->boot_level = 0;
            } else if (cJSON_IsString(boot) && strcmp(boot->valuestring, "on") == 0) {
                p->boot_level = 100;
            } else if (cJSON_IsNumber(boot)) {
                p->boot_level = (int)boot->valuedouble;
            } else {
                problem(&e, "%s: boot must be \"off\", \"on\" or a number", id);
            }
            if (p->type == PT_SERVO) {
                if (!boot) p->boot_level = 90;
                if (p->boot_level < 0 || p->boot_level > 180) problem(&e, "%s: boot angle must be 0..180", id);
            } else if (p->boot_level < 0 || p->boot_level > 100) {
                problem(&e, "%s: boot level must be 0..100", id);
            }
            p->freq_hz = get_int(o, "freq", p->type == PT_SERVO ? 50 : 1000);
            if (p->freq_hz < 1 || p->freq_hz > 40000) problem(&e, "%s: freq must be 1..40000 Hz", id);
            const char *il = get_str(o, "interlock");
            if (il) snprintf(p->interlock, sizeof(p->interlock), "%s", il);
        }

        const cJSON *map = cJSON_GetObjectItemCaseSensitive(o, "map");
        if (map) {
            if (p->type != PT_ANALOG) {
                problem(&e, "%s: map only applies to analog parts", id);
            } else if (!cJSON_IsArray(map) || cJSON_GetArraySize(map) != 4) {
                problem(&e, "%s: map must be [raw_low, raw_high, out_low, out_high]", id);
            } else {
                bool ok = true;
                for (int k = 0; k < 4; k++) {
                    const cJSON *v = cJSON_GetArrayItem(map, k);
                    if (!cJSON_IsNumber(v)) ok = false;
                    else p->map[k] = (float)v->valuedouble;
                }
                if (!ok || p->map[0] == p->map[1]) problem(&e, "%s: map values must be numbers and raw_low != raw_high", id);
                else p->has_map = true;
            }
        }
        cfg.count++;
    }

    // Cross-part checks: pin reuse and interlock targets.
    for (int i = 0; i < cfg.count; i++) {
        part_t *a = &cfg.parts[i];
        if (a->interlock[0]) {
            bool found = false;
            for (int j = 0; j < cfg.count; j++) {
                if (j != i && strcmp(cfg.parts[j].id, a->interlock) == 0) {
                    found = part_is_output(&cfg.parts[j]);
                }
            }
            if (!found) problem(&e, "%s: interlock \"%s\" is not an output on this board", a->id, a->interlock);
        }
        for (int j = i + 1; j < cfg.count; j++) {
            part_t *b = &cfg.parts[j];
            bool same_bus = part_is_i2c(a) && part_is_i2c(b) && a->sda == b->sda && a->scl == b->scl;
            if (same_bus) continue;
            int pa[3] = {a->pin, a->sda, a->scl}, pb[3] = {b->pin, b->sda, b->scl};
            bool clash = false;
            for (int x = 0; x < 3 && !clash; x++) {
                for (int y = 0; y < 3 && !clash; y++) {
                    if (pa[x] >= 0 && pa[x] == pb[y]) {
                        problem(&e, "%s and %s both use GPIO %d", a->id, b->id, pa[x]);
                        clash = true;
                    }
                }
            }
        }
    }

    cJSON_Delete(root);
    if (e.count == 0) *out = cfg;
    return e.count;
}

static const char *boot_str(const part_t *p, char *buf, size_t n)
{
    if (p->type == PT_RELAY || p->type == PT_GPIO_OUT) return p->boot_level ? "on" : "off";
    snprintf(buf, n, "%d", p->boot_level);
    return buf;
}

char *config_to_json(const device_config_t *cfg)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", cfg->name);
    cJSON *arr = cJSON_AddArrayToObject(root, "parts");
    for (int i = 0; i < cfg->count; i++) {
        const part_t *p = &cfg->parts[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", p->id);
        cJSON_AddStringToObject(o, "type", part_type_name(p->type));
        cJSON_AddStringToObject(o, "label", p->label);
        if (part_is_i2c(p)) {
            cJSON *bus = cJSON_AddObjectToObject(o, "i2c");
            cJSON_AddNumberToObject(bus, "sda", p->sda);
            cJSON_AddNumberToObject(bus, "scl", p->scl);
            if (p->addr) cJSON_AddNumberToObject(bus, "addr", p->addr);
        } else {
            cJSON_AddNumberToObject(o, "pin", p->pin);
        }
        if (p->unit[0]) cJSON_AddStringToObject(o, "unit", p->unit);
        if (p->active_low) cJSON_AddBoolToObject(o, "active_low", true);
        if (p->type == PT_DIGITAL_IN || p->type == PT_COUNTER) cJSON_AddBoolToObject(o, "pullup", p->pullup);
        if (part_is_output(p)) {
            char b[12];
            const char *bs = boot_str(p, b, sizeof(b));
            if (bs == b) cJSON_AddNumberToObject(o, "boot", p->boot_level);
            else cJSON_AddStringToObject(o, "boot", bs);
            cJSON_AddNumberToObject(o, "max_on_s", p->max_on_s);
            if (p->type == PT_PWM || p->type == PT_SERVO) cJSON_AddNumberToObject(o, "freq", p->freq_hz);
            if (p->interlock[0]) cJSON_AddStringToObject(o, "interlock", p->interlock);
        }
        if (p->has_map) {
            cJSON *m = cJSON_AddArrayToObject(o, "map");
            for (int k = 0; k < 4; k++) cJSON_AddItemToArray(m, cJSON_CreateNumber(p->map[k]));
        }
        const char *acc = p->access == ACCESS_HIDDEN ? "hidden" : p->access == ACCESS_READ ? "read" : "control";
        cJSON_AddStringToObject(o, "agent", acc);
        cJSON_AddItemToArray(arr, o);
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

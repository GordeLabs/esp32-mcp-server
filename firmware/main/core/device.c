// ESP32-MCP: live device state, sampling, history and the output safety rules.
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include "cJSON.h"
#include "device.h"
#include "hal.h"

#define RATE_LIMIT_PER_MIN 10
#define SLOW_READ_MAX_AGE_MS 5000

static device_config_t s_cfg;

static reading_t s_cache[MAX_PARTS];
static int64_t s_cache_at[MAX_PARTS];

static struct {
    float v[MAX_CHANNELS][HISTORY_SLOTS];
    int64_t t[HISTORY_SLOTS];
    int head, count;
} s_hist[MAX_PARTS];
static int64_t s_last_hist_ms;

// ---------------------------------------------------------------- lifecycle

static bool is_slow_sensor(const part_t *p)
{
    switch (p->type) {
    case PT_DHT11: case PT_DHT22: case PT_DS18B20:
    case PT_BME280: case PT_BMP280: case PT_SHT3X: case PT_AHT20:
        return true;
    default:
        return false;
    }
}

static void start_parts(void)
{
    memset(s_cache, 0, sizeof(s_cache));
    memset(s_cache_at, 0, sizeof(s_cache_at));
    memset(s_hist, 0, sizeof(s_hist));
    s_last_hist_ms = hal_now_ms();
    hal_parts_begin(s_cfg.parts, s_cfg.count);
    for (int i = 0; i < s_cfg.count; i++) {
        part_t *p = &s_cfg.parts[i];
        if (!part_is_output(p)) continue;
        p->level = (float)p->boot_level;
        p->off_at_ms = 0;
        p->rl_count = 0;
        p->rl_window_ms = 0;
        hal_output_write(p, p->level);
        if (p->level > 0 && p->type != PT_SERVO && p->max_on_s > 0) {
            p->off_at_ms = hal_now_ms() + (int64_t)p->max_on_s * 1000;
            hal_timer_arm(i, p->max_on_s * 1000);
        }
    }
}

static void stop_parts(void)
{
    for (int i = 0; i < s_cfg.count; i++) {
        part_t *p = &s_cfg.parts[i];
        if (part_is_output(p)) {
            hal_timer_cancel(i);
            hal_output_write(p, p->type == PT_SERVO ? p->level : 0);
        }
    }
    hal_parts_end(s_cfg.parts, s_cfg.count);
}

void dev_init(const device_config_t *cfg)
{
    hal_io_lock();
    hal_lock();
    s_cfg = *cfg;
    start_parts();
    hal_unlock();
    hal_io_unlock();
}

int dev_apply(const device_config_t *cfg)
{
    hal_io_lock();
    hal_lock();
    stop_parts();
    s_cfg = *cfg;
    start_parts();
    hal_unlock();
    hal_io_unlock();
    evlog_add("web", "config saved: %d parts", cfg->count);
    return 0;
}

const device_config_t *dev_config(void)
{
    return &s_cfg;
}

part_t *dev_find(const char *id)
{
    if (!id) return NULL;
    for (int i = 0; i < s_cfg.count; i++) {
        if (strcmp(s_cfg.parts[i].id, id) == 0) return &s_cfg.parts[i];
    }
    return NULL;
}

static int index_of(const part_t *p)
{
    return (int)(p - s_cfg.parts);
}

// ---------------------------------------------------------------- readings

static void output_reading(const part_t *p, reading_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ok = true;
    if (p->type == PT_RELAY || p->type == PT_GPIO_OUT) {
        out->ch[0].name = "on";
        out->ch[0].value = p->level > 0 ? 1 : 0;
        out->ch[0].unit = "";
    } else if (p->type == PT_PWM) {
        out->ch[0].name = "level";
        out->ch[0].value = p->level;
        out->ch[0].unit = "%";
    } else {
        out->ch[0].name = "angle";
        out->ch[0].value = p->level;
        out->ch[0].unit = "deg";
    }
    out->count = 1;
}

int64_t dev_read(part_t *p, reading_t *out)
{
    hal_lock();
    int i = index_of(p);
    int64_t age = 0;
    if (part_is_output(p)) {
        output_reading(p, out);
    } else if (is_slow_sensor(p)) {
        if (s_cache_at[i] == 0) {
            memset(out, 0, sizeof(*out));
            snprintf(out->error, sizeof(out->error), "no reading yet, sensor is warming up");
            age = -1;
        } else {
            *out = s_cache[i];
            age = hal_now_ms() - s_cache_at[i];
            if (age > SLOW_READ_MAX_AGE_MS * 4 && out->ok) {
                out->ok = false;
                snprintf(out->error, sizeof(out->error), "sensor stopped answering");
            }
        }
    } else {
        hal_unlock();
        hal_io_lock();
        hal_part_read(p, out);
        hal_io_unlock();
        return 0;
    }
    hal_unlock();
    return age;
}

static void history_push(int i, const reading_t *r, int64_t now)
{
    int slot = s_hist[i].head;
    for (int c = 0; c < MAX_CHANNELS; c++) {
        s_hist[i].v[c][slot] = (r->ok && c < r->count) ? (float)r->ch[c].value : NAN;
    }
    s_hist[i].t[slot] = now;
    s_hist[i].head = (slot + 1) % HISTORY_SLOTS;
    if (s_hist[i].count < HISTORY_SLOTS) s_hist[i].count++;
}

void dev_sample(void)
{
    int64_t now = hal_now_ms();
    bool hist = now - s_last_hist_ms >= HISTORY_PERIOD_MS;
    if (hist) s_last_hist_ms = now;

    // The I/O lock keeps the config stable while we talk to sensors; the state lock is
    // only taken briefly, so agents switching outputs are never stuck behind a slow sensor.
    hal_io_lock();
    for (int i = 0; i < s_cfg.count; i++) {
        part_t *p = &s_cfg.parts[i];
        reading_t r;
        if (is_slow_sensor(p)) {
            hal_part_read(p, &r);
            hal_lock();
            if (r.ok || s_cache_at[i] == 0 || !s_cache[i].ok) {
                s_cache[i] = r;
                s_cache_at[i] = now;
            }
            // otherwise keep the last good value; dev_read marks it stale after a while
            r = s_cache[i];
            hal_unlock();
        } else if (part_is_output(p)) {
            hal_lock();
            output_reading(p, &r);
            hal_unlock();
        } else {
            hal_part_read(p, &r);
        }
        if (hist) {
            hal_lock();
            history_push(i, &r, now);
            hal_unlock();
        }
    }
    hal_io_unlock();
}

int dev_history(const part_t *p, int ch, int minutes, double *vals, int64_t *ages_ms, int max)
{
    hal_lock();
    int i = index_of(p);
    int64_t now = hal_now_ms();
    int n = 0;
    int count = s_hist[i].count;
    int start = (s_hist[i].head - count + HISTORY_SLOTS) % HISTORY_SLOTS;
    for (int k = 0; k < count && n < max; k++) {
        int slot = (start + k) % HISTORY_SLOTS;
        int64_t age = now - s_hist[i].t[slot];
        if (age > (int64_t)minutes * 60000) continue;
        float v = s_hist[i].v[ch][slot];
        if (isnan(v)) continue;
        vals[n] = v;
        ages_ms[n] = age;
        n++;
    }
    hal_unlock();
    return n;
}

// ---------------------------------------------------------------- outputs

static const char *who_name(who_t who)
{
    return who.name ? who.name : (who.kind == WHO_AGENT ? "agent" : who.kind == WHO_WEB ? "web" : "system");
}

static part_t *interlock_partner_on(part_t *p)
{
    for (int i = 0; i < s_cfg.count; i++) {
        part_t *o = &s_cfg.parts[i];
        if (o == p || !part_is_output(o) || o->level <= 0) continue;
        if (strcmp(p->interlock, o->id) == 0 || strcmp(o->interlock, p->id) == 0) return o;
    }
    return NULL;
}

static ctl_result_t gate(part_t *p, who_t who, bool turning_on, char *msg, size_t n)
{
    if (!part_is_output(p)) {
        snprintf(msg, n, "%s is a %s, not an output", p->id, part_kind(p));
        return CTL_NOT_ALLOWED;
    }
    if (who.kind == WHO_AGENT && p->access != ACCESS_CONTROL) {
        snprintf(msg, n, "%s is read-only for agents (set in the device's web page)", p->id);
        return CTL_NOT_ALLOWED;
    }
    if (turning_on) {
        part_t *o = interlock_partner_on(p);
        if (o) {
            snprintf(msg, n, "refused: %s is interlocked with %s, which is on. Turn %s off first.", p->id, o->id, o->id);
            return CTL_INTERLOCK;
        }
    }
    if (who.kind == WHO_AGENT) {
        int64_t now = hal_now_ms();
        if (now - p->rl_window_ms >= 60000) {
            p->rl_window_ms = now;
            p->rl_count = 0;
        }
        if (p->rl_count >= RATE_LIMIT_PER_MIN) {
            int wait = (int)((60000 - (now - p->rl_window_ms)) / 1000) + 1;
            snprintf(msg, n, "refused: %s was switched %d times this minute. Try again in %d s.", p->id, RATE_LIMIT_PER_MIN, wait);
            return CTL_RATE_LIMIT;
        }
        p->rl_count++;
    }
    return CTL_OK;
}

int control_auto_off_in(const part_t *p)
{
    if (!p->off_at_ms) return -1;
    int64_t left = p->off_at_ms - hal_now_ms();
    return left < 0 ? 0 : (int)((left + 999) / 1000);
}

ctl_result_t control_set(part_t *p, const char *state, double level, int for_s, who_t who, char *msg, size_t n)
{
    hal_lock();
    float target;
    bool binary = p->type == PT_RELAY || p->type == PT_GPIO_OUT;

    if (state && strcmp(state, "on") == 0) {
        if (p->type == PT_SERVO) {
            if (level < 0) {
                snprintf(msg, n, "%s is a servo: give level as an angle 0..180", p->id);
                hal_unlock();
                return CTL_BAD_VALUE;
            }
            target = (float)level;
        } else {
            target = (!binary && level >= 0) ? (float)level : 100;
        }
    } else if (state && strcmp(state, "off") == 0) {
        if (p->type == PT_SERVO) {
            snprintf(msg, n, "%s is a servo and has no off; give level as an angle 0..180", p->id);
            hal_unlock();
            return CTL_BAD_VALUE;
        }
        target = 0;
    } else if (state && strcmp(state, "toggle") == 0) {
        if (p->type == PT_SERVO) {
            snprintf(msg, n, "%s is a servo; toggle does not apply", p->id);
            hal_unlock();
            return CTL_BAD_VALUE;
        }
        target = p->level > 0 ? 0 : 100;
    } else if (!state && level >= 0) {
        target = binary ? (level > 0 ? 100 : 0) : (float)level;
    } else {
        snprintf(msg, n, "state must be on, off or toggle, or give a level");
        hal_unlock();
        return CTL_BAD_VALUE;
    }

    float max = p->type == PT_SERVO ? 180 : 100;
    if (target < 0 || target > max) {
        snprintf(msg, n, "level for %s must be 0..%d", p->id, (int)max);
        hal_unlock();
        return CTL_BAD_VALUE;
    }
    if (for_s < 0 || for_s > 86400) {
        snprintf(msg, n, "for_s must be 1..86400 seconds");
        hal_unlock();
        return CTL_BAD_VALUE;
    }

    bool turning_on = p->type != PT_SERVO && target > 0 && p->level <= 0;
    ctl_result_t g = gate(p, who, turning_on, msg, n);
    if (g != CTL_OK) {
        hal_unlock();
        if (who.kind == WHO_AGENT && g != CTL_NOT_ALLOWED) evlog_add(who_name(who), "%s", msg);
        return g;
    }

    int i = index_of(p);
    p->level = target;
    hal_output_write(p, target);

    int timeout = 0;
    if (p->type != PT_SERVO && target > 0) {
        timeout = p->max_on_s;
        if (for_s > 0 && (timeout == 0 || for_s < timeout)) timeout = for_s;
    }
    if (timeout > 0) {
        p->off_at_ms = hal_now_ms() + (int64_t)timeout * 1000;
        hal_timer_arm(i, timeout * 1000);
    } else {
        p->off_at_ms = 0;
        hal_timer_cancel(i);
    }

    char what[48];
    if (binary) snprintf(what, sizeof(what), "%s", target > 0 ? "on" : "off");
    else if (p->type == PT_SERVO) snprintf(what, sizeof(what), "angle %.0f", target);
    else snprintf(what, sizeof(what), "level %.0f%%", target);

    if (timeout > 0) {
        bool capped = for_s > 0 && timeout < for_s;
        snprintf(msg, n, "%s is %s; auto-off in %d s%s", p->id, what, timeout,
                 capped ? " (capped by its max_on_s safety limit)" : "");
    } else {
        snprintf(msg, n, "%s is %s", p->id, what);
    }
    hal_unlock();
    evlog_add(who_name(who), "%s", msg);
    return CTL_OK;
}

ctl_result_t control_pulse(part_t *p, int ms, who_t who, char *msg, size_t n)
{
    if (p->type != PT_RELAY && p->type != PT_GPIO_OUT) {
        snprintf(msg, n, "pulse works on relay and gpio_out parts; %s is %s", p->id, part_type_name(p->type));
        return CTL_BAD_VALUE;
    }
    if (ms < 10 || ms > 5000) {
        snprintf(msg, n, "ms must be 10..5000");
        return CTL_BAD_VALUE;
    }
    hal_lock();
    if (p->level > 0) {
        snprintf(msg, n, "%s is already on; turn it off before pulsing", p->id);
        hal_unlock();
        return CTL_BUSY;
    }
    ctl_result_t g = gate(p, who, true, msg, n);
    if (g != CTL_OK) {
        hal_unlock();
        return g;
    }
    int i = index_of(p);
    p->level = 100;
    p->off_at_ms = hal_now_ms() + ms;
    hal_output_write(p, 100);
    hal_timer_arm(i, ms);
    hal_unlock();

    hal_sleep_ms(ms + 5);
    hal_lock();
    if (p->level > 0 && p->off_at_ms && hal_now_ms() >= p->off_at_ms) {
        // timer should have fired; make sure the output is off
        hal_timer_cancel(i);
        p->level = 0;
        p->off_at_ms = 0;
        hal_output_write(p, 0);
    }
    hal_unlock();
    snprintf(msg, n, "%s pulsed on for %d ms and is off again", p->id, ms);
    evlog_add(who_name(who), "%s", msg);
    return CTL_OK;
}

void control_timer_fired(int index)
{
    hal_lock();
    if (index >= 0 && index < s_cfg.count) {
        part_t *p = &s_cfg.parts[index];
        if (part_is_output(p) && p->off_at_ms) {
            bool was_on = p->level > 0;
            p->level = 0;
            p->off_at_ms = 0;
            hal_output_write(p, 0);
            hal_unlock();
            if (was_on) evlog_add("safety", "%s turned off automatically", p->id);
            return;
        }
    }
    hal_unlock();
}

// ---------------------------------------------------------------- event log

#define EVLOG_SIZE 40
static struct {
    int64_t t;
    char who[16];
    char text[112];
} s_log[EVLOG_SIZE];
static int s_log_head, s_log_count;

void evlog_add(const char *who, const char *fmt, ...)
{
    hal_lock();
    int slot = s_log_head;
    s_log[slot].t = hal_now_ms();
    snprintf(s_log[slot].who, sizeof(s_log[slot].who), "%s", who);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_log[slot].text, sizeof(s_log[slot].text), fmt, ap);
    va_end(ap);
    s_log_head = (slot + 1) % EVLOG_SIZE;
    if (s_log_count < EVLOG_SIZE) s_log_count++;
    hal_unlock();
}

char *evlog_to_json(void)
{
    hal_lock();
    cJSON *arr = cJSON_CreateArray();
    int64_t now = hal_now_ms();
    int start = (s_log_head - s_log_count + EVLOG_SIZE) % EVLOG_SIZE;
    for (int k = 0; k < s_log_count; k++) {
        int slot = (start + k) % EVLOG_SIZE;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ago_s", (double)((now - s_log[slot].t) / 1000));
        cJSON_AddStringToObject(o, "who", s_log[slot].who);
        cJSON_AddStringToObject(o, "text", s_log[slot].text);
        cJSON_AddItemToArray(arr, o);
    }
    hal_unlock();
    char *s = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return s;
}

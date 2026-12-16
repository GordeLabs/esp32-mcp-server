// ESP32-MCP: live device state: the active config, cached readings, history, outputs.
#pragma once
#include "config.h"

#define HISTORY_SLOTS 60
#define HISTORY_PERIOD_MS 60000

typedef enum {
    CTL_OK = 0,
    CTL_NOT_FOUND,
    CTL_NOT_ALLOWED,
    CTL_BAD_VALUE,
    CTL_INTERLOCK,
    CTL_RATE_LIMIT,
    CTL_BUSY,
} ctl_result_t;

typedef enum { WHO_AGENT, WHO_WEB, WHO_SYSTEM } who_kind_t;

typedef struct {
    who_kind_t kind;
    const char *name;   // token name for agents ("main", "read-only"), "web" for the UI
} who_t;

// Lifecycle
void dev_init(const device_config_t *cfg);
int dev_apply(const device_config_t *cfg); // swap config at runtime; returns 0
const device_config_t *dev_config(void);
part_t *dev_find(const char *id);

// Called by the platform about every 2 s, and the history sampler every 60 s inside it.
void dev_sample(void);

// Readings. Fills out and returns the age of the value in ms (0 for live reads).
int64_t dev_read(part_t *p, reading_t *out);

// History: fills up to max samples (oldest first) for channel ch of part p over the last minutes.
// Returns the number of samples.
int dev_history(const part_t *p, int ch, int minutes, double *vals, int64_t *ages_ms, int max);

// Outputs, with all safety rules applied.
// state: "on", "off", "toggle" or NULL; level < 0 means not given.
ctl_result_t control_set(part_t *p, const char *state, double level, int for_s, who_t who, char *msg, size_t n);
ctl_result_t control_pulse(part_t *p, int ms, who_t who, char *msg, size_t n);
void control_timer_fired(int index);
// Seconds until auto-off, or -1 when none is pending.
int control_auto_off_in(const part_t *p);

// Event log (newest last).
void evlog_add(const char *who, const char *fmt, ...);
char *evlog_to_json(void); // caller frees

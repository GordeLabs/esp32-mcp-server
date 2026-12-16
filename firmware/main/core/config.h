#pragma once
#include "parts.h"

#define NAME_LEN 33

typedef struct {
    char name[NAME_LEN];   // device name, also the mDNS hostname
    part_t parts[MAX_PARTS];
    int count;
} device_config_t;

// Parse and validate a config document. Returns the number of problems found;
// each problem is appended to errs as one line. On 0 problems *out is complete.
int config_parse(const char *json, device_config_t *out, char *errs, size_t errlen);

// Serialize a config back to JSON (caller frees). Runtime fields are not included.
char *config_to_json(const device_config_t *cfg);

// The config a fresh device starts with: no parts, default name.
void config_default(device_config_t *cfg, const char *default_name);

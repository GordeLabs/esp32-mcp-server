// ESP32-MCP host simulator: speaks MCP over stdio (newline-delimited JSON-RPC) using the
// same core code as the firmware, against a fake board. Used by tests/ and for trying
// the tools without hardware:
//   ./esp32-mcp-sim tests/example-config.json
// Lines starting with '#' are test commands:  #advance <ms>   #config <json>   #log
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "device.h"
#include "mcp.h"
#include "hal_fake.h"

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) n = 0;
    buf[n] = 0;
    fclose(f);
    return buf;
}

int main(int argc, char **argv)
{
    device_config_t cfg;
    config_default(&cfg, "esp32-mcp-test");
    if (argc > 1) {
        char *json = read_file(argv[1]);
        if (!json) {
            fprintf(stderr, "cannot read %s\n", argv[1]);
            return 2;
        }
        char errs[2048];
        if (config_parse(json, &cfg, errs, sizeof(errs)) != 0) {
            fprintf(stderr, "config problems:\n%s", errs);
            return 2;
        }
        free(json);
    }
    dev_init(&cfg);
    bool read_only = getenv("ESP32MCP_READ_ONLY") != NULL;
    mcp_caller_t caller = {.read_only = read_only, .token_name = read_only ? "read-only" : "main"};

    static char line[65536];
    while (fgets(line, sizeof(line), stdin)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (len == 0) continue;
        if (strncmp(line, "#advance ", 9) == 0) {
            fake_advance(atoll(line + 9));
            printf("{\"ok\":true}\n");
        } else if (strncmp(line, "#config ", 8) == 0) {
            char errs[2048];
            device_config_t nc;
            int n = config_parse(line + 8, &nc, errs, sizeof(errs));
            if (n == 0) {
                dev_apply(&nc);
                char *s = config_to_json(&nc);
                printf("{\"ok\":true,\"config\":%s}\n", s);
                free(s);
            } else {
                // escape newlines for a one-line JSON reply
                for (char *p = errs; *p; p++) if (*p == '\n') *p = '|';
                for (char *p = errs; *p; p++) if (*p == '"') *p = '\'';
                printf("{\"ok\":false,\"problems\":%d,\"errors\":\"%s\"}\n", n, errs);
            }
        } else if (strcmp(line, "#log") == 0) {
            char *s = evlog_to_json();
            printf("%s\n", s);
            free(s);
        } else if (strncmp(line, "#pin ", 5) == 0) {
            printf("{\"level\":%g}\n", fake_output_level[atoi(line + 5) & 63]);
        } else {
            int status = 0;
            char *out = mcp_handle(line, len, &caller, NULL, &status);
            if (out) {
                printf("%s\n", out);
                free(out);
            }
        }
        fflush(stdout);
    }
    return 0;
}

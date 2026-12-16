// ESP32-MCP: transport-independent MCP (JSON-RPC 2.0) request handling.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define MCP_LATEST_VERSION "2026-07-28"          // newest, stateless per-request era
#define MCP_LATEST_HANDSHAKE_VERSION "2025-11-25" // newest reachable via initialize

typedef struct {
    bool read_only;          // read-only token: set and pulse are not offered
    const char *token_name;  // shown in the event log
} mcp_caller_t;

// HTTP request headers that the 2026-07-28 revision mirrors from the body.
// Pass NULL on transports without headers (stdio).
typedef struct {
    const char *protocol_version; // MCP-Protocol-Version
    const char *method;           // Mcp-Method
    const char *name;             // Mcp-Name
} mcp_http_t;

// Handle one HTTP body (a JSON-RPC message or a batch). Returns a malloc'd JSON reply,
// or NULL when there is nothing to send back (notifications and responses only).
// *http_status is set to the status the transport should use.
char *mcp_handle(const char *body, size_t len, const mcp_caller_t *caller, const mcp_http_t *http, int *http_status);

// Returns true when the MCP-Protocol-Version header value is one this server speaks.
bool mcp_version_supported(const char *v);

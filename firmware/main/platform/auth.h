// ESP32-MCP: agent tokens, admin password and browser sessions.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define TOKEN_LEN 48   // "emcp_" + 43 chars of base64url (32 random bytes)
#define SESSION_LEN 33

typedef enum { TOKEN_NONE, TOKEN_MAIN, TOKEN_READ_ONLY } token_kind_t;

void auth_init(void);
bool auth_claimed(void);
bool auth_set_password(const char *pw);   // hashes and stores; marks the device claimed
bool auth_check_password(const char *pw);
token_kind_t auth_check_token(const char *tok);
const char *auth_token(token_kind_t which);
void auth_rotate(token_kind_t which);

// Browser sessions live in RAM only; a reboot logs everyone out.
bool auth_session_new(char out[SESSION_LEN]);
bool auth_session_valid(const char *sid);
void auth_session_drop(const char *sid);
// Simple brute-force brake: returns false if too many failures recently.
bool auth_attempt_allowed(void);
void auth_note_failure(void);

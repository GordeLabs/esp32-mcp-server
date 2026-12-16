#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/md.h"
#include "mbedtls/base64.h"
#include "auth.h"
#include "storage.h"

#define PBKDF2_ITERATIONS 4000
#define MAX_SESSIONS 6
#define SESSION_TTL_US (7LL * 24 * 3600 * 1000000)

static char s_tok_main[TOKEN_LEN + 1];
static char s_tok_ro[TOKEN_LEN + 1];
static struct {
    char id[SESSION_LEN];
    int64_t expires;
} s_sessions[MAX_SESSIONS];
static int s_fail_count;
static int64_t s_fail_window;

static void new_token(char *out)
{
    uint8_t raw[32];
    esp_fill_random(raw, sizeof(raw));
    unsigned char b64[64];
    size_t n = 0;
    mbedtls_base64_encode(b64, sizeof(b64), &n, raw, sizeof(raw));
    // base64url without padding, so the token is safe in a URL path
    size_t j = 0;
    strcpy(out, "emcp_");
    j = 5;
    for (size_t i = 0; i < n && j < TOKEN_LEN; i++) {
        char c = (char)b64[i];
        if (c == '=') break;
        if (c == '+') c = '-';
        if (c == '/') c = '_';
        out[j++] = c;
    }
    out[j] = 0;
}

static void load_or_make(const char *key, char *dst)
{
    char *s = storage_get_str(key);
    if (s && strlen(s) == TOKEN_LEN) {
        strcpy(dst, s);
    } else {
        new_token(dst);
        storage_set_str(key, dst);
    }
    free(s);
}

void auth_init(void)
{
    load_or_make(KEY_TOKEN_MAIN, s_tok_main);
    load_or_make(KEY_TOKEN_RO, s_tok_ro);
}

bool auth_claimed(void)
{
    uint8_t blob[48];
    return storage_get_blob(KEY_ADMIN, blob, sizeof(blob));
}

static void hash_pw(const char *pw, const uint8_t salt[16], uint8_t out[32])
{
    mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)pw, strlen(pw), salt, 16,
                                  PBKDF2_ITERATIONS, 32, out);
}

bool auth_set_password(const char *pw)
{
    if (!pw || strlen(pw) < 8) return false;
    uint8_t blob[48];
    esp_fill_random(blob, 16);
    hash_pw(pw, blob, blob + 16);
    return storage_set_blob(KEY_ADMIN, blob, sizeof(blob));
}

static bool ct_equal(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= x[i] ^ y[i];
    return d == 0;
}

bool auth_check_password(const char *pw)
{
    uint8_t blob[48], h[32];
    if (!pw || !storage_get_blob(KEY_ADMIN, blob, sizeof(blob))) return false;
    hash_pw(pw, blob, h);
    return ct_equal(h, blob + 16, 32);
}

token_kind_t auth_check_token(const char *tok)
{
    if (!tok || strlen(tok) != TOKEN_LEN) return TOKEN_NONE;
    if (ct_equal(tok, s_tok_main, TOKEN_LEN)) return TOKEN_MAIN;
    if (ct_equal(tok, s_tok_ro, TOKEN_LEN)) return TOKEN_READ_ONLY;
    return TOKEN_NONE;
}

const char *auth_token(token_kind_t which)
{
    return which == TOKEN_READ_ONLY ? s_tok_ro : s_tok_main;
}

void auth_rotate(token_kind_t which)
{
    char *dst = which == TOKEN_READ_ONLY ? s_tok_ro : s_tok_main;
    new_token(dst);
    storage_set_str(which == TOKEN_READ_ONLY ? KEY_TOKEN_RO : KEY_TOKEN_MAIN, dst);
}

bool auth_session_new(char out[SESSION_LEN])
{
    uint8_t raw[16];
    esp_fill_random(raw, sizeof(raw));
    for (int i = 0; i < 16; i++) snprintf(out + i * 2, 3, "%02x", raw[i]);
    int64_t now = esp_timer_get_time();
    int slot = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (s_sessions[i].expires < s_sessions[slot].expires) slot = i; // replace the oldest/expired
    }
    strcpy(s_sessions[slot].id, out);
    s_sessions[slot].expires = now + SESSION_TTL_US;
    return true;
}

bool auth_session_valid(const char *sid)
{
    if (!sid || strlen(sid) != SESSION_LEN - 1) return false;
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (s_sessions[i].expires > now && ct_equal(s_sessions[i].id, sid, SESSION_LEN - 1)) return true;
    }
    return false;
}

void auth_session_drop(const char *sid)
{
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (sid && strcmp(s_sessions[i].id, sid) == 0) memset(&s_sessions[i], 0, sizeof(s_sessions[i]));
    }
}

bool auth_attempt_allowed(void)
{
    int64_t now = esp_timer_get_time();
    if (now - s_fail_window > 60LL * 1000000) {
        s_fail_window = now;
        s_fail_count = 0;
    }
    return s_fail_count < 10;
}

void auth_note_failure(void)
{
    s_fail_count++;
}

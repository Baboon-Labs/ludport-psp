/* Ludport C client (see LICENSE): saved data, game configuration, leaderboards and player codes over the secure HTTPS connection.
 * See ludport_data.h for the API and DATA.md for the storage and security notes. */
#include "ludport_data.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ludport_json.h"
#include "ludport_secure.h"
#include "ludport_store.h"
#include "psa/crypto.h"

#ifdef __PSP__
#include <pspthreadman.h>
#endif

#define MAX_ATTEMPTS 5
#define MAX_UPDATE_ROUNDS 5
#define IDENTITY_RETRY_ATTEMPTS 3
#define PENDING_HEADER "ludport-pending 1"
#define CODE_MAX 64
#define PATH_BUF 384
#define PENDING_PATH_BUF 300

static const char *const UNREACH_DATA_MSG = "Ludport could not be reached, so it is not known whether this was saved.";
static const char *const UNREACH_DATA_FIX =
    "Keep the data in the game and save again later with update(), which reads what is stored first. Show 'Saved' only "
    "after a save resolves.";
static const char *const UNREACH_ID_MSG = "Ludport could not be reached, so it is not known whether this went through.";
static const char *const UNREACH_ID_FIX =
    "Try again in a moment. A code that was used anyway can be made again on the other device.";

/* ---------- small helpers ---------- */

static void set_str(char *out, size_t n, const char *s) {
    size_t i = 0;
    if (!out || n == 0) return;
    if (s)
        for (; s[i] && i + 1 < n; i++) out[i] = s[i];
    out[i] = '\0';
}

static void wipe(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef __PSP__
    sceKernelDelayThread((SceUInt)(ms * 1000));
#else
    {
        struct timespec ts;
        ts.tv_sec = ms / 1000;
        ts.tv_nsec = (long)(ms % 1000) * 1000000L;
        nanosleep(&ts, NULL);
    }
#endif
}

/* Waits ms, calling the game's on_wait at least every 100 ms so its room connection keeps being polled. */
static void wait_ms(const ludport_data *d, int ms) {
    if (!d->opt.on_wait) {
        sleep_ms(ms);
        return;
    }
    d->opt.on_wait(d->opt.wait_user);
    while (ms > 0) {
        int slice = ms > 100 ? 100 : ms;
        sleep_ms(slice);
        ms -= slice;
        d->opt.on_wait(d->opt.wait_user);
    }
}

static int backoff_ms(int attempt, int base) {
    long v = (long)base << (attempt > 4 ? 4 : attempt);
    return (int)(v > 8000 ? 8000 : v);
}

static void clear_error(ludport_data *d) {
    d->err_code[0] = '\0';
    d->err_message[0] = '\0';
    d->err_fix[0] = '\0';
    d->err_limit[0] = '\0';
    d->err_current_version = -1;
    d->err_retry_after = 0;
    d->err_status = 0;
}

static int set_error(ludport_data *d, int rc, const char *code, const char *message, const char *fix) {
    clear_error(d);
    set_str(d->err_code, sizeof(d->err_code), code);
    set_str(d->err_message, sizeof(d->err_message), message);
    set_str(d->err_fix, sizeof(d->err_fix), fix);
    return rc;
}

/* %-encodes everything except unreserved characters. 0 on success. */
static int path_escape(const char *in, char *out, size_t out_size) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    if (!in || !*in) return -1;
    for (; *p; p++) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
            *p == '.' || *p == '~') {
            if (o + 1 >= out_size) return -1;
            out[o++] = (char)*p;
        } else {
            if (o + 3 >= out_size) return -1;
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        }
    }
    out[o] = '\0';
    return 0;
}

/* A JSON value the game gave us must be one complete value and nothing else. */
static int value_is_json(const char *v) {
    const char *end;
    if (!v || !*v) return 0;
    end = ludport_json_skip(v);
    if (!end) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') end++;
    return *end == '\0';
}

/* Copies a JSON value's raw text (it ends where the value ends) into out. Returns 0, or TOO_LARGE. */
static int copy_json_value(ludport_data *d, const char *value_ptr, char *out, size_t out_size) {
    const char *end = ludport_json_skip(value_ptr);
    size_t len;
    if (!end) return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "SAVED_DATA_BAD_RESPONSE", "Ludport's answer could not be read.",
                               "Try again. If it keeps happening, the server or a proxy between it and the game is broken.");
    len = (size_t)(end - value_ptr);
    if (len + 1 > out_size)
        return set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The saved value did not fit in the game's buffer.",
                         "Give the call a bigger buffer: values can be up to 16 KB.");
    memcpy(out, value_ptr, len);
    out[len] = '\0';
    return 0;
}

static int json_number(const char *json, const char *key, double *out) {
    const char *v = ludport_json_get(json, key);
    if (!v || ludport_json_as_number(v, out) != 0) return -1;
    return 0;
}

static int random_hex(char *out, size_t out_size, int bytes) {
    static const char hex[] = "0123456789abcdef";
    unsigned char raw[16];
    int i;
    if (bytes > (int)sizeof(raw) || (size_t)bytes * 2 + 1 > out_size) return -1;
    if (psa_generate_random(raw, (size_t)bytes) != PSA_SUCCESS) return -1;
    for (i = 0; i < bytes; i++) {
        out[i * 2] = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 15];
    }
    out[bytes * 2] = '\0';
    return 0;
}

/* op_<32 hex>: one per save/undo, repeated on every retry of that save. */
static int make_op_id(ludport_data *d, char *out) {
    int se = ludport_secure_init();
    char rnd[40];
    if (se != LUDPORT_SECURE_OK)
        return set_error(d, se == LUDPORT_SECURE_NO_MEMORY ? LUDPORT_DATA_NO_MEMORY : LUDPORT_DATA_UNREACHABLE,
                         ludport_secure_error_code(se), ludport_secure_error_message(se), ludport_secure_error_fix(se));
    if (random_hex(rnd, sizeof(rnd), 16) != 0)
        return set_error(d, LUDPORT_DATA_UNREACHABLE, "SECURE_NO_RANDOMNESS",
                         "The device could not make the random numbers a safe retry needs.",
                         "Restart the game; if it happens again, this device or emulator can't use secure connections.");
    out[0] = 'o'; out[1] = 'p'; out[2] = '_';
    memcpy(out + 3, rnd, 33);
    return 0;
}

/* ---------- HTTP call with retries (one player, one operation id) ---------- */

typedef struct {
    char code[48];
    char message[144];
    char fix[288];
    char limit[16];
    int current_version;
    double retry_after;
} srv_error;

static int parse_server_error(ludport_data *d, srv_error *e) {
    const char *body = d->opt.work, *err, *v, *details;
    if (!ludport_json_skip(body) || *body != '{') return 0;
    err = ludport_json_get(body, "error");
    if (!err || *err != '{') return 0;
    memset(e, 0, sizeof(*e));
    set_str(e->code, sizeof(e->code), "NODE_UNAVAILABLE");
    set_str(e->message, sizeof(e->message), "Ludport did not answer.");
    set_str(e->fix, sizeof(e->fix), "Retry shortly.");
    e->current_version = -1;
    v = ludport_json_get(err, "code");
    if (v) ludport_json_as_string(v, e->code, sizeof(e->code));
    v = ludport_json_get(err, "message");
    if (v) ludport_json_as_string(v, e->message, sizeof(e->message));
    v = ludport_json_get(err, "fix");
    if (v) ludport_json_as_string(v, e->fix, sizeof(e->fix));
    details = ludport_json_get(err, "details");
    if (details && *details == '{') {
        double n;
        if (json_number(details, "currentVersion", &n) == 0) e->current_version = (int)n;
        if (json_number(details, "retryAfterSeconds", &n) == 0 && n > 0) e->retry_after = n;
        v = ludport_json_get(details, "limit");
        if (v) ludport_json_as_string(v, e->limit, sizeof(e->limit));
    }
    return 1;
}

static int retryable_code(const char *code) {
    return strcmp(code, "SAVED_DATA_BUSY") == 0 || strcmp(code, "SAVED_DATA_RATE_LIMITED") == 0 ||
           strcmp(code, "LEADERBOARD_BUSY") == 0 || strcmp(code, "LEADERBOARD_RATE_LIMITED") == 0;
}

static int transport_retryable(int se) {
    return se == LUDPORT_SECURE_UNREACHABLE || se == LUDPORT_SECURE_TIMEOUT || se == LUDPORT_SECURE_CLOSED ||
           se == LUDPORT_SECURE_HANDSHAKE_FAILED || se == LUDPORT_SECURE_BAD_RESPONSE;
}

/* Builds a request body into the work buffer before each attempt (the answer overwrites that buffer, so a body that
 * lives there must be rebuilt for a retry). Returns the length, or -1 with the error already set. */
typedef int (*body_builder)(ludport_data *d, char *out, size_t n, void *ctx);

/*
 * One logical HTTP call. `auth` is the complete Authorization value (already fixed for the whole call, so retries can
 * never run as another player), `op` the Idempotency-Key for retry-safe writes. `build` (or a static `body`) is the
 * request body. 0: 2xx, body in d->opt.work. 1: 404 SAVED_DATA_NOT_FOUND when not_found_missing. <0: error set on d.
 */
static int api_call(ludport_data *d, const char *method, const char *path, const char *body, size_t body_len,
                    body_builder build, void *build_ctx, const char *auth, const char *op, int attempts,
                    int backoff_base, int not_found_missing, const char *unreach_msg, const char *unreach_fix) {
    srv_error last;
    int have_last = 0, attempt;
    memset(&last, 0, sizeof(last));
    clear_error(d);
    if (d->opt.max_attempts > 0 && attempts > d->opt.max_attempts) attempts = d->opt.max_attempts;
    for (attempt = 0; attempt < attempts; attempt++) {
        ludport_https_request rq;
        ludport_https_response rs;
        srv_error cur;
        int se, status;
        const char *b = body;
        size_t bl = body_len;
        if (build) {
            int bn = build(d, d->opt.work, d->opt.work_size, build_ctx);
            if (bn < 0) return LUDPORT_DATA_TOO_LARGE;
            b = d->opt.work;
            bl = (size_t)bn;
        }
        memset(&rs, 0, sizeof(rs));
        ludport_https_request_init(&rq);
        rq.method = method;
        rq.host = d->opt.host ? d->opt.host : LUDPORT_DATA_DEFAULT_HOST;
        rq.port = d->opt.port ? d->opt.port : LUDPORT_DATA_DEFAULT_PORT;
        rq.path = path;
        rq.authorization = auth;
        rq.idempotency_key = op;
        rq.body = b;
        rq.body_len = bl;
        rq.ca_pem = d->opt.ca_pem;
        rq.timeout_ms = d->opt.timeout_ms;
        rs.body = d->opt.work;
        rs.body_size = d->opt.work_size;
        se = ludport_https_send(&rq, &rs);
        if (se != LUDPORT_SECURE_OK) {
            if (se == LUDPORT_SECURE_RESPONSE_TOO_LARGE)
                return set_error(d, LUDPORT_DATA_TOO_LARGE, ludport_secure_error_code(se),
                                 ludport_secure_error_message(se), ludport_secure_error_fix(se));
            if (se == LUDPORT_SECURE_BAD_OPTIONS)
                return set_error(d, LUDPORT_DATA_BAD_OPTIONS, ludport_secure_error_code(se),
                                 ludport_secure_error_message(se), ludport_secure_error_fix(se));
            if (!transport_retryable(se))
                return set_error(d, se == LUDPORT_SECURE_NO_MEMORY ? LUDPORT_DATA_NO_MEMORY : LUDPORT_DATA_UNREACHABLE,
                                 ludport_secure_error_code(se), ludport_secure_error_message(se),
                                 ludport_secure_error_fix(se));
            /* A lost answer or a dropped connection: retry with the same operation id. */
            have_last = 0;
            if (attempt + 1 < attempts) wait_ms(d, backoff_ms(attempt, backoff_base));
            continue;
        }
        status = rs.status;
        if (status >= 200 && status < 300) {
            /* An answer that is not a JSON object cannot be trusted (cut off, a proxy's page): count it as a lost
             * answer, so a write is retried with the same operation id. */
            if (ludport_json_skip(d->opt.work) && *d->opt.work == '{') return 0;
            have_last = 0;
            if (attempt + 1 < attempts) wait_ms(d, backoff_ms(attempt, backoff_base));
            continue;
        }
        if (!parse_server_error(d, &cur)) {
            /* Not a Ludport HTML/JSON error answer: counts as a lost answer, so a write is retried with its op id. */
            have_last = 0;
            if (attempt + 1 < attempts) wait_ms(d, backoff_ms(attempt, backoff_base));
            continue;
        }
        if (status == 404 && strcmp(cur.code, "SAVED_DATA_NOT_FOUND") == 0 && not_found_missing) return 1;
        if (retryable_code(cur.code) || status >= 500) {
            last = cur;
            have_last = 1;
            if (attempt + 1 < attempts) {
                int wait = backoff_ms(attempt, backoff_base);
                double after = last.retry_after > 30.0 ? 30.0 : last.retry_after;
                if ((int)(after * 1000.0) > wait) wait = (int)(after * 1000.0);
                wait_ms(d, wait);
            }
            continue;
        }
        set_error(d, LUDPORT_DATA_SERVER, cur.code, cur.message, cur.fix);
        d->err_current_version = cur.current_version;
        d->err_retry_after = cur.retry_after;
        set_str(d->err_limit, sizeof(d->err_limit), cur.limit);
        d->err_status = status;
        return LUDPORT_DATA_SERVER;
    }
    if (have_last && retryable_code(last.code)) {
        set_error(d, LUDPORT_DATA_SERVER, last.code, last.message, last.fix);
        d->err_current_version = last.current_version;
        d->err_retry_after = last.retry_after;
        set_str(d->err_limit, sizeof(d->err_limit), last.limit);
        return LUDPORT_DATA_SERVER;
    }
    return set_error(d, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", unreach_msg, unreach_fix);
}

/* ---------- the device's player: load, register, persist ---------- */

static int ensure_loaded(ludport_data *d) {
    int r;
    if (d->loaded) return 0;
    if (!d->opt.player_file) { /* no store: the player lives in memory only (no restart, no redemption) */
        d->loaded = 1;
        d->persisted = 1;
        return 0;
    }
    r = ludport_store_read_player(d->opt.player_file, d->opt.public_key, d->player_id, sizeof(d->player_id),
                                  d->player_secret, sizeof(d->player_secret));
    if (r == LUDPORT_STORE_FOUND) {
        d->loaded = 1;
        d->persisted = 1;
        return 0;
    }
    if (r == LUDPORT_STORE_NONE) {
        d->player_id[0] = '\0';
        d->player_secret[0] = '\0';
        d->loaded = 1;
        d->persisted = 1;
        return 0;
    }
    d->player_id[0] = '\0';
    d->player_secret[0] = '\0';
    if (r == LUDPORT_STORE_UNAVAILABLE)
        return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNAVAILABLE",
                         "This device's saved player could not be read right now (the Memory Stick is unavailable).",
                         "Check that the Memory Stick is in and try again in a moment. The saved player is kept and no "
                         "new player is created.");
    return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNREADABLE",
                     "This device's saved player could not be read: the stored credentials are damaged.",
                     "Don't delete the game's data or start over. Move the player to this device with a recovery code "
                     "from another device, or restore the game's Memory Stick files.");
}

static int credentials_not_saved(ludport_data *d) {
    return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_CREDENTIALS_NOT_SAVED",
                     "The player's credentials could not be saved on this device, so the change was not completed.",
                     "Check that the Memory Stick is in, not full and not write-protected, then try again; the same "
                     "attempt resumes without using the code again.");
}

/* Writes the in-memory player to the store if it is not verified there yet. */
static int persist_current(ludport_data *d) {
    if (!d->opt.player_file || !d->player_id[0] || d->persisted) return 0;
    if (ludport_store_write_player(d->opt.player_file, d->opt.public_key, d->player_id, d->player_secret) != 0)
        return credentials_not_saved(d);
    d->persisted = 1;
    return 0;
}

static int register_player(ludport_data *d) {
    char body[160], id[48], secret[160];
    const char *p, *v;
    int n, rc;
    if (!d->opt.public_key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS",
                                            "The game's Ludport settings are incomplete.", "Set public_key.");
    n = snprintf(body, sizeof(body), "{\"publicKey\":\"%s\"}", d->opt.public_key);
    if (n < 0 || (size_t)n >= sizeof(body))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.",
                         "Use the game's public key (pk_...), nothing else.");
    rc = api_call(d, "POST", "/v1/players", body, (size_t)n, NULL, NULL, NULL, NULL, 1, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    if (rc != 0) return rc;
    p = ludport_json_get(d->opt.work, "player");
    v = p ? ludport_json_get(p, "id") : NULL;
    if (!v || ludport_json_as_string(v, id, sizeof(id)) != 0 || !id[0] ||
        ludport_json_as_string(ludport_json_get(p, "secret"), secret, sizeof(secret)) != 0 || !secret[0]) {
        wipe(secret, sizeof(secret));
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "SAVED_DATA_BAD_RESPONSE",
                         "Ludport did not answer with a new player.", "Try again in a moment.");
    }
    set_str(d->player_id, sizeof(d->player_id), id);
    set_str(d->player_secret, sizeof(d->player_secret), secret);
    wipe(secret, sizeof(secret));
    d->loaded = 1;
    d->persisted = d->opt.player_file ? 0 : 1;
    /* The server issued this player: keep it in memory even if saving it fails, and try saving it again before use. */
    if (persist_current(d) != 0) return LUDPORT_DATA_STORAGE;
    return 0;
}

/* This device's player, with its Authorization header fixed for the whole logical call. */
static int ensure_player(ludport_data *d, char *auth, size_t auth_size) {
    int rc = ensure_loaded(d);
    if (rc != 0) return rc;
    if (!d->player_id[0]) {
        rc = register_player(d);
        if (rc != 0) return rc;
    } else {
        rc = persist_current(d);
        if (rc != 0) return rc;
    }
    snprintf(auth, auth_size, "Player %s:%s", d->player_id, d->player_secret);
    return 0;
}

static int same_player(const ludport_data *d, const char *id, const char *secret) {
    return d->player_id[0] && strcmp(d->player_id, id) == 0 && strcmp(d->player_secret, secret) == 0;
}

static int player_changed(ludport_data *d) {
    return set_error(d, LUDPORT_DATA_PLAYER_CHANGED, "PLAYER_CHANGED",
                     "The player on this device changed while this save was in progress, so nothing was written.",
                     "Save again; the change will be saved for the player the device has now.");
}

/* ---------- paths ---------- */

static int data_base(char *out, size_t out_size, const ludport_data_options *o, const char *scope) {
    char pk[96];
    if (path_escape(o->public_key, pk, sizeof(pk)) != 0) return -1;
    return snprintf(out, out_size, "/v1/data/%s/%s", pk, scope) < (int)out_size ? 0 : -1;
}

static int pending_path(const ludport_data *d, char *out, size_t out_size) {
    if (!d->opt.player_file) return -1;
    return snprintf(out, out_size, "%s.redeem", d->opt.player_file) < (int)out_size ? 0 : -1;
}

/* ---------- saved data parsing ---------- */

static int parse_saved(ludport_data *d, ludport_saved *out, char *value, size_t value_size) {
    double n;
    const char *v = ludport_json_get(d->opt.work, "value"), *cu;
    int rc;
    if (!v) {
        if (value && value_size) value[0] = '\0';
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "SAVED_DATA_BAD_RESPONSE", "Ludport's answer could not be read.",
                         "Try again. If it keeps happening, the server or a proxy between it and the game is broken.");
    }
    if (out) {
        memset(out, 0, sizeof(*out));
        if (json_number(d->opt.work, "version", &n) == 0) out->version = (int)n;
        if (json_number(d->opt.work, "bytes", &n) == 0) out->bytes = (int)n;
        cu = ludport_json_get(d->opt.work, "canUndo");
        out->can_undo = cu && strncmp(cu, "true", 4) == 0;
        cu = ludport_json_get(d->opt.work, "updatedAt");
        if (cu) ludport_json_as_string(cu, out->updated_at, sizeof(out->updated_at));
    }
    rc = copy_json_value(d, v, value, value ? value_size : 0);
    return rc;
}

static int parse_saved_write(ludport_data *d, ludport_saved_write *out) {
    double n;
    const char *v;
    if (!ludport_json_get(d->opt.work, "version")) {
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "SAVED_DATA_BAD_RESPONSE", "Ludport's answer could not be read.",
                         "Try again. If it keeps happening, the server or a proxy between it and the game is broken.");
    }
    if (out) {
        memset(out, 0, sizeof(*out));
        if (json_number(d->opt.work, "version", &n) == 0) out->version = (int)n;
        if (json_number(d->opt.work, "bytes", &n) == 0) out->bytes = (int)n;
        v = ludport_json_get(d->opt.work, "undoKept");
        out->undo_kept = !(v && strncmp(v, "false", 5) == 0);
        v = ludport_json_get(d->opt.work, "replayed");
        out->replayed = v && strncmp(v, "true", 4) == 0;
        v = ludport_json_get(d->opt.work, "updatedAt");
        if (v) ludport_json_as_string(v, out->updated_at, sizeof(out->updated_at));
    }
    return 0;
}

/* GET a player or game key. 0 found (parsed), LUDPORT_DATA_MISSING, or error. */
static int get_key(ludport_data *d, const char *scope, const char *key, const char *auth, ludport_saved *out,
                   char *value, size_t value_size) {
    char base[160], path[PATH_BUF], esc[220];
    int rc;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    if (path_escape(key, esc, sizeof(esc)) != 0) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID",
                                                                  "The key is too long.", "Use a short key name.");
    if (data_base(base, sizeof(base), &d->opt, scope) != 0 || snprintf(path, sizeof(path), "%s/%s", base, esc) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (value && value_size) value[0] = '\0';
    rc = api_call(d, "GET", path, NULL, 0, NULL, NULL, auth, NULL, MAX_ATTEMPTS, 250, 1, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    if (rc == 1) return LUDPORT_DATA_MISSING;
    if (rc != 0) return rc;
    return parse_saved(d, out, value, value_size);
}

typedef struct {
    const char *value_json;
    int version;
} put_body;

/* Built before every attempt: the answer overwrites the work buffer, and a retry must send the same body again. */
static int build_put(ludport_data *d, char *out, size_t n, void *ctx) {
    const put_body *pb = (const put_body *)ctx;
    int len = snprintf(out, n, "{\"value\":%s,\"version\":%d}", pb->value_json, pb->version);
    if (len < 0 || (size_t)len >= n) {
        set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The value did not fit in the work buffer.",
                  "Give ludport_data_options.work about 20 KB to save values near the 16 KB limit.");
        return -1;
    }
    return len;
}

/* PUT one value (with its op id and fixed Authorization). */
static int put_key(ludport_data *d, const char *key, const char *value_json, int version, const char *auth,
                   ludport_saved_write *out) {
    char base[160], path[PATH_BUF], esc[220], op[40];
    size_t len;
    put_body pb;
    int rc;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    if (path_escape(key, esc, sizeof(esc)) != 0) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID",
                                                                  "The key is too long.", "Use a short key name.");
    if (data_base(base, sizeof(base), &d->opt, "player") != 0 || snprintf(path, sizeof(path), "%s/%s", base, esc) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (!value_is_json(value_json))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_VALUE_INVALID", "The value is not valid JSON.",
                         "Pass one JSON value, e.g. \"{\\\"level\\\":3}\" or \"42\".");
    len = strlen(value_json);
    if (len + 72 > d->opt.work_size)
        return set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The value did not fit in the work buffer.",
                         "Give ludport_data_options.work about 20 KB to save values near the 16 KB limit.");
    rc = make_op_id(d, op);
    if (rc != 0) return rc;
    pb.value_json = value_json;
    pb.version = version;
    /* The body is rebuilt into the work buffer before each attempt; the answer is then read into it. */
    rc = api_call(d, "PUT", path, NULL, 0, build_put, &pb, auth, op, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    if (rc != 0) return rc;
    return parse_saved_write(d, out);
}

/* ---------- pending redemption record (request id only, never the code) ---------- */

static int pending_valid_id(const char *id) {
    size_t n = strlen(id), i;
    if (n < 16 || n > 128) return 0;
    for (i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static void parse_pending_text(const char *text, char *id, size_t id_size, int *saved) {
    char line[160];
    const char *p = text;
    id[0] = '\0';
    *saved = 0;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        if (n >= sizeof(line)) break;
        memcpy(line, p, n);
        line[n] = '\0';
        if (strncmp(line, "request=", 8) == 0) set_str(id, id_size, line + 8);
        else if (strcmp(line, "saved=1") == 0) *saved = 1;
        if (!eol) break;
        p = eol + 1;
    }
    if (!pending_valid_id(id)) {
        id[0] = '\0';
        *saved = 0;
    }
}

static int load_pending(ludport_data *d) {
    char path[PENDING_PATH_BUF], text[192];
    int r;
    if (d->pending_loaded) return 0;
    d->pending_id[0] = '\0';
    d->pending_saved = 0;
    if (pending_path(d, path, sizeof(path)) != 0) return 0;
    r = ludport_store_read_text(path, PENDING_HEADER, text, sizeof(text));
    /* Not remembered: the next call reads it again. Going on would forget, or overwrite, a recovery that isn't finished. */
    if (r == LUDPORT_STORE_UNAVAILABLE)
        return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNAVAILABLE",
                         "The Memory Stick could not be read, so an unfinished code redemption can't be checked.",
                         "Check that the Memory Stick is in, then try again.");
    d->pending_loaded = 1;
    if (r == LUDPORT_STORE_FOUND) parse_pending_text(text, d->pending_id, sizeof(d->pending_id), &d->pending_saved);
    return 0;
}

static int write_pending(ludport_data *d, const char *id, int saved) {
    char path[PENDING_PATH_BUF], body[176];
    snprintf(body, sizeof(body), saved ? "request=%s\nsaved=1" : "request=%s", id);
    if (pending_path(d, path, sizeof(path)) != 0 ||
        ludport_store_write_text(path, PENDING_HEADER, body) != 0)
        return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNAVAILABLE",
                         "The redemption could not be recorded on the Memory Stick.",
                         "Check that the Memory Stick is in, not full and not write-protected, then try again. The code "
                         "was not used.");
    d->pending_loaded = 1;
    set_str(d->pending_id, sizeof(d->pending_id), id);
    d->pending_saved = saved;
    return 0;
}

static void clear_pending(ludport_data *d) {
    char path[PENDING_PATH_BUF];
    if (pending_path(d, path, sizeof(path)) == 0) ludport_store_remove(path);
    d->pending_loaded = 1;
    d->pending_id[0] = '\0';
    d->pending_saved = 0;
}

/* ---------- options, init, clear ---------- */

void ludport_data_options_init(ludport_data_options *o) {
    memset(o, 0, sizeof(*o));
    o->host = LUDPORT_DATA_DEFAULT_HOST;
    o->port = LUDPORT_DATA_DEFAULT_PORT;
    o->timeout_ms = LUDPORT_DATA_DEFAULT_TIMEOUT_MS;
}

int ludport_data_init(ludport_data *d, const ludport_data_options *o) {
    memset(d, 0, sizeof(*d));
    d->err_current_version = -1;
    if (!o || !o->public_key || !o->public_key[0] || !o->work || o->work_size < 512) {
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's Ludport settings are incomplete.",
                         "Set public_key and a work buffer (at least 512 bytes; 4 KB for typical saves).");
    }
    d->opt = *o;
    if (strlen(o->public_key) >= sizeof(d->public_key) ||
        (o->host && o->host[0] && strlen(o->host) >= sizeof(d->host)) ||
        (o->player_file && strlen(o->player_file) >= sizeof(d->player_file))) {
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "One of the game's Ludport settings is too long.",
                         "Use the game's public key (pk_...), the API host name and a short Memory Stick path.");
    }
    set_str(d->public_key, sizeof(d->public_key), o->public_key);
    set_str(d->host, sizeof(d->host), o->host && o->host[0] ? o->host : LUDPORT_DATA_DEFAULT_HOST);
    if (o->player_file && o->player_file[0]) set_str(d->player_file, sizeof(d->player_file), o->player_file);
    d->opt.public_key = d->public_key;
    d->opt.host = d->host;
    d->opt.player_file = d->player_file[0] ? d->player_file : NULL;
    if (!d->opt.port) d->opt.port = LUDPORT_DATA_DEFAULT_PORT;
    if (d->opt.timeout_ms <= 0) d->opt.timeout_ms = LUDPORT_DATA_DEFAULT_TIMEOUT_MS;
    return LUDPORT_DATA_OK;
}

void ludport_data_clear(ludport_data *d) {
    wipe(d, sizeof(*d));
    d->err_current_version = -1;
}

const char *ludport_data_player_id(const ludport_data *d) { return d->player_id; }

int ludport_data_ready(ludport_data *d) {
    char auth[224];
    int rc = ensure_player(d, auth, sizeof(auth));
    wipe(auth, sizeof(auth));
    return rc;
}

/* ---------- player data ---------- */

int ludport_data_get(ludport_data *d, const char *key, ludport_saved *out, char *value, size_t value_size) {
    char auth[224];
    int rc;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0) rc = get_key(d, "player", key, auth, out, value, value_size);
    wipe(auth, sizeof(auth));
    return rc;
}

int ludport_data_list(ludport_data *d, char *out_json, size_t out_size) {
    char base[160], auth[224];
    int rc;
    if (out_json && out_size) out_json[0] = '\0';
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc != 0) {
        wipe(auth, sizeof(auth));
        return rc;
    }
    if (data_base(base, sizeof(base), &d->opt, "player") != 0) {
        wipe(auth, sizeof(auth));
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    }
    rc = api_call(d, "GET", base, NULL, 0, NULL, NULL, auth, NULL, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    if (!out_json || strlen(d->opt.work) + 1 > out_size)
        return set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The answer did not fit in the buffer the game gave.",
                         "Give list() a buffer big enough for all entries (about 72 KB for a full player).");
    strcpy(out_json, d->opt.work);
    return LUDPORT_DATA_OK;
}

int ludport_data_set(ludport_data *d, const char *key, const char *value_json, int version, ludport_saved_write *out) {
    char auth[224];
    int rc;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    if (!value_is_json(value_json))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_VALUE_INVALID", "The value is not valid JSON.",
                         "Pass one JSON value, e.g. \"{\\\"level\\\":3}\" or \"42\".");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0) rc = put_key(d, key, value_json, version, auth, out);
    wipe(auth, sizeof(auth));
    return rc;
}

int ludport_data_update(ludport_data *d, const char *key, ludport_data_change change, void *user, char *value_buf,
                        size_t value_size, char *next_buf, size_t next_size, ludport_saved *out) {
    char auth[224], id[48], secret[160];
    int round, rc;
    if (!change) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "No change function was given.",
                                  "Pass a function that builds the new value from the stored one.");
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc != 0) {
        wipe(auth, sizeof(auth));
        return rc;
    }
    /* One player for the whole read-change-save: every read and write (conflict retries too) uses these credentials,
     * and the save stops before writing if the device's player changed meanwhile. */
    set_str(id, sizeof(id), d->player_id);
    set_str(secret, sizeof(secret), d->player_secret);
    for (round = 0; round < MAX_UPDATE_ROUNDS; round++) {
        ludport_saved cur;
        ludport_saved_write w;
        int found;
        if (!same_player(d, id, secret)) goto abort_changed;
        rc = get_key(d, "player", key, auth, &cur, value_buf, value_size);
        if (rc == LUDPORT_DATA_MISSING) found = 0;
        else if (rc == 0) found = 1;
        else goto done;
        if (next_buf && next_size) next_buf[0] = '\0';
        if (change(found ? value_buf : NULL, next_buf, next_size, user) != 0) {
            rc = set_error(d, LUDPORT_DATA_ABORTED, "UPDATE_ABORTED",
                           "The game's change function stopped the save, so nothing was written.",
                           "Call update() again when the change can be saved.");
            goto done;
        }
        if (!value_is_json(next_buf)) {
            rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_VALUE_INVALID",
                           "The game's change function did not write valid JSON.", "Write one complete JSON value.");
            goto done;
        }
        if (!same_player(d, id, secret)) goto abort_changed;
        rc = put_key(d, key, next_buf, found ? cur.version : 0, auth, &w);
        if (rc == 0) {
            if (out) {
                out->version = w.version;
                out->bytes = w.bytes;
                out->can_undo = found && w.undo_kept;
                set_str(out->updated_at, sizeof(out->updated_at), w.updated_at);
            }
            goto done;
        }
        if (rc == LUDPORT_DATA_SERVER && strcmp(d->err_code, "SAVED_DATA_VERSION_CONFLICT") == 0 &&
            round + 1 < MAX_UPDATE_ROUNDS)
            continue; /* another device saved first: read and apply again */
        goto done;
    }
    rc = set_error(d, LUDPORT_DATA_SERVER, "SAVED_DATA_VERSION_CONFLICT", "Too many saves landed in between.",
                   "Reload and try the change again.");
    goto done;
abort_changed:
    rc = player_changed(d);
done:
    wipe(auth, sizeof(auth));
    wipe(secret, sizeof(secret));
    return rc;
}

int ludport_data_undo(ludport_data *d, const char *key, int version, ludport_saved_write *out) {
    char base[160], path[PATH_BUF], esc[220], op[40], ubody[40];
    char auth[224];
    int n, rc;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    if (path_escape(key, esc, sizeof(esc)) != 0 || data_base(base, sizeof(base), &d->opt, "player") != 0 ||
        snprintf(path, sizeof(path), "%s/%s/undo", base, esc) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "The key or public key is too long.",
                         "Use a short key name and the game's public key.");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc != 0) {
        wipe(auth, sizeof(auth));
        return rc;
    }
    n = snprintf(ubody, sizeof(ubody), "{\"version\":%d}", version);
    if (n < 0 || (size_t)n >= sizeof(ubody)) {
        wipe(auth, sizeof(auth));
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The version is out of range.", "Pass the version get() or update() returned.");
    }
    rc = make_op_id(d, op);
    if (rc == 0)
        rc = api_call(d, "POST", path, ubody, (size_t)n, NULL, NULL, auth, op, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG,
                      UNREACH_DATA_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    return parse_saved_write(d, out);
}

int ludport_data_delete(ludport_data *d, const char *key, int version, int *deleted) {
    char base[160], path[PATH_BUF], esc[220], auth[224];
    int rc;
    if (deleted) *deleted = 0;
    if (!key || !*key) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "No key was given.",
                                        "Pass the key of the saved value, e.g. \"progress\".");
    if (path_escape(key, esc, sizeof(esc)) != 0 || data_base(base, sizeof(base), &d->opt, "player") != 0 ||
        snprintf(path, sizeof(path), "%s/%s?version=%d", base, esc, version) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SAVED_DATA_KEY_INVALID", "The key or public key is too long.",
                         "Use a short key name and the game's public key.");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0)
        rc = api_call(d, "DELETE", path, NULL, 0, NULL, NULL, auth, NULL, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    if (deleted) {
        const char *v = ludport_json_get(d->opt.work, "deleted");
        *deleted = v && strncmp(v, "true", 4) == 0;
    }
    return LUDPORT_DATA_OK;
}

int ludport_data_delete_all(ludport_data *d, int *deleted_count) {
    char base[160], auth[224];
    double n = 0;
    int rc;
    if (deleted_count) *deleted_count = 0;
    if (data_base(base, sizeof(base), &d->opt, "player") != 0)
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    rc = ensure_player(d, auth, sizeof(auth));
    /* Not retried: if the answer to a delete is lost, a second delete could erase progress another device saved in
     * between. One attempt; on SAVED_DATA_UNREACHABLE load first, then delete again if something is left. */
    if (rc == 0)
        rc = api_call(d, "DELETE", base, NULL, 0, NULL, NULL, auth, NULL, 1, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    if (deleted_count) {
        if (json_number(d->opt.work, "deleted", &n) == 0) *deleted_count = (int)n;
    }
    return LUDPORT_DATA_OK;
}

/* ---------- game configuration ---------- */

int ludport_data_game_get(ludport_data *d, const char *key, ludport_saved *out, char *value, size_t value_size) {
    return get_key(d, "game", key, NULL, out, value, value_size);
}

int ludport_data_game_list(ludport_data *d, char *out_json, size_t out_size) {
    char base[160];
    int rc;
    if (out_json && out_size) out_json[0] = '\0';
    if (data_base(base, sizeof(base), &d->opt, "game") != 0)
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    rc = api_call(d, "GET", base, NULL, 0, NULL, NULL, NULL, NULL, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    if (rc != 0) return rc;
    if (!out_json || strlen(d->opt.work) + 1 > out_size)
        return set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The answer did not fit in the buffer the game gave.",
                         "Give game_list() a buffer big enough for the whole configuration.");
    strcpy(out_json, d->opt.work);
    return LUDPORT_DATA_OK;
}

/* ---------- global leaderboards ---------- */

/* The leaderboard words for errors the shared calls report as saved data. */
static int board_error(ludport_data *d, int rc) {
    if (strcmp(d->err_code, "SAVED_DATA_UNREACHABLE") == 0)
        return set_error(d, rc, "LEADERBOARD_UNREACHABLE",
                         "Ludport could not be reached, so it is not known whether this score was stored.",
                         "Keep the score and send it again later: only a better score changes the leaderboard, so sending "
                         "it twice is safe.");
    if (strcmp(d->err_code, "SAVED_DATA_OFF") == 0) /* a game without leaderboards can't register players for them */
        return set_error(d, rc, "LEADERBOARDS_OFF", "Leaderboards are not open for this game.",
                         "Create a leaderboard first (dashboard, or manage_leaderboards with action: 'create').");
    return rc;
}

static int board_bad_answer(ludport_data *d) {
    return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "NODE_UNAVAILABLE", "Ludport's answer could not be read.",
                     "Try again. If it keeps happening, the server or a proxy between it and the game is broken.");
}

/* /v1/leaderboards/<public key>/<board>, or without board. */
static int board_path(ludport_data *d, const char *board, char *out, size_t out_size) {
    char pk[96], id[100];
    int n;
    if (path_escape(d->opt.public_key, pk, sizeof(pk)) != 0)
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.",
                         "Use the game's public key.");
    if (board && path_escape(board, id, sizeof(id)) != 0)
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "LEADERBOARD_NOT_FOUND", "No valid leaderboard was given.",
                         "Pass the leaderboard's id, e.g. \"high-scores\".");
    n = snprintf(out, out_size, "/v1/leaderboards/%s%s%s", pk, board ? "/" : "", board ? id : "");
    return n < (int)out_size ? 0 : board_bad_answer(d);
}

/* Writes s as the inside of a JSON string; control characters become spaces. 0, or -1 when it doesn't fit. */
static int json_escape(const char *s, char *out, size_t out_size) {
    size_t o = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (o + 3 > out_size) return -1;
        if (c == '"' || c == '\\') out[o++] = '\\';
        out[o++] = c < 0x20 ? ' ' : (char)c;
    }
    out[o] = '\0';
    return 0;
}

static int parse_standing(const char *v, ludport_standing *out) {
    double n;
    const char *f;
    memset(out, 0, sizeof(*out));
    if (!v || *v != '{' || json_number(v, "rank", &n) != 0 || json_number(v, "score", &out->score) != 0) return -1;
    out->rank = (int)n;
    f = ludport_json_get(v, "name");
    if (!f || ludport_json_as_string(f, out->name, sizeof(out->name)) != 0) out->name[0] = '\0';
    f = ludport_json_get(v, "you");
    out->is_you = f && strncmp(f, "true", 4) == 0;
    return 0;
}

int ludport_leaderboard_submit(ludport_data *d, const char *board, double score, const char *name, ludport_score *out) {
    char path[PATH_BUF], body[512], shown[420], auth[224], op[40];
    const char *v;
    double entries;
    int n, rc;
    if (out) memset(out, 0, sizeof(*out));
    if (!(score >= -1e15 && score <= 1e15)) /* false for NaN too */
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "LEADERBOARD_SCORE_INVALID", "That score is not allowed.",
                         "Send a finite number between -1e15 and 1e15; milliseconds for times.");
    if (name && json_escape(name, shown, sizeof(shown)) != 0)
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "INVALID_REQUEST", "The player's name is too long.",
                         "Use a name of at most 32 characters.");
    rc = board_path(d, board ? board : "", path, sizeof(path));
    if (rc != 0) return rc;
    strcat(path, "/scores"); /* fits: both parts are bounded well below PATH_BUF */
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0) rc = make_op_id(d, op);
    if (rc == 0) {
        n = name ? snprintf(body, sizeof(body), "{\"score\":%.17g,\"name\":\"%s\"}", score, shown)
                 : snprintf(body, sizeof(body), "{\"score\":%.17g}", score);
        rc = api_call(d, "POST", path, body, (size_t)n, NULL, NULL, auth, op, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG,
                      UNREACH_DATA_FIX);
    }
    wipe(auth, sizeof(auth));
    if (rc != 0) return board_error(d, rc);
    if (!out) return LUDPORT_DATA_OK;
    if (parse_standing(ludport_json_get(d->opt.work, "you"), &out->you) != 0) return board_bad_answer(d);
    out->you.is_you = 1;
    v = ludport_json_get(d->opt.work, "improved");
    out->improved = v && strncmp(v, "true", 4) == 0;
    if (json_number(d->opt.work, "entries", &entries) == 0) out->entries = (int)entries;
    return LUDPORT_DATA_OK;
}

int ludport_leaderboard_top(ludport_data *d, const char *board, int limit, int offset, ludport_standing *rows,
                            int *count, ludport_standing *you) {
    char path[PATH_BUF], auth[224];
    const char *p;
    size_t used;
    int rc, n = 0, known;
    if (count) *count = 0;
    if (you) memset(you, 0, sizeof(*you));
    rc = board_path(d, board ? board : "", path, sizeof(path));
    if (rc != 0) return rc;
    used = strlen(path);
    snprintf(path + used, sizeof(path) - used, "?limit=%d&offset=%d", limit, offset);
    /* Looking needs no player: a device without one, or whose Memory Stick can't be read now, just gets the list. */
    known = ensure_loaded(d) == 0 && d->player_id[0];
    if (known) snprintf(auth, sizeof(auth), "Player %s:%s", d->player_id, d->player_secret);
    rc = api_call(d, "GET", path, NULL, 0, NULL, NULL, known ? auth : NULL, NULL, MAX_ATTEMPTS, 250, 0,
                  UNREACH_DATA_MSG, UNREACH_DATA_FIX);
    if (known) wipe(auth, sizeof(auth));
    if (rc != 0) return board_error(d, rc);
    p = ludport_json_get(d->opt.work, "top");
    if (!p || *p != '[') return board_bad_answer(d);
    for (p++; rows && n < limit;) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t') p++;
        if (*p != '{') break;
        if (parse_standing(p, &rows[n]) != 0) return board_bad_answer(d);
        n++;
        p = ludport_json_skip(p); /* never NULL: api_call checked the whole answer */
        if (!p) return board_bad_answer(d);
    }
    if (count) *count = n;
    if (you) {
        p = ludport_json_get(d->opt.work, "you");
        if (p && *p == '{') {
            if (parse_standing(p, you) != 0) return board_bad_answer(d);
            you->is_you = 1;
        }
    }
    return LUDPORT_DATA_OK;
}

int ludport_leaderboard_remove_mine(ludport_data *d, int *removed) {
    char path[PATH_BUF], auth[224];
    double n = 0;
    int rc;
    if (removed) *removed = 0;
    rc = board_path(d, NULL, path, sizeof(path));
    if (rc == 0) rc = ensure_loaded(d);
    if (rc != 0) return rc;
    if (!d->player_id[0]) return LUDPORT_DATA_OK; /* no player, no scores */
    strcat(path, "/player");
    snprintf(auth, sizeof(auth), "Player %s:%s", d->player_id, d->player_secret);
    rc = api_call(d, "DELETE", path, NULL, 0, NULL, NULL, auth, NULL, MAX_ATTEMPTS, 250, 0, UNREACH_DATA_MSG,
                  UNREACH_DATA_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return board_error(d, rc);
    if (removed && json_number(d->opt.work, "removed", &n) == 0) *removed = (int)n;
    return LUDPORT_DATA_OK;
}

/* ---------- identity: codes and devices ---------- */

static int valid_code(const char *code) {
    size_t n = 0;
    if (!code || !code[0]) return 0;
    for (; code[n]; n++) {
        unsigned char c = (unsigned char)code[n];
        if (!(isalnum(c) || c == '-')) return 0;
        if (n >= CODE_MAX) return 0;
    }
    return 1;
}

static int bad_code(ludport_data *d) {
    return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "PLAYER_CODE_INVALID", "That is not a valid code.",
                     "Type the code exactly as shown: letters, digits and the dash.");
}

static int identity_base(ludport_data *d, char *out, size_t out_size) {
    char pk[96];
    if (path_escape(d->opt.public_key, pk, sizeof(pk)) != 0) return -1;
    return snprintf(out, out_size, "/v1/data/%s/identity", pk) < (int)out_size ? 0 : -1;
}

int ludport_data_move_code(ludport_data *d, char *code, size_t code_size, char *expires_at, size_t expires_size) {
    char base[160], path[PATH_BUF], auth[224];
    const char *v;
    int rc;
    if (code && code_size) code[0] = '\0';
    if (expires_at && expires_size) expires_at[0] = '\0';
    if (!code || code_size < 12) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The code buffer is too small.", "Give it at least 12 bytes.");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0 && (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/move-code", base) >= (int)sizeof(path)))
        rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (rc == 0)
        rc = api_call(d, "POST", path, NULL, 0, NULL, NULL, auth, NULL, 1, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    v = ludport_json_get(d->opt.work, "code");
    if (!v || ludport_json_as_string(v, code, code_size) != 0 || !code[0])
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "NODE_UNAVAILABLE", "Ludport did not answer with a code.", "Try again in a moment.");
    if (expires_at && expires_size) {
        v = ludport_json_get(d->opt.work, "expiresAt");
        if (v) ludport_json_as_string(v, expires_at, expires_size);
    }
    return LUDPORT_DATA_OK;
}

int ludport_data_recovery_code(ludport_data *d, char *code, size_t code_size) {
    char base[160], path[PATH_BUF], auth[224];
    const char *v;
    int rc;
    if (code && code_size) code[0] = '\0';
    if (!code || code_size < 32) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The recovery code buffer is too small.", "Give it at least 64 bytes.");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0 && (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/recovery-code", base) >= (int)sizeof(path)))
        rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (rc == 0)
        rc = api_call(d, "POST", path, NULL, 0, NULL, NULL, auth, NULL, 1, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    v = ludport_json_get(d->opt.work, "recoveryCode");
    if (!v || ludport_json_as_string(v, code, code_size) != 0 || !code[0])
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "NODE_UNAVAILABLE", "Ludport did not answer with a recovery code.", "Try again in a moment.");
    return LUDPORT_DATA_OK;
}

int ludport_data_confirm_recovery_code(ludport_data *d, const char *code) {
    char base[160], path[PATH_BUF], auth[224], cbody[96];
    int n, rc;
    if (!valid_code(code)) return bad_code(d);
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0 && (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/recovery-code/confirm", base) >= (int)sizeof(path)))
        rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (rc == 0) {
        n = snprintf(cbody, sizeof(cbody), "{\"recoveryCode\":\"%s\"}", code);
        if (n < 0 || (size_t)n >= sizeof(cbody))
            rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "That code is too long.", "Type the code exactly as shown.");
        else
            rc = api_call(d, "POST", path, cbody, (size_t)n, NULL, NULL, auth, NULL, IDENTITY_RETRY_ATTEMPTS, 300, 0, UNREACH_ID_MSG,
                          UNREACH_ID_FIX);
    }
    wipe(auth, sizeof(auth));
    return rc;
}

/* Stores the new player credentials verified; keeps the old identity everywhere if it fails. Returns 0 or an error. */
static int become_player(ludport_data *d, const char *new_id, const char *new_secret) {
    char repl[300];
    if (!d->opt.player_file) return credentials_not_saved(d);
    if (d->player_id[0] && strcmp(d->player_id, new_id) != 0) {
        /* Keep the old credentials before the new ones overwrite them, like the native libraries' .replaced entry. */
        if (snprintf(repl, sizeof(repl), "%s.replaced", d->opt.player_file) >= (int)sizeof(repl) ||
            ludport_store_write_player(repl, d->opt.public_key, d->player_id, d->player_secret) != 0)
            return credentials_not_saved(d);
    }
    if (ludport_store_write_player(d->opt.player_file, d->opt.public_key, new_id, new_secret) != 0)
        return credentials_not_saved(d);
    set_str(d->player_id, sizeof(d->player_id), new_id);
    set_str(d->player_secret, sizeof(d->player_secret), new_secret);
    d->loaded = 1;
    d->persisted = 1;
    return 0;
}

static int complete_recovery(ludport_data *d, char *recovery_code, size_t code_size) {
    char base[160], path[PATH_BUF], auth[224], body[128], code[64];
    const char *v;
    int n, rc;
    if (code_size && recovery_code) recovery_code[0] = '\0';
    rc = ensure_loaded(d);
    if (rc != 0) return rc;
    if (!d->player_id[0]) return 0; /* no player to complete with: nothing was resumed */
    if (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/redeem/complete", base) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    snprintf(auth, sizeof(auth), "Player %s:%s", d->player_id, d->player_secret);
    n = snprintf(body, sizeof(body), "{\"requestId\":\"%s\"}", d->pending_id);
    if (n < 0 || (size_t)n >= sizeof(body)) {
        wipe(auth, sizeof(auth));
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The pending redemption record is invalid.", "Type the code again.");
    }
    rc = api_call(d, "POST", path, body, (size_t)n, NULL, NULL, auth, NULL, IDENTITY_RETRY_ATTEMPTS, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    v = ludport_json_get(d->opt.work, "recoveryCode");
    if (!v || ludport_json_as_string(v, code, sizeof(code)) != 0 || !code[0])
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "NODE_UNAVAILABLE", "Ludport did not answer with the new recovery code.", "Try again in a moment.");
    if (recovery_code && code_size) set_str(recovery_code, code_size, code);
    clear_pending(d);
    return LUDPORT_DATA_OK;
}

int ludport_data_redeem(ludport_data *d, const char *code, ludport_redeemed *out) {
    char base[160], path[PATH_BUF], body[256], id[80], rnd[40];
    const char *v, *kind, *p, *new_id, *new_secret;
    char got_id[48], got_secret[160], prev_id[48], kind_buf[16] = "";
    int rc, complete_required = 0, is_recovery;
    if (out) memset(out, 0, sizeof(*out));
    /* Completion spends a recovery code and only stored-and-verified credentials make that safe: without a player
     * file (developer-managed credentials) redemption is refused before anything is sent. */
    if (!d->opt.player_file)
        return set_error(d, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_REQUIRED",
                         "This client can't complete a code redemption: it has no player file to keep the new credentials.",
                         "Set player_file in ludport_data_options (the game's Memory Stick file) so the new player is "
                         "kept, or redeem codes without this client. The code was not used.");
    if (!valid_code(code)) return bad_code(d);
    rc = ensure_loaded(d);
    if (rc != 0) return rc;
    prev_id[0] = '\0';
    rc = load_pending(d);
    if (rc != 0) return rc;
    if (d->pending_id[0]) {
        set_str(id, sizeof(id), d->pending_id);
    } else {
        int se = ludport_secure_init();
        if (se != LUDPORT_SECURE_OK)
            return set_error(d, se == LUDPORT_SECURE_NO_MEMORY ? LUDPORT_DATA_NO_MEMORY : LUDPORT_DATA_UNREACHABLE,
                             ludport_secure_error_code(se), ludport_secure_error_message(se), ludport_secure_error_fix(se));
        if (random_hex(rnd, sizeof(rnd), 16) != 0)
            return set_error(d, LUDPORT_DATA_UNREACHABLE, "SECURE_NO_RANDOMNESS", "The device could not make the random request id a redemption needs.", "Restart the game and try again.");
        id[0] = 'r'; id[1] = '_';
        memcpy(id + 2, rnd, 33);
        /* Saved before anything is sent: typing the code again resumes the same redemption after a lost answer. */
        rc = write_pending(d, id, 0);
        if (rc != 0) return rc;
    }
    if (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/redeem", base) >= (int)sizeof(path))
        return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    snprintf(body, sizeof(body), "{\"code\":\"%s\",\"requestId\":\"%s\"}", code, id);
    rc = api_call(d, "POST", path, body, strlen(body), NULL, NULL, NULL, NULL, IDENTITY_RETRY_ATTEMPTS, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    if (rc != 0) return rc;
    kind = ludport_json_get(d->opt.work, "kind");
    p = ludport_json_get(d->opt.work, "player");
    new_id = p ? ludport_json_get(p, "id") : NULL;
    new_secret = p ? ludport_json_get(p, "secret") : NULL;
    if (!kind || ludport_json_as_string(kind, kind_buf, sizeof(kind_buf)) != 0 || !new_id || !new_secret ||
        ludport_json_as_string(new_id, got_id, sizeof(got_id)) != 0 || !got_id[0] ||
        ludport_json_as_string(new_secret, got_secret, sizeof(got_secret)) != 0 || !got_secret[0]) {
        wipe(got_secret, sizeof(got_secret));
        return set_error(d, LUDPORT_DATA_BAD_RESPONSE, "SAVED_DATA_BAD_RESPONSE", "Ludport did not answer with the new player.", "Try again in a moment.");
    }
    is_recovery = strcmp(kind_buf, "recovery") == 0;
    v = ludport_json_get(d->opt.work, "completeRequired");
    complete_required = v && strncmp(v, "true", 4) == 0;
    if (d->player_id[0]) set_str(prev_id, sizeof(prev_id), d->player_id);
    /* Verified storage of the new credentials comes first; on failure the old identity and pending step stay. */
    rc = become_player(d, got_id, got_secret);
    if (rc != 0) {
        wipe(got_secret, sizeof(got_secret));
        return rc;
    }
    if (complete_required) {
        char new_code[64] = "";
        /* The step that spends the recovery code is recorded before it is taken, so a power cut can resume it. */
        rc = write_pending(d, id, 1);
        if (rc != 0) {
            rc = credentials_not_saved(d);
            wipe(got_secret, sizeof(got_secret));
            return rc;
        }
        rc = complete_recovery(d, new_code, sizeof(new_code));
        if (rc != 0) {
            wipe(got_secret, sizeof(got_secret));
            return rc;
        }
        if (out) {
            out->is_recovery = 1;
            out->has_recovery_code = 1;
            set_str(out->recovery_code, sizeof(out->recovery_code), new_code);
        }
    } else if (out) {
        out->is_recovery = is_recovery;
    }
    if (out && prev_id[0] && strcmp(prev_id, got_id) != 0) {
        out->has_previous = 1;
        set_str(out->previous_id, sizeof(out->previous_id), prev_id);
    }
    clear_pending(d);
    wipe(got_secret, sizeof(got_secret));
    return LUDPORT_DATA_OK;
}

int ludport_data_resume(ludport_data *d, char *recovery_code, size_t recovery_code_size) {
    int rc;
    if (recovery_code && recovery_code_size) recovery_code[0] = '\0';
    if (!d->opt.player_file) return 0;
    rc = ensure_loaded(d);
    if (rc != 0) return rc;
    rc = load_pending(d);
    if (rc != 0) return rc;
    if (!d->pending_saved || !d->pending_id[0] || !d->player_id[0]) return 0;
    rc = complete_recovery(d, recovery_code, recovery_code_size);
    if (rc != 0) return rc;
    return 1;
}

int ludport_data_devices(ludport_data *d, char *out_json, size_t out_size) {
    char base[160], path[PATH_BUF], auth[224];
    int rc;
    if (out_json && out_size) out_json[0] = '\0';
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0 && (identity_base(d, base, sizeof(base)) != 0 || snprintf(path, sizeof(path), "%s/devices", base) >= (int)sizeof(path)))
        rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's public key is too long.", "Use the game's public key.");
    if (rc == 0) rc = api_call(d, "GET", path, NULL, 0, NULL, NULL, auth, NULL, 1, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    if (!out_json || strlen(d->opt.work) + 1 > out_size)
        return set_error(d, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "The answer did not fit in the buffer the game gave.",
                         "Give devices() a bigger buffer (up to 10 devices fit in 2 KB).");
    strcpy(out_json, d->opt.work);
    return LUDPORT_DATA_OK;
}

int ludport_data_revoke_device(ludport_data *d, const char *device_id) {
    char base[160], path[PATH_BUF], esc[200], auth[224];
    const char *v;
    int rc, current = 0;
    if (!device_id || !*device_id || strlen(device_id) > 64) return set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "No valid device id was given.", "Pass an id from ludport_data_devices(), or \"original\".");
    rc = ensure_player(d, auth, sizeof(auth));
    if (rc == 0) {
        if (path_escape(device_id, esc, sizeof(esc)) != 0 || identity_base(d, base, sizeof(base)) != 0 ||
            snprintf(path, sizeof(path), "%s/devices/%s", base, esc) >= (int)sizeof(path))
            rc = set_error(d, LUDPORT_DATA_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The device id is too long.", "Pass an id from ludport_data_devices().");
    }
    if (rc == 0) rc = api_call(d, "DELETE", path, NULL, 0, NULL, NULL, auth, NULL, 1, 300, 0, UNREACH_ID_MSG, UNREACH_ID_FIX);
    wipe(auth, sizeof(auth));
    if (rc != 0) return rc;
    v = ludport_json_get(d->opt.work, "current");
    current = v && strncmp(v, "true", 4) == 0;
    if (current) {
        /* This device removed itself: forget the player here (the file is gone; the old copy stays in .replaced). */
        if (d->opt.player_file) ludport_store_remove(d->opt.player_file);
        wipe(d->player_id, sizeof(d->player_id));
        wipe(d->player_secret, sizeof(d->player_secret));
        d->loaded = 1;
        d->persisted = 1;
        clear_pending(d);
    }
    return LUDPORT_DATA_OK;
}

/* ---------- error accessors ---------- */

const char *ludport_data_error_code(const ludport_data *d) { return d->err_code; }
const char *ludport_data_error_message(const ludport_data *d) { return d->err_message; }
const char *ludport_data_error_fix(const ludport_data *d) { return d->err_fix; }
int ludport_data_error_current_version(const ludport_data *d) { return d->err_current_version; }
const char *ludport_data_error_limit(const ludport_data *d) { return d->err_limit; }
double ludport_data_error_retry_after(const ludport_data *d) { return d->err_retry_after; }

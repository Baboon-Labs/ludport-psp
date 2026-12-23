/*
 * Ludport C client (see LICENSE): private saved data, game configuration, leaderboards and player codes. Built on the secure connection
 * (ludport_secure.h): every call is HTTPS straight to Ludport, TLS 1.3 only, strict certificate checks, no plain HTTP
 * path. Like the JS, Swift and Android libraries it saves a player's progress across rooms, servers and launches,
 * reads the creator's game configuration, and moves a player between devices with short codes.
 *
 *   static ludport_data d;             // about 1.4 KB, no heap of its own
 *   static char work[4096];            // one request and one answer at a time (bigger for big values or list())
 *   ludport_data_options o;
 *   ludport_data_options_init(&o);
 *   o.public_key = "pk_...";
 *   o.player_file = "ludport_player.txt";   // same file ludport_secure_connect uses: one player for play and saves
 *   o.work = work; o.work_size = sizeof(work);
 *   if (ludport_data_init(&d, &o) != 0) show(ludport_data_error_message(&d), ludport_data_error_fix(&d));
 *
 *   ludport_saved s; char value[256]; char next[256];
 *   int rc = ludport_data_update(&d, "progress", add_level, NULL, value, sizeof(value), next, sizeof(next), &s);
 *   if (rc == LUDPORT_DATA_OK) saved_ok(s.version); else show_error(&d);
 *
 * What it guarantees:
 * - TLS 1.3 only with the library's built-in roots (or ca_pem for a local test server). A saved player's secret and
 *   every code travel only inside that connection. There is no plaintext path for any call here.
 * - Credentials are saved and verified before they are used: a failed read never becomes a new player
 *   (PLAYER_STORAGE_UNAVAILABLE / PLAYER_STORAGE_UNREADABLE), and a recovery is only completed once the new
 *   credentials are stored and verified (PLAYER_CREDENTIALS_NOT_SAVED keeps the old identity and the pending step).
 * - One logical operation runs as one player: update() and every retry keep the credentials it started with and stop
 *   with PLAYER_CHANGED if the device's player changed meanwhile.
 * - Writes carry an operation id (Idempotency-Key) and retry with it, so a save whose answer was lost is answered
 *   again instead of stored twice. deleteAll() is NOT retried automatically (a second delete could erase progress
 *   another device saved in between): on SAVED_DATA_UNREACHABLE load first, then delete again if needed.
 * - The server's limits are respected and its errors shown as they are; nothing here duplicates them as hard limits.
 *
 * Storage on a PSP (see DATA.md): the player file is plain text on the Memory Stick, written safely (temp file,
 * read-back check, swap). It is NOT encrypted and has no hardware protection: anyone who copies the Memory Stick can
 * act as the player until that device is removed with a recovery code from another device.
 */
#ifndef LUDPORT_DATA_H
#define LUDPORT_DATA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_DATA_DEFAULT_HOST "api.ludport.com"
#define LUDPORT_DATA_DEFAULT_PORT 443
#define LUDPORT_DATA_DEFAULT_TIMEOUT_MS 10000

enum {
    LUDPORT_DATA_OK = 0,
    LUDPORT_DATA_MISSING = 1,        /* get: nothing is saved under this key (not an error) */
    LUDPORT_DATA_BAD_OPTIONS = -40,  /* missing public_key, host or work buffer, or invalid key/value/code input */
    LUDPORT_DATA_NO_MEMORY = -41,    /* the TLS layer could not get memory */
    LUDPORT_DATA_UNREACHABLE = -42,  /* no answer after retrying; a write's outcome is unknown; see error_code */
    LUDPORT_DATA_TOO_LARGE = -43,    /* an answer (or the value) did not fit the buffer the game gave */
    LUDPORT_DATA_BAD_RESPONSE = -44, /* Ludport's answer could not be read (server bug or proxy) */
    LUDPORT_DATA_STORAGE = -45,      /* the player file could not be read or written; see error_code */
    LUDPORT_DATA_SERVER = -46,       /* Ludport refused: error_code, message and fix are the server's */
    LUDPORT_DATA_ABORTED = -47,      /* the change callback in update() returned non-zero: nothing was saved */
    LUDPORT_DATA_PLAYER_CHANGED = -48 /* the device's player changed mid-save: nothing was written */
};

typedef struct {
    const char *public_key; /* the game's public key, pk_... (required) */
    const char *host;       /* API server name; NULL: api.ludport.com. The certificate must match it. */
    unsigned short port;    /* NULL/0: 443 */
    const char *ca_pem;     /* PEM roots to trust instead of the built-in ones (local test server); NULL: built-in */
    /* File that keeps this device's player: the same format and path as ludport_secure_options.player_file, so the
     * player who joined a room is the player whose data is loaded and saved. NULL: no store (identity lives only in
     * memory, and code redemption is refused with PLAYER_STORAGE_REQUIRED). On a PSP use a path next to EBOOT.PBP. */
    const char *player_file;
    int timeout_ms;    /* one HTTP attempt; 0: 10000 */
    char *work;        /* buffer for one request body and its answer (required): 2 to 4 KB for small saves, about */
    size_t work_size;  /* 20 KB to save values near the 16 KB limit, about 72 KB for list() of a full player */
    /* Called at least every 100 ms while a call waits to try again (backoff after a lost answer, a server's
     * Retry-After), on the thread that called. Poll the game's room here (ludport_poll) so a slow or failing Ludport
     * API never leaves the room connection silent: the game server drops a connection after 60 s without traffic.
     * Never call ludport_data functions from it. NULL: the call just sleeps. */
    void (*on_wait)(void *user);
    void *wait_user;
    /* Most HTTP attempts for one call; 0: 5. A background save can use 1 or 2, so a Ludport outage costs it at most
     * one or two timeout_ms before it reports SAVED_DATA_UNREACHABLE (nothing assumed saved; save again later). */
    int max_attempts;
} ludport_data_options;

/* A stored value's details (the value JSON text itself goes in the game's buffer). */
typedef struct {
    int version;         /* pass this back with set(), undo() or delete() */
    int bytes;
    int can_undo;        /* 1 when undo() would bring back the previous version */
    char updated_at[32]; /* when Ludport last wrote it (ISO 8601, may be empty) */
} ludport_saved;

/* What a save, undo or set answered. */
typedef struct {
    int version;
    int bytes;
    int undo_kept; /* 0 when Ludport kept no undo copy (undoKept:false at a storage limit), 1 otherwise */
    int replayed;  /* 1 when this repeats a save whose answer was lost and which was already stored */
    char updated_at[32];
} ludport_saved_write;

/* Called by update() with the stored value (NULL for a new player) and where to write the new value. Return 0 to save
 * it, or non-zero to stop without saving (the call returns LUDPORT_DATA_ABORTED). */
typedef int (*ludport_data_change)(const char *current_json, char *next_json, size_t next_size, void *user);

/* What redeem() answered. */
typedef struct {
    int is_recovery;        /* 1: a recovery code was used (two steps), 0: a move code */
    int has_recovery_code;  /* 1: recovery_code holds the player's new code; show it and ask them to keep it */
    int has_previous;       /* 1: this device was another player before; previous_id holds it (kept in .replaced) */
    char recovery_code[64];
    char previous_id[48];
} ludport_redeemed;

typedef struct ludport_data {
    /* private: set by ludport_data_init and the calls below; do not change these fields directly */
    ludport_data_options opt;
    char public_key[80];  /* copies of the options' strings, so the caller may reuse its buffers */
    char host[128];
    char player_file[280];
    char player_id[48];
    char player_secret[160];
    int loaded;       /* the store has been read once (or there is no store) */
    int persisted;    /* player_id/player_secret are verified in the store (or there is no store) */
    char pending_id[80]; /* the unfinished redemption's request id (never the code) */
    int pending_loaded;
    int pending_saved; /* the new player was stored; only completion is left */
    char err_code[48];
    char err_message[144];
    char err_fix[288];
    char err_limit[16];
    int err_current_version;
    double err_retry_after;
    int err_status;
} ludport_data;

/* Sets the defaults: host api.ludport.com, port 443, timeout 10000. Then set public_key, work and work_size (and
 * player_file for identity that survives restarts). */
void ludport_data_options_init(ludport_data_options *o);

/* Copies the options (public_key, host and player_file are copied into the struct, so the caller's strings may be
 * reused; ca_pem and the work buffer are used as given and must stay valid). 0, or LUDPORT_DATA_BAD_OPTIONS. Does no
 * I/O: the store is read on the first call (or with ludport_data_ready). */
int ludport_data_init(ludport_data *d, const ludport_data_options *o);

/* Wipes the secrets held in memory (the player file stays). Call it before freeing or reusing the struct. */
void ludport_data_clear(ludport_data *d);

/* This device's player id ("p_..."), or "" when there is none yet (or the store could not be read). */
const char *ludport_data_player_id(const ludport_data *d);

/* Loads the saved player or registers a new one now (for a title screen's "Loading..."). 0 or an error. */
int ludport_data_ready(ludport_data *d);

/* ---- The player's own saved data (private to the player) ---- */

/* Reads key. LUDPORT_DATA_OK with out filled and the value JSON text copied into value; LUDPORT_DATA_MISSING when
 * nothing is stored; or an error. */
int ludport_data_get(ludport_data *d, const char *key, ludport_saved *out, char *value, size_t value_size);
/* Copies all of this player's entries JSON (an array, see DATA.md) into out_json. Give it enough room for every
 * value: the work buffer must also hold the whole answer. */
int ludport_data_list(ludport_data *d, char *out_json, size_t out_size);
/* Saves value_json (a JSON value, e.g. "{\"level\":3}") in place of version (0 for a new key). On a version
 * mismatch: SAVED_DATA_VERSION_CONFLICT and ludport_data_error_current_version(). Prefer update(). */
int ludport_data_set(ludport_data *d, const char *key, const char *value_json, int version, ludport_saved_write *out);
/* Reads key, calls change(current_json, next_json, next_size, user) and saves what it wrote. If another device
 * saved first it reads again and calls change again. The whole operation runs as the player the device had when it
 * started; if the player changed meanwhile nothing is written and PLAYER_CHANGED is set. out->can_undo is 1 only
 * when Ludport kept the previous version. The saved value's JSON text is left in next_buf. */
int ludport_data_update(ludport_data *d, const char *key, ludport_data_change change, void *user, char *value_buf,
                        size_t value_size, char *next_buf, size_t next_size, ludport_saved *out);
/* Goes back to the previous version (once: undo again to return). version is the current one. */
int ludport_data_undo(ludport_data *d, const char *key, int version, ludport_saved_write *out);
/* Deletes key and its previous version. deleted is set to 1, or 0 when the key was already gone. */
int ludport_data_delete(ludport_data *d, const char *key, int version, int *deleted);
/* Deletes all of this player's saved data in this game. NOT retried automatically (see the header comment). */
int ludport_data_delete_all(ludport_data *d, int *deleted_count);

/* ---- The creator's game configuration (public; no player needed) ---- */

int ludport_data_game_get(ludport_data *d, const char *key, ludport_saved *out, char *value, size_t value_size);
int ludport_data_game_list(ludport_data *d, char *out_json, size_t out_size);

/* ---- Global leaderboards (no room and no saved data needed; create one first in the dashboard or by MCP) ----
 *
 * One ranking for the whole game, across rooms, servers and regions. Send a score when a run or match ends, never
 * while playing: like every call here it blocks for a TLS handshake. Scores come from the player's device, so they
 * are fine for casual games but not cheat-proof. */

typedef struct {
    int rank;       /* 1 is the best; 0: this player has no score */
    int is_you;     /* 1 for this device's player */
    double score;   /* milliseconds on a "time" leaderboard */
    char name[132]; /* UTF-8, at most 32 characters, written by a player */
} ludport_standing;

typedef struct {
    int improved;         /* 1 when this is the player's new best; a score that isn't better changes nothing */
    int entries;          /* players on the leaderboard */
    ludport_standing you; /* the player's best and rank now */
} ludport_score;

/* Sends a score to board (its id, e.g. "high-scores"). name is what everyone sees; NULL keeps the player's name.
 * Registers a player if this device has none. Retried safely: only a better score is ever stored. When Ludport can't
 * be reached (LEADERBOARD_UNREACHABLE) keep the score and send it again later. out may be NULL. */
int ludport_leaderboard_submit(ludport_data *d, const char *board, double score, const char *name, ludport_score *out);
/* The best scores from place offset+1 on: fills up to limit rows (at most 100; 10 need a 4 KB work buffer) and sets
 * count. you gets this player's own place, also outside the rows (rank 0 without a score). Registers no player.
 * rows, count and you may be NULL. */
int ludport_leaderboard_top(ludport_data *d, const char *board, int limit, int offset, ludport_standing *rows,
                            int *count, ludport_standing *you);
/* Removes this player's scores from every leaderboard of the game. removed gets how many. */
int ludport_leaderboard_remove_mine(ludport_data *d, int *removed);

/* ---- Another device: move and recovery codes (games with saved data or a leaderboard) ---- */

/* A short single-use code for this player to type on the new device within 15 minutes ("ABCD-EFGH"). */
int ludport_data_move_code(ludport_data *d, char *code, size_t code_size, char *expires_at, size_t expires_size);
/* A new recovery code (ABCD-EFGH-JKLM), shown once. Ask the player to keep it off this device, then confirm it. */
int ludport_data_recovery_code(ludport_data *d, char *code, size_t code_size);
/* The player saved the new recovery code: it replaces the earlier one. */
int ludport_data_confirm_recovery_code(ludport_data *d, const char *code);
/* Makes this device the player a move or recovery code belongs to. Needs a player file (PLAYER_STORAGE_REQUIRED
 * otherwise: the new credentials could not be kept). A recovery code completes only after the new credentials are
 * stored and verified; a lost answer resumes with the same code typed again or with ludport_data_resume(). */
int ludport_data_redeem(ludport_data *d, const char *code, ludport_redeemed *out);
/* Finishes a recovery that stopped after the new player was stored (a power cut, a lost answer). Returns 1 and the
 * player's new recovery code when one was waiting, 0 when none was, or an error. Safe to call at every start. */
int ludport_data_resume(ludport_data *d, char *recovery_code, size_t recovery_code_size);
/* Copies the device list JSON ({"devices":[...],"hasRecoveryCode":bool}, see DATA.md) into out_json. */
int ludport_data_devices(ludport_data *d, char *out_json, size_t out_size);
/* Removes a device: it can no longer load or save this player's data. Removing this device forgets the player
 * here. Refused (PLAYER_LAST_DEVICE) for the player's only device when there is no recovery code. */
int ludport_data_revoke_device(ludport_data *d, const char *device_id);

/* ---- The last error, ready to show the player. Never NULL. ---- */
const char *ludport_data_error_code(const ludport_data *d);
const char *ludport_data_error_message(const ludport_data *d);
const char *ludport_data_error_fix(const ludport_data *d);
/* SAVED_DATA_VERSION_CONFLICT: the version now stored (-1 when not a conflict). */
int ludport_data_error_current_version(const ludport_data *d);
/* SAVED_DATA_RATE_LIMITED / SAVED_DATA_LIMIT_REACHED: details.limit ("player", "game", ...) or "". */
const char *ludport_data_error_limit(const ludport_data *d);
/* Seconds the server asked to wait before trying again, or 0. */
double ludport_data_error_retry_after(const ludport_data *d);

#ifdef __cplusplus
}
#endif

#endif

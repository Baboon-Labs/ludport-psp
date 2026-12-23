/*
 * Scripted saved-data scenarios for the C client, run against a mock HTTPS server by tests/native-devices/psp-data/run.ts.
 * Each invocation runs one scenario: test_data_net <scenario> <port> <ca.pem> <workdir>. It prints "ok <check>" or
 * "FAIL <scenario>: <check>" lines and exits non-zero when a check failed. The Node harness also checks the requests
 * the mock received (retry counts, operation ids, Authorization headers, request ids).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ludport_data.h"
#include "ludport_json.h"
#include "ludport_store.h"

static const char *scenario;
static int failures = 0;
static char workbuf[16384];
static char ca_pem[8192];

#define EXPECT(cond, what)                             \
    do {                                               \
        if (cond)                                      \
            printf("ok %s\n", what);                   \
        else {                                         \
            printf("FAIL %s: %s\n", scenario, what);   \
            failures++;                                \
        }                                              \
    } while (0)

static void fail(const char *what, int rc, ludport_data *d) {
    printf("FAIL %s: %s (rc %d, %s: %s)\n", scenario, what, rc, ludport_data_error_code(d),
           ludport_data_error_message(d));
    failures++;
}

static void expect_ok(ludport_data *d, int rc, const char *what) {
    if (rc == LUDPORT_DATA_OK) printf("ok %s\n", what);
    else fail(what, rc, d);
}

static void expect_missing(ludport_data *d, int rc, const char *what) {
    if (rc == LUDPORT_DATA_MISSING) printf("ok %s\n", what);
    else fail(what, rc, d);
}

static void expect_error(ludport_data *d, int rc, int want_rc, const char *want_code, const char *what) {
    if (rc == want_rc && strcmp(ludport_data_error_code(d), want_code) == 0) {
        printf("ok %s\n", what);
        return;
    }
    printf("FAIL %s: %s (rc %d, want %d; code %s, want %s)\n", scenario, what, rc, want_rc, ludport_data_error_code(d),
           want_code);
    failures++;
}

static int load_ca(const char *path) {
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return -1;
    n = fread(ca_pem, 1, sizeof(ca_pem) - 1, f);
    fclose(f);
    ca_pem[n] = '\0';
    return n > 0 ? 0 : -1;
}

static void player_path(char *out, size_t n, const char *workdir) {
    snprintf(out, n, "%s/player.txt", workdir);
}

static void pending_path(char *out, size_t n, const char *workdir) {
    char p[280];
    player_path(p, sizeof(p), workdir);
    snprintf(out, n, "%s.redeem", p);
}

static int setup(ludport_data *d, const char *workdir, int port, size_t work_size) {
    ludport_data_options o;
    char pk[80], pfile[300];
    ludport_data_options_init(&o);
    snprintf(pk, sizeof(pk), "pk_%s", scenario);
    player_path(pfile, sizeof(pfile), workdir);
    o.public_key = pk;
    o.host = "localhost";
    o.port = (unsigned short)port;
    o.ca_pem = ca_pem;
    o.player_file = pfile;
    o.timeout_ms = 4000;
    o.work = workbuf;
    o.work_size = work_size;
    return ludport_data_init(d, &o);
}

static int seed_player(const char *workdir, const char *pk, const char *id, const char *secret) {
    char pfile[300];
    player_path(pfile, sizeof(pfile), workdir);
    return ludport_store_write_player(pfile, pk, id, secret);
}

/* update() callbacks */
/* on_wait: counts calls and the longest gap between them (the room would be polled there). */
static int wait_calls = 0;
static long wait_max_gap_ms = 0, wait_last_ms = -1;
static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}
static void count_wait(void *user) {
    long t = now_ms();
    (void)user;
    if (wait_last_ms >= 0 && t - wait_last_ms > wait_max_gap_ms) wait_max_gap_ms = t - wait_last_ms;
    wait_last_ms = t;
    wait_calls++;
}

static int inc_n(const char *current, char *next, size_t next_size, void *user) {
    double n = 0;
    const char *v = current ? ludport_json_get(current, "n") : NULL;
    (void)user;
    if (v) ludport_json_as_number(v, &n);
    snprintf(next, next_size, "{\"n\":%d}", (int)n + 1);
    return 0;
}

static int abort_change(const char *current, char *next, size_t next_size, void *user) {
    (void)current;
    (void)next;
    (void)next_size;
    (void)user;
    return 7;
}

static int redeem_inside_change(const char *current, char *next, size_t next_size, void *user) {
    ludport_redeemed r;
    ludport_data *d = (ludport_data *)user;
    (void)current;
    if (ludport_data_redeem(d, "ABCD-EFGH", &r) != LUDPORT_DATA_OK) return 9;
    snprintf(next, next_size, "{\"x\":1}");
    return 0;
}

int main(int argc, char **argv) {
    ludport_data d;
    ludport_saved s;
    ludport_saved_write w;
    ludport_redeemed r;
    char value[256], next[256], out[4096], pfile[300], pend[340], pk[80];
    int rc, port, deleted = 0;

    if (argc < 5) {
        fprintf(stderr, "usage: test_data_net <scenario> <port> <ca.pem> <workdir>\n");
        return 2;
    }
    scenario = argv[1];
    port = atoi(argv[2]);
    if (load_ca(argv[3]) != 0) {
        fprintf(stderr, "test_data_net: cannot read %s\n", argv[3]);
        return 2;
    }
    player_path(pfile, sizeof(pfile), argv[4]);
    pending_path(pend, sizeof(pend), argv[4]);
    snprintf(pk, sizeof(pk), "pk_%s", scenario);
    value[0] = next[0] = out[0] = '\0';

    if (strcmp(scenario, "retry_write") == 0) {
        expect_ok(&d, setup(&d, argv[4], port, sizeof(workbuf)), "init");
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_ok(&d, rc, "set succeeds on the retry");
        EXPECT(w.version == 1, "version from the retry's answer");
        EXPECT(w.replayed == 0 && w.undo_kept == 1, "flags default when absent");
    } else if (strcmp(scenario, "replayed") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 3, &w);
        expect_ok(&d, rc, "set");
        EXPECT(w.version == 4 && w.replayed == 1 && w.bytes == 7, "replayed answer parsed");
    } else if (strcmp(scenario, "deleteall_lost") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_delete_all(&d, &deleted);
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", "lost delete-all answer is UNREACHABLE");
    } else if (strcmp(scenario, "deleteall_ok") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_delete_all(&d, &deleted);
        expect_ok(&d, rc, "delete-all");
        EXPECT(deleted == 3, "deleted count");
    } else if (strcmp(scenario, "delete_key_lost") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_delete(&d, "k", 1, &deleted);
        expect_ok(&d, rc, "delete retried after a lost answer");
        EXPECT(deleted == 1, "deleted true from the retry");
    } else if (strcmp(scenario, "update_conflict") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_update(&d, "k", inc_n, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_ok(&d, rc, "update resolves the conflict");
        EXPECT(s.version == 7, "final version");
        EXPECT(s.can_undo == 1, "can_undo when undoKept was absent");
        EXPECT(strcmp(next, "{\"n\":3}") == 0, "change applied to the newest value");
        EXPECT(strcmp(value, "{\"n\":2}") == 0, "second read saw the other device's value");
    } else if (strcmp(scenario, "update_identity_changed") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_update(&d, "k", redeem_inside_change, &d, value, sizeof(value), next, sizeof(next), &s);
        expect_error(&d, rc, LUDPORT_DATA_PLAYER_CHANGED, "PLAYER_CHANGED", "player changed mid-update aborts");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_new") == 0, "device now has the redeemed player");
    } else if (strcmp(scenario, "update_undo_kept") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_update(&d, "k", inc_n, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_ok(&d, rc, "update");
        EXPECT(s.can_undo == 0, "undoKept:false means can_undo is 0");
        rc = ludport_data_set(&d, "k2", "{\"b\":2}", 0, &w);
        expect_ok(&d, rc, "set");
        EXPECT(w.undo_kept == 0, "set reports undo_kept 0");
    } else if (strcmp(scenario, "update_abort") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_update(&d, "k", abort_change, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_error(&d, rc, LUDPORT_DATA_ABORTED, "UPDATE_ABORTED", "change callback abort");
    } else if (strcmp(scenario, "storage_corrupt") == 0) {
        FILE *f;
        setup(&d, argv[4], port, sizeof(workbuf));
        f = fopen(pfile, "wb");
        fputs("ludport-player 1\nkey=pk_storage_corrupt\nplayer=\nsecret=\n", f);
        fclose(f);
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNREADABLE", "damaged store never registers");
        EXPECT(ludport_data_player_id(&d)[0] == '\0', "no player from a damaged store");
        remove(pfile);
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        expect_missing(&d, rc, "after the store is fixed, missing key");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_reg") == 0, "new player registered only once the store works");
        EXPECT(ludport_store_read_player(pfile, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND, "new player saved");
    } else if (strcmp(scenario, "storage_unavailable") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        chmod(argv[4], 0000);
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        chmod(argv[4], 0755);
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNAVAILABLE", "unavailable store reported");
        EXPECT(ludport_data_player_id(&d)[0] == '\0', "no player from an unavailable store");
    } else if (strcmp(scenario, "recovery_store_failure") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        (void)ludport_store_write_text(pend, "ludport-pending 1", "request=r_abcdef0123456789abcdef0123456789");
        setup(&d, argv[4], port, sizeof(workbuf));
        chmod(argv[4], 0555);
        rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
        chmod(argv[4], 0755);
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_CREDENTIALS_NOT_SAVED", "failed credential save stops recovery");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_old") == 0, "old player kept in memory");
        EXPECT(ludport_store_read_player(pfile, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND &&
                   strcmp(value, "p_old") == 0,
               "old player kept in the store");
        rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
        expect_ok(&d, rc, "same code resumes once the store works");
        EXPECT(r.is_recovery == 1 && r.has_recovery_code == 1 && strcmp(r.recovery_code, "next-2") == 0,
               "recovery completed with the new code");
        EXPECT(r.has_previous == 1 && strcmp(r.previous_id, "p_old") == 0, "previous player reported");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_new") == 0, "new player in memory");
        EXPECT(ludport_store_read_player(pfile, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND &&
                   strcmp(value, "p_new") == 0,
               "new player in the store");
        EXPECT(access(pend, F_OK) != 0, "pending record cleared after completion");
        {
            char repl[320];
            snprintf(repl, sizeof(repl), "%s.replaced", pfile);
            EXPECT(ludport_store_read_player(repl, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND &&
                       strcmp(value, "p_old") == 0,
                   "replaced player kept beside the credentials");
        }
    } else if (strcmp(scenario, "resume_after_restart") == 0) {
        seed_player(argv[4], pk, "p_new", "s_new");
        (void)ludport_store_write_text(pend, "ludport-pending 1",
                                       "request=r_abcdef0123456789abcdef0123456789\nsaved=1");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_resume(&d, value, sizeof(value));
        EXPECT(rc == 1 && strcmp(value, "fresh-code") == 0, "resume completes and returns the new code");
        EXPECT(access(pend, F_OK) != 0, "pending record cleared");
        rc = ludport_data_resume(&d, value, sizeof(value));
        EXPECT(rc == 0, "nothing more to resume");
    } else if (strcmp(scenario, "no_store") == 0) {
        ludport_data_options o;
        ludport_data_options_init(&o);
        o.public_key = pk;
        o.host = "localhost";
        o.port = (unsigned short)port;
        o.ca_pem = ca_pem;
        o.player_file = NULL;
        o.work = workbuf;
        o.work_size = sizeof(workbuf);
        ludport_data_init(&d, &o);
        rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_REQUIRED", "no store refuses redemption");
        rc = ludport_data_move_code(&d, value, sizeof(value), next, sizeof(next));
        expect_ok(&d, rc, "move code with an in-memory player");
        EXPECT(strcmp(value, "WXYZ-2345") == 0, "move code parsed");
        EXPECT(strcmp(next, "2026-12-21T16:00:00Z") == 0, "expiry parsed");
    } else if (strcmp(scenario, "register_persist_failure") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        chmod(argv[4], 0555);
        rc = ludport_data_ready(&d);
        chmod(argv[4], 0755);
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_CREDENTIALS_NOT_SAVED", "registration with a failed save");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_new") == 0, "issued player kept in memory");
        rc = ludport_data_get(&d, "missing", &s, value, sizeof(value));
        expect_missing(&d, rc, "next call saves the same player, then loads");
        EXPECT(ludport_store_read_player(pfile, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND &&
                   strcmp(value, "p_new") == 0,
               "player saved on the retry");
    } else if (strcmp(scenario, "read_unavailable_dir") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        chmod(argv[4], 0000);
        rc = ludport_data_ready(&d);
        chmod(argv[4], 0755);
        expect_error(&d, rc, LUDPORT_DATA_STORAGE, "PLAYER_STORAGE_UNAVAILABLE", "unreadable directory reported");
    } else if (strcmp(scenario, "busy_retry") == 0 ||
               strcmp(scenario, "server_500") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_ok(&d, rc, "set succeeds after retryable answers");
        EXPECT(w.version == 1, "version from the final answer");
    } else if (strcmp(scenario, "wait_polls_room") == 0) {
        /* Retry-After 1 s, twice: the game's on_wait runs at least every 100 ms the whole time. */
        long started;
        setup(&d, argv[4], port, sizeof(workbuf));
        d.opt.on_wait = count_wait;
        started = now_ms();
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_ok(&d, rc, "set succeeds after two Retry-After answers");
        EXPECT(now_ms() - started >= 1900, "Retry-After honoured");
        EXPECT(wait_calls >= 18, "on_wait called while waiting");
        EXPECT(wait_max_gap_ms <= 250, "no gap over 100 ms (plus scheduling) between on_wait calls");
    } else if (strcmp(scenario, "max_attempts") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        d.opt.max_attempts = 2;
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", "gives up after two attempts");
    } else if (strcmp(scenario, "quota_error") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "SAVED_DATA_LIMIT_REACHED", "limit error passed through");
        EXPECT(strcmp(ludport_data_error_limit(&d), "game") == 0, "limit detail parsed");
        EXPECT(strstr(ludport_data_error_message(&d), "Storage is full") != NULL &&
                   strstr(ludport_data_error_fix(&d), "Delete") != NULL,
               "server message and fix kept");
    } else if (strcmp(scenario, "conflict_error") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_set(&d, "k", "{\"a\":1}", 0, &w);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "SAVED_DATA_VERSION_CONFLICT", "conflict error passed through");
        EXPECT(ludport_data_error_current_version(&d) == 9, "currentVersion detail parsed");
    } else if (strcmp(scenario, "auth_failed") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "PLAYER_AUTH_FAILED", "revoked credentials fail");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_old") == 0, "player not replaced after auth failure");
        EXPECT(ludport_store_read_player(pfile, pk, value, 256, next, 256) == LUDPORT_STORE_FOUND &&
                   strcmp(value, "p_old") == 0,
               "player file untouched after auth failure");
    } else if (strcmp(scenario, "response_too_large") == 0) {
        setup(&d, argv[4], port, 1024);
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_TOO_LARGE, "SECURE_RESPONSE_TOO_LARGE", "answer larger than the work buffer");
    } else if (strcmp(scenario, "malformed_then_unreachable") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_get(&d, "k", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", "unreadable answers end as unreachable");
    } else if (strcmp(scenario, "value_too_small_buf") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_get(&d, "k", &s, value, 8);
        expect_error(&d, rc, LUDPORT_DATA_TOO_LARGE, "BUFFER_TOO_SMALL", "value larger than the caller's buffer");
    } else if (strcmp(scenario, "game_config") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_game_get(&d, "season", &s, value, sizeof(value));
        expect_ok(&d, rc, "game config read without a player");
        EXPECT(s.version == 3 && s.bytes == 27 && s.can_undo == 0 && strcmp(s.updated_at, "2026-12-20T10:00:00Z") == 0,
               "game config fields");
        EXPECT(strcmp(value, "{\"number\":3,\"label\":\"Harvest\"}") == 0, "game config value");
        rc = ludport_data_game_get(&d, "absent", &s, value, sizeof(value));
        expect_missing(&d, rc, "missing game config key");
    } else if (strcmp(scenario, "devices_revoke") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_devices(&d, out, sizeof(out));
        expect_ok(&d, rc, "devices listed");
        EXPECT(strstr(out, "\"hasRecoveryCode\":true") != NULL && strstr(out, "d_1234567890abcdef") != NULL &&
                   strstr(out, "\"current\":true") != NULL,
               "devices JSON copied");
        rc = ludport_data_revoke_device(&d, "d_1234567890abcdef");
        expect_ok(&d, rc, "current device revoked");
        EXPECT(ludport_data_player_id(&d)[0] == '\0', "revoked current device forgot its player");
        EXPECT(access(pfile, F_OK) != 0, "player file removed when forgetting");
    } else if (strcmp(scenario, "confirm_retry") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_confirm_recovery_code(&d, "ABCD-EFGH-JKLM-NPQR-STUV-WXYZ-2345");
        expect_ok(&d, rc, "confirm retried after a lost answer");
    } else if (strcmp(scenario, "move_code_no_retry") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_move_code(&d, value, sizeof(value), next, sizeof(next));
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", "move-code with a lost answer is not retried");
    } else if (strcmp(scenario, "redeem_bad_code_remote") == 0) {
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "PLAYER_CODE_INVALID", "unknown code from the server");
        rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "PLAYER_CODE_INVALID", "same code again reuses the pending request");
        EXPECT(strcmp(ludport_data_player_id(&d), "p_old") == 0, "failed redemption keeps the player");
    } else if (strcmp(scenario, "register_no_retry") == 0) {
        setup(&d, argv[4], port, sizeof(workbuf));
        rc = ludport_data_ready(&d);
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "SAVED_DATA_UNREACHABLE", "registration with a lost answer is not retried");
    } else if (strcmp(scenario, "board_submit") == 0) {
        ludport_score sc;
        setup(&d, argv[4], port, 4096);
        rc = ludport_leaderboard_submit(&d, "high-scores", 1200.5, "A\"da\\\n", &sc);
        expect_ok(&d, rc, "a score whose answer was lost, then a busy answer, is retried");
        EXPECT(sc.improved == 1 && sc.entries == 9 && sc.you.rank == 2 && sc.you.score == 1200.5 && sc.you.is_you == 1 &&
                   strcmp(sc.you.name, "Ada") == 0,
               "submit result");
        rc = ludport_leaderboard_submit(&d, "high-scores", -3, NULL, NULL);
        expect_ok(&d, rc, "no name and no result wanted");
        rc = ludport_leaderboard_submit(&d, "high-scores", 1e300, NULL, &sc);
        expect_error(&d, rc, LUDPORT_DATA_BAD_OPTIONS, "LEADERBOARD_SCORE_INVALID", "a score out of range is not sent");
    } else if (strcmp(scenario, "board_top") == 0) {
        ludport_standing rows[10], you;
        int n = -1;
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, 4096);
        rc = ludport_leaderboard_top(&d, "laps", 10, 0, rows, &n, &you);
        expect_ok(&d, rc, "top 10");
        EXPECT(n == 10 && rows[0].rank == 1 && rows[9].rank == 10 && rows[0].score == 60000, "ten rows in order");
        EXPECT(strlen(rows[0].name) == 128 && rows[2].is_you == 1 && rows[3].is_you == 0, "long names fit, own row marked");
        EXPECT(you.rank == 3 && you.is_you == 1 && you.score == 60002, "own place");
        rc = ludport_leaderboard_top(&d, "laps", 3, 5, rows, &n, NULL);
        expect_ok(&d, rc, "never more rows than asked for");
        EXPECT(n == 3, "three rows");
        rc = ludport_leaderboard_top(&d, "laps", 1, 0, NULL, NULL, &you);
        expect_ok(&d, rc, "only the own place");
        EXPECT(you.rank == 3, "own place without rows");
    } else if (strcmp(scenario, "board_top_no_player") == 0) {
        ludport_standing rows[2], you;
        int n = -1, removed = -1;
        setup(&d, argv[4], port, 4096);
        rc = ludport_leaderboard_top(&d, "laps", 2, 0, rows, &n, &you);
        expect_ok(&d, rc, "looking needs no player");
        EXPECT(n == 0 && you.rank == 0, "an empty leaderboard");
        expect_ok(&d, ludport_leaderboard_remove_mine(&d, &removed), "no player, nothing to remove");
        EXPECT(removed == 0 && ludport_data_player_id(&d)[0] == '\0', "no player was registered");
    } else if (strcmp(scenario, "board_unreachable") == 0) {
        ludport_score sc;
        seed_player(argv[4], pk, "p_old", "s_old");
        setup(&d, argv[4], port, 4096);
        rc = ludport_leaderboard_submit(&d, "high-scores", 5, NULL, &sc);
        expect_error(&d, rc, LUDPORT_DATA_UNREACHABLE, "LEADERBOARD_UNREACHABLE", "unknown outcome");
    } else if (strcmp(scenario, "board_off") == 0) {
        setup(&d, argv[4], port, 4096);
        rc = ludport_leaderboard_submit(&d, "high-scores", 5, NULL, NULL);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "LEADERBOARDS_OFF", "a game without leaderboards");
    } else {
        fprintf(stderr, "test_data_net: unknown scenario %s\n", scenario);
        return 2;
    }
    return failures ? 1 : 0;
}

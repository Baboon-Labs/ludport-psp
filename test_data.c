/*
 * Host tests for Ludport's saved data module that need no server: the safe credential store (missing vs damaged vs
 * unavailable, interrupted writes, failed writes keeping the previous file), the pending redemption record, and the
 * local checks of ludport_data (bad options, bad input, refused redemption without a store, storage failures never
 * creating a player). Run by `make -f Makefile.secure test`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ludport_data.h"
#include "ludport_store.h"

static int failures = 0;
#define CHECK(cond, what)                                   \
    do {                                                    \
        if (!(cond)) {                                      \
            fprintf(stderr, "test_data: FAIL %s\n", what);  \
            failures++;                                     \
        }                                                   \
    } while (0)

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        failures++;
        return;
    }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static int slurp(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "rb");
    size_t got;
    if (!f) return -1;
    got = fread(out, 1, n - 1, f);
    fclose(f);
    out[got] = '\0';
    return (int)got;
}

static int test_store(const char *dir) {
    char path[300], bak[320], tmp[320], old[320], buf[512], id[48], secret[160];
    snprintf(path, sizeof(path), "%s/player.txt", dir);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE,
          "no file is NONE");
    CHECK(strcmp(id, "") == 0, "id emptied when missing");

    CHECK(ludport_store_write_player(path, "pk_a", "p_1", "s_1") == 0, "write player");
    CHECK(slurp(path, buf, sizeof(buf)) > 0 &&
              strcmp(buf, "ludport-player 1\nkey=pk_a\nplayer=p_1\nsecret=s_1\n") == 0,
          "player file format matches the secure connection's");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND,
          "read back");
    CHECK(strcmp(id, "p_1") == 0 && strcmp(secret, "s_1") == 0, "values round trip");
    CHECK(ludport_store_read_player(path, "pk_b", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE,
          "another game's file is NONE");
    CHECK(ludport_store_write_player(path, "pk_a", "p_2", "s_2") == 0, "overwrite");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_2") == 0,
          "overwrite kept");
    CHECK(access(bak, F_OK) != 0 && access(tmp, F_OK) != 0, "no leftovers after a clean write");

    /* Damaged file with a good previous copy: the previous working identity comes back. */
    put(path, "ludport-player 1\nkey=pk_a\nplayer=\nsecret=\n");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_CORRUPT,
          "damaged file is CORRUPT, not NONE");
    put(bak, "ludport-player 1\nkey=pk_a\nplayer=p_old\nsecret=s_old\n");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_old") == 0,
          "damaged main recovered from .bak");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_old") == 0,
          "recovered main reads back");

    /* Not a Ludport file at all. */
    put(path, "hello world");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_CORRUPT,
          "garbage is CORRUPT");
    CHECK(strcmp(id, "") == 0 && strcmp(secret, "") == 0, "no partial values on CORRUPT");

    /* A write interrupted after the old file moved aside: the new .tmp is finished into place. */
    remove(path);
    put(tmp, "ludport-player 1\nkey=pk_a\nplayer=p_new\nsecret=s_new\n");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_new") == 0,
          "interrupted write recovered from .tmp");
    CHECK(access(path, F_OK) == 0, ".tmp promoted to the main file");

    /* A write interrupted after the old file moved aside but before .tmp was complete: the .bak is used. */
    remove(path);
    put(bak, "ludport-player 1\nkey=pk_a\nplayer=p_bak\nsecret=s_bak\n");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_bak") == 0,
          "missing main recovered from .bak");

    /* A full Memory Stick: the write fails, and the file it couldn't finish is closed, or a PSP runs out of files. */
#ifdef __linux__
    {
        char full[300], fulltmp[320];
        int before = dup(0), after;
        snprintf(full, sizeof(full), "%s/full.txt", dir);
        snprintf(fulltmp, sizeof(fulltmp), "%s.tmp", full);
        CHECK(symlink("/dev/full", fulltmp) == 0, "a file that takes nothing");
        CHECK(ludport_store_write_player(full, "pk_a", "p_1", "s_1") == LUDPORT_STORE_UNAVAILABLE, "full card is UNAVAILABLE");
        after = dup(0);
        CHECK(after == before + 1, "the file is closed when the card is full");
        close(before);
        close(after);
    }
#endif
    /* Another game's file stays as it is, also with leftovers of our own beside it. */
    put(path, "ludport-player 1\nkey=pk_b\nplayer=p_b\nsecret=s_b\n");
    put(tmp, "ludport-player 1\nkey=pk_a\nplayer=p_a\nsecret=s_a\n");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE,
          "another game's file is NONE, whatever is beside it");
    CHECK(ludport_store_read_player(path, "pk_b", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_b") == 0,
          "another game's player is still there");
    /* Set aside for a new player: none of the old one's files may bring it back. */
    put(bak, "ludport-player 1\nkey=pk_b\nplayer=p_b0\nsecret=s_b0\n");
    snprintf(old, sizeof(old), "%s.old", path);
    put(old, "older");
    CHECK(ludport_store_set_aside(path) == 0, "set aside");
    CHECK(ludport_store_read_player(path, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE &&
              ludport_store_read_player(path, "pk_b", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE,
          "no player after setting it aside");
    CHECK(slurp(old, buf, sizeof(buf)) > 0 && strstr(buf, "player=p_b\n") != NULL, "it is kept as .old");
    CHECK(ludport_store_set_aside(path) == -1, "nothing left to set aside");

    /* A failed write keeps the previous file: read-only directory. */
    if (geteuid() != 0) /* root may do everything */
    {
        char ro[300], ropath[320];
        snprintf(ro, sizeof(ro), "%s/ro", dir);
        mkdir(ro, 0755);
        snprintf(ropath, sizeof(ropath), "%s/player.txt", ro);
        CHECK(ludport_store_write_player(ropath, "pk_a", "p_keep", "s_keep") == 0, "write before locking");
        chmod(ro, 0555);
        CHECK(ludport_store_write_player(ropath, "pk_a", "p_lost", "s_lost") != 0, "write in read-only dir fails");
        CHECK(ludport_store_read_player(ropath, "pk_a", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
                  strcmp(id, "p_keep") == 0,
              "previous player kept after a failed write");
        chmod(ro, 0755);
    }
    /* Unreadable storage is UNAVAILABLE, not NONE: never a new player because the store failed. */
    if (geteuid() != 0)
    {
        char no[300], nopath[320];
        snprintf(no, sizeof(no), "%s/no", dir);
        mkdir(no, 0755);
        snprintf(nopath, sizeof(nopath), "%s/player.txt", no);
        put(nopath, "ludport-player 1\nkey=pk_a\nplayer=p_x\nsecret=s_x\n");
        chmod(no, 0000);
        CHECK(ludport_store_read_player(nopath, "pk_a", id, sizeof(id), secret, sizeof(secret)) ==
                  LUDPORT_STORE_UNAVAILABLE,
              "unreadable directory is UNAVAILABLE");
        chmod(no, 0755);
    }
    /* Small text records (pending redemption). */
    {
        char tpath[300], text[192];
        snprintf(tpath, sizeof(tpath), "%s/pending", dir);
        CHECK(ludport_store_read_text(tpath, "ludport-pending 1", text, sizeof(text)) == LUDPORT_STORE_NONE,
              "no pending record is NONE");
        CHECK(ludport_store_write_text(tpath, "ludport-pending 1", "request=r_0123456789abcdef\nsaved=1") == 0,
              "write pending record");
        CHECK(ludport_store_read_text(tpath, "ludport-pending 1", text, sizeof(text)) == LUDPORT_STORE_FOUND &&
                  strcmp(text, "request=r_0123456789abcdef\nsaved=1\n") == 0,
              "pending record round trip");
        CHECK(ludport_store_read_text(tpath, "other-header 1", text, sizeof(text)) == LUDPORT_STORE_CORRUPT,
              "wrong header is CORRUPT");
        CHECK(ludport_store_read_text(tpath, "ludport-pending 1", text, 8) == LUDPORT_STORE_CORRUPT,
              "too small buffer is CORRUPT");
        CHECK(ludport_store_remove(tpath) == 0 && access(tpath, F_OK) != 0, "remove deletes");
        CHECK(ludport_store_read_text(tpath, "ludport-pending 1", text, sizeof(text)) == LUDPORT_STORE_NONE,
              "removed is NONE");
    }
    return failures;
}


/* One shared folder, one player file per game (issue: the samples must share one player for the same game and
 * never mix unrelated games). */
static int test_player_for_game(const char *dir) {
    char shared[300], legacy_dir[300], legacy[340], legacy2[340], legacy3[340], target[300], target2[300];
    char out[300], moved[360], buf[512], id[48], secret[160], blocker[300], bad_dir[340];
    size_t want;
    snprintf(shared, sizeof(shared), "%s/shared", dir);
    snprintf(legacy_dir, sizeof(legacy_dir), "%s/old", dir);
    mkdir(legacy_dir, 0777);

    CHECK(ludport_store_player_for_game(shared, "pk_game_one", NULL, out, sizeof(out)) == 0, "fresh shared path");
    want = strlen(shared) + 1 + strlen("player-") + 16 + strlen(".txt");
    CHECK(strlen(out) == want && strncmp(out, shared, strlen(shared)) == 0 && strstr(out, "/player-") == out + strlen(shared),
          "path is <dir>/player-<16 hex>.txt");
    CHECK(access(shared, F_OK) == 0, "shared folder created");
    snprintf(target, sizeof(target), "%s", out);
    CHECK(ludport_store_player_for_game(shared, "pk_game_one", NULL, out, sizeof(out)) == 0 && strcmp(out, target) == 0,
          "same game, same file");
    CHECK(ludport_store_player_for_game(shared, "pk_game_two", NULL, out, sizeof(out)) == 0 && strcmp(out, target) != 0,
          "another game, another file");
    snprintf(target2, sizeof(target2), "%s", out);
    CHECK(ludport_store_player_for_game(shared, "pk_game_one", NULL, out, 10) == -1, "small buffer refused");
    CHECK(ludport_store_player_for_game(shared, "", NULL, out, sizeof(out)) == -1, "empty key refused");
    CHECK(ludport_store_player_for_game(NULL, "pk_game_one", NULL, out, sizeof(out)) == -1, "no dir refused");

    /* Two games in the same folder: writes never mix or overwrite each other. */
    CHECK(ludport_store_write_player(target, "pk_game_one", "p_1", "s_1") == 0, "game one player written");
    CHECK(ludport_store_write_player(target2, "pk_game_two", "p_2", "s_2") == 0, "game two player written");
    CHECK(ludport_store_write_player(target2, "pk_game_one", "p_x", "s_x") == LUDPORT_STORE_OTHER_GAME,
          "writing another game's file is refused");
    CHECK(ludport_store_read_player(target2, "pk_game_two", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_2") == 0 && strcmp(secret, "s_2") == 0,
          "other game's player intact after the refused write");
    CHECK(ludport_store_write_player(target, "pk_game_one", "p_1b", "s_1b") == 0, "same game can update its own file");

    /* A legacy ludport_player.txt next to EBOOT.PBP is copied into the shared folder, then retired. */
    snprintf(legacy, sizeof(legacy), "%s/ludport_player.txt", legacy_dir);
    put(legacy, "ludport-player 1\nkey=pk_game_legacy\nplayer=p_L\nsecret=s_L\n");
    CHECK(ludport_store_player_for_game(shared, "pk_game_legacy", legacy, out, sizeof(out)) == 0, "legacy migration path");
    CHECK(ludport_store_read_player(out, "pk_game_legacy", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
              strcmp(id, "p_L") == 0 && strcmp(secret, "s_L") == 0,
          "legacy player now in the shared file");
    CHECK(access(legacy, F_OK) != 0, "legacy path retired");
    snprintf(moved, sizeof(moved), "%s.migrated", legacy);
    CHECK(slurp(moved, buf, sizeof(buf)) > 0 && strstr(buf, "player=p_L") != NULL, "legacy record kept as .migrated");
    snprintf(target, sizeof(target), "%s", out);
    CHECK(ludport_store_player_for_game(shared, "pk_game_legacy", legacy, out, sizeof(out)) == 0 && strcmp(out, target) == 0,
          "the shared file is used from then on");

    /* A legacy file that belongs to another game is ignored and left where it is. */
    snprintf(legacy2, sizeof(legacy2), "%s/ludport_player.txt", legacy_dir);
    put(legacy2, "ludport-player 1\nkey=pk_other_game\nplayer=p_O\nsecret=s_O\n");
    CHECK(ludport_store_player_for_game(shared, "pk_game_three", legacy2, out, sizeof(out)) == 0, "other legacy ignored");
    CHECK(ludport_store_read_player(out, "pk_game_three", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_NONE,
          "other game's legacy not copied");
    CHECK(access(legacy2, F_OK) == 0, "other game's legacy file untouched");
    remove(legacy2);
    remove(moved);

    /* Shared folder unusable (a plain file where the folder should be), working legacy file: it keeps being used. */
    snprintf(blocker, sizeof(blocker), "%s/notadir", dir);
    put(blocker, "x");
    snprintf(bad_dir, sizeof(bad_dir), "%s/sub", blocker);
    snprintf(legacy3, sizeof(legacy3), "%s/ludport_player.txt", legacy_dir);
    put(legacy3, "ludport-player 1\nkey=pk_game_fallback\nplayer=p_F\nsecret=s_F\n");
    CHECK(ludport_store_player_for_game(bad_dir, "pk_game_fallback", legacy3, out, sizeof(out)) == 0 &&
              strcmp(out, legacy3) == 0,
          "unusable shared folder falls back to the working legacy file");
    CHECK(access(legacy3, F_OK) == 0, "fallback legacy file not retired");
    CHECK(ludport_store_player_for_game(bad_dir, "pk_game_nofile", NULL, out, sizeof(out)) == 0 &&
              strncmp(out, bad_dir, strlen(bad_dir)) == 0,
          "no legacy and unusable folder still returns the shared path (errors show up on use)");
    remove(blocker);
    remove(legacy3);
    return failures;
}

static int dummy_change(const char *current, char *next, size_t next_size, void *user) {
    (void)current;
    (void)user;
    snprintf(next, next_size, "{\"n\":1}");
    return 0;
}

static int test_data_local(const char *dir) {
    ludport_data d;
    ludport_data_options o;
    char work[1024], value[256], next[256], id[48], path[320], pend[340], buf[512];
    ludport_saved s;
    ludport_saved_write w;
    ludport_redeemed r;
    int rc, deleted;

    ludport_data_options_init(&o);
    CHECK(strcmp(o.host, "api.ludport.com") == 0 && o.port == 443 && o.timeout_ms == 10000,
          "options defaults");

    o.work = work;
    o.work_size = sizeof(work);
    rc = ludport_data_init(&d, &o);
    CHECK(rc == LUDPORT_DATA_BAD_OPTIONS, "init without public_key is BAD_OPTIONS");
    CHECK(ludport_data_error_code(&d) != NULL && ludport_data_error_code(&d)[0] && ludport_data_error_message(&d)[0] &&
              ludport_data_error_fix(&d)[0],
          "errors have code, message and fix");
    CHECK(ludport_data_error_current_version(&d) == -1 && ludport_data_error_retry_after(&d) == 0.0 &&
              strcmp(ludport_data_error_limit(&d), "") == 0,
          "error details sensible before any error");

    ludport_data_options_init(&o);
    o.public_key = "pk_test";
    o.work = work;
    o.work_size = 32;
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_BAD_OPTIONS, "init with a tiny work buffer is BAD_OPTIONS");

    /* Point at a closed local port so any network attempt fails at once with SECURE_UNREACHABLE. The secure layer
     * wants a server name (matched against the certificate), so localhost rather than an IP address. */
    ludport_data_options_init(&o);
    o.public_key = "pk_test";
    o.host = "localhost";
    o.port = 1;
    o.work = work;
    o.work_size = sizeof(work);
    o.timeout_ms = 1000;
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "init ok");
    CHECK(strcmp(ludport_data_player_id(&d), "") == 0, "no player before the first call");

    /* No player store: registration works in memory (tried here; the port is closed so it fails as unreachable). */
    rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
    CHECK(rc == LUDPORT_DATA_UNREACHABLE && strcmp(ludport_data_error_code(&d), "SAVED_DATA_UNREACHABLE") == 0,
          "unreachable server gives SAVED_DATA_UNREACHABLE");
    CHECK(ludport_data_player_id(&d)[0] == '\0', "no player id after a failed registration");

    /* Input checks happen before any network call. */
    o.player_file = NULL;
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "init without player_file");
    rc = ludport_data_redeem(&d, "ABCD-EFGH", &r);
    CHECK(rc == LUDPORT_DATA_STORAGE && strcmp(ludport_data_error_code(&d), "PLAYER_STORAGE_REQUIRED") == 0,
          "without a player file redemption is refused before anything is sent");
    CHECK(strcmp(ludport_data_error_fix(&d), "") != 0, "refusal has a fix");

    snprintf(path, sizeof(path), "%s/player.txt", dir);
    o.player_file = path;
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "init with player_file");
    CHECK(ludport_data_redeem(&d, "AB!CD", &r) == LUDPORT_DATA_BAD_OPTIONS &&
              strcmp(ludport_data_error_code(&d), "PLAYER_CODE_INVALID") == 0,
          "a code with bad characters is refused locally");
    CHECK(ludport_data_confirm_recovery_code(&d, "") == LUDPORT_DATA_BAD_OPTIONS, "empty code refused");
    CHECK(ludport_data_set(&d, "", "{\"a\":1}", 0, &w) == LUDPORT_DATA_BAD_OPTIONS &&
              strcmp(ludport_data_error_code(&d), "SAVED_DATA_KEY_INVALID") == 0,
          "empty key refused locally");
    CHECK(ludport_data_set(&d, "k", "{not json", 0, &w) == LUDPORT_DATA_BAD_OPTIONS &&
              strcmp(ludport_data_error_code(&d), "SAVED_DATA_VALUE_INVALID") == 0,
          "invalid value JSON refused locally");
    CHECK(ludport_data_set(&d, "k", "", 0, &w) == LUDPORT_DATA_BAD_OPTIONS, "empty value refused");
    CHECK(ludport_data_update(&d, "k", NULL, NULL, value, sizeof(value), next, sizeof(next), &s) ==
              LUDPORT_DATA_BAD_OPTIONS,
          "update without a change function refused");
    CHECK(ludport_data_revoke_device(&d, "") == LUDPORT_DATA_BAD_OPTIONS, "empty device id refused");

    /* A damaged player file is never replaced by a new player: the call fails with PLAYER_STORAGE_UNREADABLE. */
    put(path, "ludport-player 1\nkey=pk_test\nplayer=\nsecret=\n");
    rc = ludport_data_ready(&d);
    CHECK(rc == LUDPORT_DATA_STORAGE && strcmp(ludport_data_error_code(&d), "PLAYER_STORAGE_UNREADABLE") == 0,
          "damaged player file is PLAYER_STORAGE_UNREADABLE, not a new player");
    CHECK(ludport_data_player_id(&d)[0] == '\0', "no player id from a damaged store");
    CHECK(slurp(path, buf, sizeof(buf)) > 0 && strstr(buf, "player=\n"), "damaged file left as it is");
    /* When the store works again, the next call goes back to the server (here: unreachable, not a storage error). */
    remove(path);
    rc = ludport_data_ready(&d);
    CHECK(rc == LUDPORT_DATA_UNREACHABLE, "after the store is fixed the next call retries the server");

    /* A missing player file with a valid written player is used without any network. */
    CHECK(ludport_store_write_player(path, "pk_test", "p_saved", "s_saved") == 0, "seed player");
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "re-init");
    rc = ludport_data_redeem(&d, "AB!CD", &r); /* only loads the store, then refuses the code */
    CHECK(rc == LUDPORT_DATA_BAD_OPTIONS, "code check after store load");
    CHECK(strcmp(ludport_data_player_id(&d), "") == 0, "player not loaded until a call needs it");
    rc = ludport_data_redeem(&d, "ABCD-EFGH", &r); /* store is readable, port is closed: fails as unreachable, not storage */
    CHECK(rc == LUDPORT_DATA_UNREACHABLE, "valid store + closed port is unreachable during redeem");
    CHECK(strcmp(ludport_data_player_id(&d), "p_saved") == 0, "player loaded from the store");
    CHECK(strcmp(ludport_data_error_code(&d), "SAVED_DATA_UNREACHABLE") == 0, "identity retries end as SAVED_DATA_UNREACHABLE");

    /* The failed redemption made a pending record (request id only, never the code) on disk. */
    snprintf(pend, sizeof(pend), "%s.redeem", path);
    {
        char text[192];
        CHECK(ludport_store_read_text(pend, "ludport-pending 1", text, sizeof(text)) == LUDPORT_STORE_FOUND,
              "pending redemption recorded before sending");
        CHECK(strstr(text, "request=r_") != NULL, "pending record holds a request id");
        CHECK(strstr(text, "ABCD") == NULL, "pending record never holds the code");
        CHECK(strstr(text, "saved=1") == NULL, "pending record is not marked saved");
    }
    /* resume() with an unfinished (unsaved) pending record does nothing. */
    CHECK(ludport_data_resume(&d, id, sizeof(id)) == 0, "resume with unsaved pending does nothing");
    /* A corrupted pending record is ignored, not fatal. */
    put(pend, "ludport-pending 1\nrequest=bad\n");
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "re-init for corrupt pending");
    CHECK(ludport_data_resume(&d, id, sizeof(id)) == 0, "corrupt pending record is ignored");
    /* A saved pending record with a closed port fails as unreachable (the step was retried). */
    put(pend, "ludport-pending 1\nrequest=r_0123456789abcdef0123456789abcdef\nsaved=1\n");
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "re-init for saved pending");
    rc = ludport_data_resume(&d, id, sizeof(id));
    CHECK(rc == LUDPORT_DATA_UNREACHABLE, "saved pending record resumes (and fails on the closed port)");
    /* Unreadable for a moment (here: a folder in its place): said, not forgotten, and never overwritten by a new code. */
    remove(pend);
    mkdir(pend, 0755);
    CHECK(ludport_data_init(&d, &o) == LUDPORT_DATA_OK, "re-init for unreadable pending");
    CHECK(ludport_data_resume(&d, id, sizeof(id)) == LUDPORT_DATA_STORAGE &&
              strcmp(ludport_data_error_code(&d), "PLAYER_STORAGE_UNAVAILABLE") == 0,
          "unreadable pending record is PLAYER_STORAGE_UNAVAILABLE");
    CHECK(ludport_data_redeem(&d, "ABCD-EFGH", &r) == LUDPORT_DATA_STORAGE, "and no new code is redeemed over it");
    rmdir(pend);
    put(pend, "ludport-pending 1\nrequest=r_0123456789abcdef0123456789abcdef\nsaved=1\n");
    CHECK(ludport_data_resume(&d, id, sizeof(id)) == LUDPORT_DATA_UNREACHABLE, "once it can be read, the same context resumes it");
    CHECK(ludport_store_read_text(pend, "ludport-pending 1", buf, sizeof(buf)) == LUDPORT_STORE_FOUND,
          "failed resume keeps the pending record");

    ludport_data_clear(&d);
    CHECK(strcmp(ludport_data_player_id(&d), "") == 0 && ludport_data_error_code(&d)[0] == '\0',
          "clear wipes the context");
    (void)dummy_change;
    (void)deleted;
    return failures;
}

int main(void) {
    char dir[] = "/tmp/ludport-data-test-XXXXXX";
    if (!mkdtemp(dir)) {
        fprintf(stderr, "test_data: could not make a temp dir\n");
        return 1;
    }
    test_store(dir);
    test_player_for_game(dir);
    test_data_local(dir);
    if (failures) return 1;
    printf("test_data: store (missing/damaged/unavailable, interrupted and failed writes, pending records, shared "
           "per-game player path and legacy migration) and local data checks (input validation, no store refused, "
           "damaged store never a new player) pass\n");
    return 0;
}

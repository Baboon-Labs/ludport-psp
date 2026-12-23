/*
 * Live integration test for Ludport's C saved data and identity calls, run against a local Ludport stack (a TLS front
 * in front of central, and the stack's TLS game listener for room joins) by tests/native-devices/psp-data/run.ts.
 * Usage:
 *   test_data_live <https_port> <ca.pem> <saved_public_key> <plain_public_key> <workdir> <game_tls_port>
 * Prints "ok <check>" / "FAIL <check>: ..." lines; exits non-zero on failure.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ludport_data.h"
#include "ludport_json.h"
#include "ludport_secure.h"
#include "ludport_store.h"

static int failures = 0;
static int port, tls_port;
static char ca_pem[8192];
static char saved_pk[80], plain_pk[80];
static char workdir_root[256];
static char workbuf[16384];

#define EXPECT(cond, what)                             \
    do {                                               \
        if (cond) {                                    \
            printf("ok %s\n", what);                   \
        } else {                                       \
            printf("FAIL %s\n", what);                 \
            failures++;                                \
        }                                              \
    } while (0)

static void expect_ok(ludport_data *d, int rc, const char *what) {
    if (rc == LUDPORT_DATA_OK) {
        printf("ok %s\n", what);
    } else {
        printf("FAIL %s (rc %d, %s: %s)\n", what, rc, ludport_data_error_code(d), ludport_data_error_message(d));
        failures++;
    }
}

static void expect_error(ludport_data *d, int rc, int want_rc, const char *want_code, const char *what) {
    if (rc == want_rc && strcmp(ludport_data_error_code(d), want_code) == 0) {
        printf("ok %s\n", what);
        return;
    }
    printf("FAIL %s (rc %d want %d, code %s want %s: %s)\n", what, rc, want_rc, ludport_data_error_code(d), want_code,
           ludport_data_error_message(d));
    failures++;
}

static void mkdir_p(const char *path) { mkdir(path, 0755); }

static int init_ctx(ludport_data *d, const char *pkey, const char *pfile) {
    ludport_data_options o;
    ludport_data_options_init(&o);
    o.public_key = pkey;
    o.host = "localhost";
    o.port = (unsigned short)port;
    o.ca_pem = ca_pem;
    o.player_file = pfile;
    o.timeout_ms = 8000;
    o.work = workbuf;
    o.work_size = sizeof(workbuf);
    return ludport_data_init(d, &o);
}

static void dir_path(char *out, size_t n, const char *name) {
    snprintf(out, n, "%s/%s", workdir_root, name);
    mkdir_p(out);
}

static void player_path(char *out, size_t n, const char *name) {
    char dir[300];
    dir_path(dir, sizeof(dir), name);
    snprintf(out, n, "%s/player.txt", dir);
}

static int change_first(const char *current, char *next, size_t n, void *user) {
    (void)current;
    (void)user;
    snprintf(next, n, "{\"level\":1,\"best\":10}");
    return 0;
}

static int change_next(const char *current, char *next, size_t n, void *user) {
    double lvl = 0;
    const char *v = current ? ludport_json_get(current, "level") : NULL;
    (void)user;
    if (v) ludport_json_as_number(v, &lvl);
    snprintf(next, n, "{\"level\":%d,\"best\":%d}", (int)lvl + 1, ((int)lvl + 1) * 10);
    return 0;
}

/* Ludport stores values as jsonb, which sorts keys and adds spaces: compare parsed numbers, not text. */
static int level_is(const char *json, int level, int best) {
    double l = -1, b = -1;
    const char *lv = ludport_json_get(json, "level"), *bv = ludport_json_get(json, "best");
    if (!lv || !bv) return 0;
    if (ludport_json_as_number(lv, &l) != 0 || ludport_json_as_number(bv, &b) != 0) return 0;
    return (int)l == level && (int)b == best;
}

static int level_of(const char *json, int *level) {
    double l = -1;
    const char *lv = ludport_json_get(json, "level");
    if (!lv || ludport_json_as_number(lv, &l) != 0) return 0;
    *level = (int)l;
    return 1;
}

/* Finds the id of the device marked "current":true in a devices JSON answer. */
static int current_device_id(const char *json, char *out, size_t n) {
    const char *cur = strstr(json, "\"current\":true");
    const char *p = json, *id = NULL;
    if (!cur) return -1;
    while ((p = strstr(p, "\"id\":\"")) != NULL && p < cur) {
        id = p + 6;
        p += 6;
    }
    if (!id) return -1;
    {
        const char *end = strchr(id, '"');
        size_t len;
        if (!end) return -1;
        len = (size_t)(end - id);
        if (len + 1 > n) return -1;
        memcpy(out, id, len);
        out[len] = '\0';
    }
    return 0;
}

static int copy_file(const char *from, const char *to) {
    FILE *a = fopen(from, "rb"), *b;
    char buf[1024];
    size_t n;
    if (!a) return -1;
    b = fopen(to, "wb");
    if (!b) {
        fclose(a);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof(buf), a)) > 0) fwrite(buf, 1, n, b);
    fclose(a);
    fclose(b);
    return 0;
}


/* ---- TLS room joins (the PSP secure connection's key hello, unchanged protocol) ---- */
static char tls_you[48], tls_shared[2000], tls_err_code[48];
static int tls_err_count = 0;

static void tls_on_message(const ludport_message *m, void *user) {
    (void)user;
    if (strcmp(m->type, "welcome") == 0) {
        ludport_as_text(ludport_get(m->data, "you"), tls_you, sizeof(tls_you));
        if (m->shared.p) ludport_value_text(m->shared, tls_shared, sizeof(tls_shared));
    } else if (strcmp(m->type, "error") == 0) {
        tls_err_count++;
        ludport_as_text(ludport_get(m->data, "code"), tls_err_code, sizeof(tls_err_code));
    }
}

/* Joins a room over TLS with the credentials in pfile (NULL: in memory). Leaves the connection open when c_out is
 * given (the caller polls or sends and closes it); otherwise closes it right away. */
static int tls_join(const char *pfile, const char *room, ludport_client *c_out) {
    ludport_secure_options o;
    ludport_client c;
    int rc;
    tls_you[0] = tls_shared[0] = '\0';
    tls_err_code[0] = '\0';
    tls_err_count = 0;
    ludport_secure_options_init(&o);
    o.host = "localhost"; /* the test certificate's name */
    o.port = (unsigned short)tls_port;
    o.public_key = saved_pk;
    o.name = "PSP";
    o.room = room;
    o.player_file = pfile;
    o.ca_pem = ca_pem;
    rc = ludport_secure_connect(&c, &o, tls_on_message, NULL);
    if (rc == LUDPORT_SECURE_OK) {
        if (c_out) *c_out = c;
        else ludport_close(&c);
    }
    return rc;
}

/* Device id of a device in the list that is not this one (finds one to revoke). 0 when found. */
static int other_device_id(const char *json, char *out, size_t n) {
    const char *p = ludport_json_get(json, "devices");
    out[0] = '\0';
    if (!p) return -1;
    while (*p == ' ' || *p == '[' || *p == ',') p++;
    while (*p == '{') {
        char id[64] = "";
        const char *v = ludport_json_get(p, "id");
        const char *c = ludport_json_get(p, "current");
        const char *next;
        if (v) ludport_json_as_string(v, id, sizeof(id));
        if (id[0] && !(c && strncmp(c, "true", 4) == 0)) {
            snprintf(out, n, "%s", id);
            return 0;
        }
        next = ludport_json_skip(p);
        if (!next) break;
        p = next;
        while (*p == ' ' || *p == ',') p++;
    }
    return -1;
}
int main(int argc, char **argv) {
    ludport_data d;
    ludport_saved s;
    ludport_saved_write w;
    ludport_redeemed r;
    char pfile[320], value[512], next[512], out[8192], id_a[48], id_b[48], code[80], expires[40];
    char rcode[80], rcode2[80], cur_id[80], tmp_path[336];
    int rc, deleted = 0, count = 0;

    if (argc < 8) {
        fprintf(stderr, "usage: test_data_live <port> <ca.pem> <saved_pk> <plain_pk> <workdir> <game_tls_port> <board_pk>\n");
        return 2;
    }
    port = atoi(argv[1]);
    tls_port = atoi(argv[6]);
    {
        FILE *f = fopen(argv[2], "rb");
        size_t n;
        if (!f) return 2;
        n = fread(ca_pem, 1, sizeof(ca_pem) - 1, f);
        fclose(f);
        ca_pem[n] = '\0';
    }
    snprintf(saved_pk, sizeof(saved_pk), "%s", argv[3]);
    snprintf(plain_pk, sizeof(plain_pk), "%s", argv[4]);
    snprintf(workdir_root, sizeof(workdir_root), "%s", argv[5]);
    rc = ludport_secure_init();
    if (rc != LUDPORT_SECURE_OK) {
        fprintf(stderr, "test_data_live: secure init failed: %s\n", ludport_secure_error_code(rc));
        return 2;
    }

    /* ---- 1. first registration, saved identity survives a restart ---- */
    player_path(pfile, sizeof(pfile), "device-a");
    init_ctx(&d, saved_pk, pfile);
    expect_ok(&d, ludport_data_ready(&d), "device A registers / loads");
    snprintf(id_a, sizeof(id_a), "%s", ludport_data_player_id(&d));
    EXPECT(strncmp(id_a, "p_", 2) == 0 && strlen(id_a) > 4, "new player id");

    init_ctx(&d, saved_pk, pfile); /* "restart": a new context on the same player file */
    expect_ok(&d, ludport_data_ready(&d), "restart loads the saved player");
    EXPECT(strcmp(ludport_data_player_id(&d), id_a) == 0, "same player after restart");

    /* ---- 2. first-time key, save, load, update, undo ---- */
    rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
    EXPECT(rc == LUDPORT_DATA_MISSING, "missing key on a fresh player");
    rc = ludport_data_update(&d, "progress", change_first, NULL, value, sizeof(value), next, sizeof(next), &s);
    expect_ok(&d, rc, "first update saves");
    EXPECT(s.version > 0 && s.can_undo == 0, "first save has no undo copy to bring back");
    {
        int v1 = s.version;
        rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
        expect_ok(&d, rc, "get saved value");
        EXPECT(level_is(value, 1, 10) && s.version == v1 && s.can_undo == 0, "loaded value and version");
        rc = ludport_data_update(&d, "progress", change_next, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_ok(&d, rc, "second update");
        EXPECT(s.can_undo == 1, "previous version kept for undo");
        {
            int v2 = s.version;
            EXPECT(level_is(next, 2, 20), "update applied to the stored value");
            rc = ludport_data_undo(&d, "progress", v2, &w);
            expect_ok(&d, rc, "undo");
            rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
            expect_ok(&d, rc, "get after undo");
            EXPECT(level_is(value, 1, 10), "undo brought back the previous value");
            rc = ludport_data_undo(&d, "progress", s.version, &w);
            expect_ok(&d, rc, "undo again returns");
            rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
            expect_ok(&d, rc, "get after second undo");
            EXPECT(level_is(value, 2, 20), "second undo returned to the newer value");
        }
    }

    /* ---- 3. version conflict ---- */
    {
        int cur = s.version;
        rc = ludport_data_set(&d, "progress", "{\"level\":99}", 0, &w);
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "SAVED_DATA_VERSION_CONFLICT", "stale version refused");
        EXPECT(ludport_data_error_current_version(&d) == cur, "conflict reports currentVersion");
        rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
        expect_ok(&d, rc, "value untouched after conflict");
        EXPECT(level_is(value, 2, 20), "conflict did not overwrite");
    }

    /* ---- 4. another device saved first: update reads the newest value ---- */
    {
        ludport_data b;
        char bfile[320], bdir[300];
        dir_path(bdir, sizeof(bdir), "device-b");
        snprintf(bfile, sizeof(bfile), "%s/player.txt", bdir);
        copy_file(pfile, bfile); /* same player credentials, another device */
        init_ctx(&b, saved_pk, bfile);
        rc = ludport_data_get(&b, "progress", &s, value, sizeof(value));
        expect_ok(&b, rc, "second device loads the same player");
        rc = ludport_data_update(&b, "progress", change_next, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_ok(&b, rc, "second device saves");
        EXPECT(level_is(next, 3, 30), "second device applied on the loaded value");
        rc = ludport_data_update(&d, "progress", change_next, NULL, value, sizeof(value), next, sizeof(next), &s);
        expect_ok(&d, rc, "first device updates on top of the other device's save");
        {
            int lvl = 0;
            EXPECT(level_of(next, &lvl) && lvl == 4, "update used the newest stored value");
        }
    }

    /* ---- 5. list, delete, deleteAll, game configuration ---- */
    rc = ludport_data_list(&d, out, sizeof(out));
    expect_ok(&d, rc, "list");
    EXPECT(strstr(out, "\"progress\"") != NULL, "list has the saved key");

    rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
    expect_ok(&d, rc, "get before delete");
    rc = ludport_data_delete(&d, "progress", s.version, &deleted);
    expect_ok(&d, rc, "delete");
    EXPECT(deleted == 1, "delete removed the key");
    rc = ludport_data_delete(&d, "progress", s.version, &deleted);
    expect_ok(&d, rc, "deleting a gone key is not an error");
    EXPECT(deleted == 0, "already-gone delete answers deleted:false");
    rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
    EXPECT(rc == LUDPORT_DATA_MISSING, "deleted key is missing");

    rc = ludport_data_update(&d, "a", change_first, NULL, value, sizeof(value), next, sizeof(next), &s);
    expect_ok(&d, rc, "save a");
    rc = ludport_data_update(&d, "b", change_first, NULL, value, sizeof(value), next, sizeof(next), &s);
    expect_ok(&d, rc, "save b");
    rc = ludport_data_delete_all(&d, &count);
    expect_ok(&d, rc, "delete all");
    EXPECT(count >= 2, "delete all removed the saved keys");
    rc = ludport_data_get(&d, "a", &s, value, sizeof(value));
    EXPECT(rc == LUDPORT_DATA_MISSING, "nothing left after delete all");

    rc = ludport_data_game_get(&d, "season", &s, value, sizeof(value));
    expect_ok(&d, rc, "read game configuration");
    EXPECT(strstr(value, "Harvest") != NULL && s.version >= 1, "game configuration value");
    rc = ludport_data_game_get(&d, "absent", &s, value, sizeof(value));
    EXPECT(rc == LUDPORT_DATA_MISSING, "missing game configuration key");
    rc = ludport_data_game_list(&d, out, sizeof(out));
    expect_ok(&d, rc, "list game configuration");
    EXPECT(strstr(out, "\"season\"") != NULL, "configuration list has the key");

    /* ---- 6. move code to a second device ---- */
    rc = ludport_data_update(&d, "moves", change_first, NULL, value, sizeof(value), next, sizeof(next), &s);
    expect_ok(&d, rc, "save before moving");
    rc = ludport_data_move_code(&d, code, sizeof(code), expires, sizeof(expires));
    expect_ok(&d, rc, "move code");
    EXPECT(strlen(code) == 9 && code[4] == '-' && expires[0] != '\0', "move code shape and expiry");

    player_path(pfile, sizeof(pfile), "device-m");
    init_ctx(&d, saved_pk, pfile);
    rc = ludport_data_redeem(&d, code, &r);
    expect_ok(&d, rc, "redeem move code on a new device");
    EXPECT(r.is_recovery == 0 && r.has_previous == 0, "move redemption flags");
    EXPECT(strcmp(ludport_data_player_id(&d), id_a) == 0, "new device is the same player");
    {
        char mfile[320];
        snprintf(mfile, sizeof(mfile), "%s", pfile);
        rc = ludport_data_get(&d, "moves", &s, value, sizeof(value));
        expect_ok(&d, rc, "moved device loads saved progress");
        EXPECT(level_is(value, 1, 10), "progress matches");
        snprintf(id_b, sizeof(id_b), "%s", ludport_data_player_id(&d));
        (void)mfile;
    }
    /* A used move code does not work on a third device. */
    {
        ludport_data c;
        char cfile[320];
        player_path(cfile, sizeof(cfile), "device-used");
        init_ctx(&c, saved_pk, cfile);
        rc = ludport_data_redeem(&c, code, &r);
        expect_error(&c, rc, LUDPORT_DATA_SERVER, "PLAYER_CODE_INVALID", "used move code refused");
    }
    /* A made-up code. */
    {
        ludport_data c;
        char cfile[320];
        player_path(cfile, sizeof(cfile), "device-badcode");
        init_ctx(&c, saved_pk, cfile);
        rc = ludport_data_redeem(&c, "AAAA-BBBB", &r);
        expect_error(&c, rc, LUDPORT_DATA_SERVER, "PLAYER_CODE_INVALID", "unknown code refused");
    }

    /* ---- 7. recovery code: create, confirm, redeem on a third device, old code stops working ---- */
    rc = ludport_data_recovery_code(&d, rcode, sizeof(rcode));
    expect_ok(&d, rc, "recovery code");
    EXPECT(strlen(rcode) == 14, "recovery code length"); /* 12 symbols, ABCD-EFGH-JKLM */
    rc = ludport_data_confirm_recovery_code(&d, rcode);
    expect_ok(&d, rc, "confirm recovery code");

    player_path(pfile, sizeof(pfile), "device-r");
    init_ctx(&d, saved_pk, pfile);
    rc = ludport_data_redeem(&d, rcode, &r);
    expect_ok(&d, rc, "redeem recovery code");
    EXPECT(r.is_recovery == 1 && r.has_recovery_code == 1 && strcmp(r.recovery_code, rcode) != 0,
           "recovery completed and gave a new recovery code");
    EXPECT(strcmp(ludport_data_player_id(&d), id_a) == 0, "recovered device is the same player");
    snprintf(rcode2, sizeof(rcode2), "%s", r.recovery_code);
    rc = ludport_data_get(&d, "moves", &s, value, sizeof(value));
    expect_ok(&d, rc, "recovered device loads progress");
    {
        ludport_data old;
        char ofile[320];
        player_path(ofile, sizeof(ofile), "device-oldcode");
        init_ctx(&old, saved_pk, ofile);
        rc = ludport_data_redeem(&old, rcode, &r);
        expect_error(&old, rc, LUDPORT_DATA_SERVER, "PLAYER_CODE_INVALID", "spent recovery code refused");
    }

    /* ---- 8. devices: list, revoke the original, revoked device is refused and keeps its file ---- */
    rc = ludport_data_devices(&d, out, sizeof(out));
    expect_ok(&d, rc, "devices");
    EXPECT(strstr(out, "\"hasRecoveryCode\":true") != NULL && strstr(out, "\"original\"") != NULL,
           "device list shows the original device and a recovery code");
    rc = ludport_data_revoke_device(&d, "original");
    expect_ok(&d, rc, "revoke the original device");
    {
        /* Device A still holds the original credentials: it must fail and must not become a new player. */
        char afile[320];
        player_path(afile, sizeof(afile), "device-a");
        init_ctx(&d, saved_pk, afile);
        rc = ludport_data_ready(&d);
        expect_ok(&d, rc, "revoked device still loads its file");
        rc = ludport_data_get(&d, "moves", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "PLAYER_AUTH_FAILED", "revoked credential refused");
        EXPECT(strcmp(ludport_data_player_id(&d), id_a) == 0, "revoked device keeps its player id");
        init_ctx(&d, saved_pk, afile); /* restart: same failure, no new player */
        rc = ludport_data_get(&d, "moves", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "PLAYER_AUTH_FAILED", "still refused after restart");
        EXPECT(strcmp(ludport_data_player_id(&d), id_a) == 0, "no new player after restart");
    }

    /* ---- 9. removing this device forgets the player here ---- */
    {
        char rfile[320];
        player_path(rfile, sizeof(rfile), "device-r");
        init_ctx(&d, saved_pk, rfile);
        rc = ludport_data_devices(&d, out, sizeof(out));
        expect_ok(&d, rc, "devices on the recovered device");
        if (current_device_id(out, cur_id, sizeof(cur_id)) == 0) {
            rc = ludport_data_revoke_device(&d, cur_id);
            expect_ok(&d, rc, "revoke this device");
            EXPECT(strcmp(ludport_data_player_id(&d), "") == 0, "current device forgot its player");
            EXPECT(access(rfile, F_OK) != 0, "player file removed when forgotten");
        } else {
            printf("FAIL could not find the current device id in %s\n", out);
            failures++;
        }
        snprintf(tmp_path, sizeof(tmp_path), "%s.replaced", rfile);
        (void)tmp_path;
    }

    /* ---- 10. saved data switched off for the game ---- */
    {
        char pfile_off[320];
        player_path(pfile_off, sizeof(pfile_off), "device-off");
        init_ctx(&d, plain_pk, pfile_off);
        rc = ludport_data_get(&d, "progress", &s, value, sizeof(value));
        expect_error(&d, rc, LUDPORT_DATA_SERVER, "SAVED_DATA_OFF", "game without saved data refuses");
        EXPECT(ludport_data_player_id(&d)[0] == '\0', "no player id when saved data is off");
    }


    /* ---- 11. secure room joins (TLS key hello) with moved, recovered and revoked credentials, kept worlds ---- */
    {
        ludport_client c;
        char mfile[320], tfile[320], rfile2[320], rev_id[64];
        unsigned char buf[32];
        ludport_values v;
        int tries;

        /* The moved device (device-m) joins over TLS as the same player; a kept-world room gives its shared state. */
        player_path(mfile, sizeof(mfile), "device-m");
        init_ctx(&d, saved_pk, mfile);
        rc = tls_join(mfile, "PSPWORLD", &c);
        EXPECT(rc == LUDPORT_SECURE_OK, "moved device joins a secure room over TLS");
        EXPECT(tls_shared[0] == '{', "welcome carries the kept world's shared state");
        EXPECT(strcmp(tls_you, id_a) == 0, "moved device is the same player in the room");
        /* Change the world through the room's shared state, leave, and come back: the world keeps it. */
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_int(&v, "seed", 7);
        EXPECT(ludport_set_shared(&c, &v) == 0, "set shared state");
        ludport_poll(&c, tls_on_message, NULL, 200);
        ludport_close(&c);
        tls_shared[0] = '\0';
        for (tries = 0; tries < 10 && strstr(tls_shared, "\"seed\":7") == NULL; tries++) {
            usleep(300000);
            rc = tls_join(mfile, "PSPWORLD", &c);
            if (rc == LUDPORT_SECURE_OK) ludport_close(&c);
        }
        EXPECT(strstr(tls_shared, "\"seed\":7") != NULL, "kept world gives the shared state back on the next join");

        /* A second world opens; a third is refused by the game's world limit (no retry, error reaches the game). */
        rc = tls_join(mfile, "WORLDTWO", NULL);
        EXPECT(rc == LUDPORT_SECURE_OK, "second kept world opens");
        rc = tls_join(mfile, "WORLDTHREE", NULL);
        EXPECT(rc == LUDPORT_SECURE_SERVER_ERROR, "third kept world is refused");
        EXPECT(tls_err_count == 1 && strcmp(tls_err_code, "WORLD_LIMIT_REACHED") == 0,
               "WORLD_LIMIT_REACHED reaches the game once, with no retry");

        /* A recovery code from this device makes a new device (device-t): it joins over TLS as the same player. */
        rc = ludport_data_recovery_code(&d, rcode, sizeof(rcode));
        expect_ok(&d, rc, "recovery code from the moved device");
        rc = ludport_data_confirm_recovery_code(&d, rcode);
        expect_ok(&d, rc, "confirm that recovery code");
        player_path(tfile, sizeof(tfile), "device-t");
        init_ctx(&d, saved_pk, tfile);
        rc = ludport_data_redeem(&d, rcode, &r);
        expect_ok(&d, rc, "recover onto a third device");
        rc = tls_join(tfile, "PSPWORLD", NULL);
        EXPECT(rc == LUDPORT_SECURE_OK, "recovered device joins a secure room over TLS");
        EXPECT(strcmp(tls_you, id_a) == 0, "recovered device is the same player in the room");
        EXPECT(strstr(tls_shared, "\"seed\":7") != NULL, "recovered device gets the kept world's shared state");

        /* Revoke the moved device from the recovered one: its TLS join is refused and its file is kept. */
        rc = ludport_data_devices(&d, out, sizeof(out));
        expect_ok(&d, rc, "devices on the recovered device");
        if (other_device_id(out, rev_id, sizeof(rev_id)) == 0) {
            rc = ludport_data_revoke_device(&d, rev_id);
            expect_ok(&d, rc, "revoke the moved device");
        } else {
            printf("FAIL could not find another device to revoke in %s\n", out);
            failures++;
        }
        rc = tls_join(mfile, "PSPWORLD", NULL);
        EXPECT(rc == LUDPORT_SECURE_PLAYER_REJECTED, "revoked moved device is refused over TLS");
        EXPECT(tls_err_count == 1 && strcmp(tls_err_code, "PLAYER_AUTH_FAILED") == 0, "PLAYER_AUTH_FAILED reaches the game");
        /* A game with saved data: the TLS error frame carries newPlayerAllowed:false, so the game is never offered a
         * new player in place of this one (test_world_join "saved"/"plain" cover the library's side). */
        EXPECT(ludport_secure_new_player_allowed() == 0, "refused device in a saved-data game is not offered a new player");
        {
            char kept_id[48], kept_secret[160];
            snprintf(rfile2, sizeof(rfile2), "%s", mfile);
            EXPECT(ludport_store_read_player(rfile2, saved_pk, kept_id, sizeof(kept_id), kept_secret, sizeof(kept_secret)) ==
                       LUDPORT_STORE_FOUND && strcmp(kept_id, id_a) == 0,
                   "revoked device keeps its saved credentials");
        }
        /* The original device was revoked earlier: its TLS join is refused the same way. */
        {
            char afile[320];
            player_path(afile, sizeof(afile), "device-a");
            rc = tls_join(afile, "PSPWORLD", NULL);
            EXPECT(rc == LUDPORT_SECURE_PLAYER_REJECTED, "revoked original device is refused over TLS");
        }
    }

    /* ---- 12. global leaderboards: a game without saved data (argv[7]), two devices, no room ---- */
    {
        ludport_score sc;
        ludport_standing rows[10], you;
        char lfile[320], lfile2[320];
        int n = 0, removed = 0;
        player_path(lfile, sizeof(lfile), "board-a");
        player_path(lfile2, sizeof(lfile2), "board-b");
        init_ctx(&d, argv[7], lfile);
        expect_ok(&d, ludport_leaderboard_top(&d, "fastest-lap", 10, 0, rows, &n, &you), "an empty leaderboard");
        EXPECT(n == 0 && you.rank == 0 && ludport_data_player_id(&d)[0] == '\0', "looking registers no player");
        expect_ok(&d, ludport_leaderboard_submit(&d, "fastest-lap", 61200, "Ada \xE2\x98\x85", &sc), "first score");
        EXPECT(sc.improved && sc.entries == 1 && sc.you.rank == 1 && strcmp(sc.you.name, "Ada \xE2\x98\x85") == 0,
               "first place, UTF-8 name");
        init_ctx(&d, argv[7], lfile2);
        expect_ok(&d, ludport_leaderboard_submit(&d, "fastest-lap", 59900.25, NULL, &sc), "a faster player");
        EXPECT(sc.you.rank == 1 && sc.you.score == 59900.25 && sc.entries == 2, "lower is better");
        init_ctx(&d, argv[7], lfile); /* a restart */
        expect_ok(&d, ludport_leaderboard_submit(&d, "fastest-lap", 70000, NULL, &sc), "a slower lap");
        EXPECT(!sc.improved && sc.you.rank == 2 && sc.you.score == 61200, "the best stays");
        expect_ok(&d, ludport_leaderboard_top(&d, "fastest-lap", 10, 0, rows, &n, &you), "the top");
        EXPECT(n == 2 && rows[0].score == 59900.25 && rows[1].is_you && you.rank == 2, "both players, own row marked");
        expect_ok(&d, ludport_leaderboard_remove_mine(&d, &removed), "remove own scores");
        EXPECT(removed == 1, "one removed");
        expect_error(&d, ludport_leaderboard_submit(&d, "nope", 1, NULL, NULL), LUDPORT_DATA_SERVER,
                     "LEADERBOARD_NOT_FOUND", "unknown leaderboard");
    }

    if (failures) {
        printf("test_data_live: %d checks FAILED\n", failures);
        return 1;
    }
    printf("test_data_live: all checks passed\n");
    return 0;
}

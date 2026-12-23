/*
 * Host test for the secure join's kept-world behaviour (ADR 0044), against a scripted mock TLS game server
 * (tests/native-devices/psp-data/world-join.ts). Needs no real server and no PSP.
 *
 * Usage: test_world_join <port> <ca.pem> <flaky|down|owner>
 *   flaky  the server answers WORLD_UNAVAILABLE twice, then welcomes: the join succeeds after 1 + 2 s, the game
 *          never sees the two failed attempts, and the welcome arrives (3 connections).
 *   down   the server always answers WORLD_UNAVAILABLE: four attempts after 1 + 2 + 3 s, the game sees exactly one
 *          error (the last one) with the server's message and fix, and the join returns SERVER_ERROR.
 *   owner  the room loses its world (NODE_UNAVAILABLE): the join succeeds, the error reaches the game, and the
 *          next poll fails so the game reconnects to the room's new owner.
 *   saved  PLAYER_AUTH_FAILED with newPlayerAllowed:false (a game with saved data): refused, not retried, the
 *          library reports that no new player may be started in the saved player's place.
 *   plain  PLAYER_AUTH_FAILED without that flag: refused, not retried, a new player would be allowed.
 *   line   a new player waits in line first. Their id and secret come after the connect returned, when the texts of the
 *          options are gone, and are still saved in the right file.
 *   memory without a file, but with options.player: the same player on the next connection, a new one after a refusal.
 *   moved  the callback follows ROOM_ON_OTHER_SERVER itself: it closes the connection and opens the next one.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ludport_secure.h"
#include "ludport_store.h"

static int failures = 0;
#define CHECK(cond, what)                                           \
    do {                                                            \
        if (!(cond)) {                                              \
            fprintf(stderr, "test_world_join: FAIL %s\n", what);    \
            failures++;                                             \
        }                                                           \
    } while (0)

static int welcomes = 0, errors = 0;
static char err_code[48] = "", err_msg[160] = "", err_fix[200] = "";

static void on_message(const ludport_message *m, void *user) {
    (void)user;
    if (strcmp(m->type, "welcome") == 0) {
        welcomes++;
    } else if (strcmp(m->type, "error") == 0) {
        errors++;
        ludport_as_text(ludport_get(m->data, "code"), err_code, sizeof(err_code));
        ludport_as_text(ludport_get(m->data, "message"), err_msg, sizeof(err_msg));
        ludport_as_text(ludport_get(m->data, "fix"), err_fix, sizeof(err_fix));
    }
}

/* Follows a redirect to the same server, inside the callback. */
static ludport_client c;
static ludport_secure_options o;
static int moved = -1;
static void on_moved(const ludport_message *m, void *user) {
    on_message(m, user);
    if (strcmp(m->type, "left") == 0) failures++; /* from the connection that was closed */
    if (strcmp(m->type, "error") != 0) return;
    ludport_close(&c);
    moved = ludport_secure_connect(&c, &o, on_message, NULL);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char ca_pem[8192];

static int load_ca(const char *path) {
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return -1;
    n = fread(ca_pem, 1, sizeof(ca_pem) - 1, f);
    fclose(f);
    ca_pem[n] = '\0';
    return n > 0 ? 0 : -1;
}

int main(int argc, char **argv) {
    ludport_secure_player player = {{0}, {0}};
    char key[40] = "pk_worldjointest0000000000", file[] = "/tmp/ludport-world-join-XXXXXX", path[80] = "";
    const char *mode;
    long long t0, dt;
    int err;

    if (argc < 4) {
        fprintf(stderr, "usage: test_world_join <port> <ca.pem> <flaky|down|owner|saved|plain|line|memory|moved>\n");
        return 2;
    }
    mode = argv[3];
    if (load_ca(argv[2]) != 0) {
        fprintf(stderr, "test_world_join: cannot read %s\n", argv[2]);
        return 2;
    }
    ludport_secure_options_init(&o);
    o.host = "localhost";
    o.port = (unsigned short)atoi(argv[1]);
    o.public_key = key;
    o.name = "PSP";
    o.room = "PSPWORLD";
    o.player_file = NULL; /* in memory: a fresh registration every run, nothing written to disk */
    o.ca_pem = ca_pem;
    o.timeout_ms = 6000;
    if (strcmp(mode, "memory") == 0) o.player = &player;
    if (strcmp(mode, "line") == 0) {
        if (!mkdtemp(file)) return 2;
        snprintf(path, sizeof(path), "%s/player.txt", file);
        o.player_file = path;
        o.wait_in_line = 1;
    }

    t0 = now_ms();
    err = ludport_secure_connect(&c, &o, strcmp(mode, "moved") == 0 ? on_moved : on_message, NULL);
    dt = now_ms() - t0;

    if (strcmp(mode, "flaky") == 0) {
        CHECK(err == LUDPORT_SECURE_OK, "flaky: join succeeds after retries");
        CHECK(welcomes == 1, "flaky: welcome reached the game once");
        CHECK(errors == 0, "flaky: the game never saw the failed attempts");
        CHECK(dt >= 2900 && dt < 8000, "flaky: waited 1 + 2 s before the third attempt");
        if (err == LUDPORT_SECURE_OK) ludport_close(&c);
    } else if (strcmp(mode, "down") == 0) {
        CHECK(err == LUDPORT_SECURE_SERVER_ERROR, "down: join reports the server's error");
        CHECK(welcomes == 0, "down: no welcome");
        CHECK(errors == 1, "down: the game sees exactly one error (the last attempt)");
        CHECK(strcmp(err_code, "WORLD_UNAVAILABLE") == 0, "down: code is WORLD_UNAVAILABLE");
        CHECK(strstr(err_msg, "keeps its world") != NULL, "down: server message passed through");
        CHECK(strstr(err_fix, "few seconds") != NULL, "down: server fix passed through");
        CHECK(dt >= 5900, "down: waited 1 + 2 + 3 s over four attempts");
    } else if (strcmp(mode, "saved") == 0 || strcmp(mode, "plain") == 0) {
        CHECK(err == LUDPORT_SECURE_PLAYER_REJECTED, "rejected: PLAYER_AUTH_FAILED is terminal and not retried");
        CHECK(errors == 1 && strcmp(err_code, "PLAYER_AUTH_FAILED") == 0, "rejected: the error reaches the game once");
        CHECK(ludport_secure_new_player_allowed() == (strcmp(mode, "plain") == 0 ? 1 : 0),
              "rejected: newPlayerAllowed follows the server's answer (false for a game with saved data)");
    } else if (strcmp(mode, "line") == 0) {
        char id[48], secret[160], saved[80];
        int polls;
        CHECK(err == LUDPORT_SECURE_WAITING, "line: waiting");
        strcpy(saved, path);
        memset(path, 'x', sizeof(path) - 1); /* the game's own texts are gone by now */
        memset(key, 'x', sizeof(key) - 1);
        for (polls = 0; polls < 30 && !welcomes; polls++)
            if (ludport_poll(&c, on_message, NULL, 100) < 0) break;
        CHECK(welcomes == 1 && ludport_secure_player_saved(&c), "line: in the room, and the player is saved");
        CHECK(ludport_store_read_player(saved, "pk_worldjointest0000000000", id, sizeof(id), secret, sizeof(secret)) == LUDPORT_STORE_FOUND &&
                  strcmp(id, "p_mock") == 0,
              "line: in the file the game named, for its own game");
        ludport_close(&c);
        remove(saved);
        rmdir(file);
    } else if (strcmp(mode, "memory") == 0) {
        CHECK(err == LUDPORT_SECURE_OK && strcmp(player.id, "p_mock") == 0, "memory: kept after the first join");
        ludport_close(&c);
        CHECK(ludport_secure_connect(&c, &o, on_message, NULL) == LUDPORT_SECURE_OK, "memory: the same player again");
        ludport_close(&c);
        CHECK(ludport_secure_connect(&c, &o, on_message, NULL) == LUDPORT_SECURE_PLAYER_REJECTED, "memory: refused");
        CHECK(player.id[0] == '\0' && player.secret[0] == '\0', "memory: a refused player is forgotten");
        CHECK(ludport_secure_connect(&c, &o, on_message, NULL) == LUDPORT_SECURE_OK, "memory: a new player");
        ludport_close(&c);
    } else if (strcmp(mode, "moved") == 0) {
        CHECK(err == LUDPORT_SECURE_OK && moved == LUDPORT_SECURE_OK, "moved: both connects report the new connection");
        CHECK(errors == 1 && welcomes == 1, "moved: one redirect, one welcome");
        CHECK(ludport_poll(&c, on_message, NULL, 50) >= 0, "moved: the new connection works");
        ludport_close(&c);
    } else if (strcmp(mode, "owner") == 0) {
        int r = 0, polls = 0, closed = 0;
        CHECK(err == LUDPORT_SECURE_OK, "owner: join succeeds");
        for (polls = 0; polls < 30 && !closed; polls++) {
            r = ludport_poll(&c, on_message, NULL, 100);
            if (r < 0) closed = 1;
        }
        CHECK(errors == 1 && strcmp(err_code, "NODE_UNAVAILABLE") == 0, "owner: NODE_UNAVAILABLE reaches the game");
        CHECK(closed, "owner: the connection closes so the game reconnects");
        if (err == LUDPORT_SECURE_OK) ludport_close(&c);
    } else {
        fprintf(stderr, "test_world_join: unknown mode %s\n", mode);
        return 2;
    }
    if (failures) return 1;
    printf("WORLD-JOIN-OK %s\n", mode);
    return 0;
}

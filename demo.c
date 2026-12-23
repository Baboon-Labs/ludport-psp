/*
 * Demo: joins a game over plaintext TCP as an ephemeral guest, moves in a circle, prints what it receives.
 * Host build:  make && ./build/ludport_demo <host> <port> <publicKey> [seconds] [room] [here]
 * "here" stays on this server even when another one is closer (use "" as the room to join any open one).
 * No player secret or durable identity is issued, stored or sent; each run is a new guest.
 * On PSP, call the same functions after initialising networking (see psp/README.md).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ludport_client.h"

static int joined = 0;
static int retry_ready = 0;
static char retry_host[128];
static char retry_region[48];
static unsigned short retry_port = 0;

static void on_message(const ludport_message *m, void *user) {
    char text[2000];
    (void)user;
    if (strcmp(m->type, "welcome") == 0) {
        char room[40];
        joined = 1;
        if (ludport_as_text(ludport_get(m->data, "room"), room, sizeof(room)) == 0) printf("JOINED room=%s\n", room);
    } else if (strcmp(m->type, "error") == 0) {
        char code[48] = "", fix[256] = "";
        ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
        ludport_as_text(ludport_get(m->data, "fix"), fix, sizeof(fix));
        printf("ERROR %s: %s\n", code, fix);
        if ((strcmp(code, "ROOM_ON_OTHER_SERVER") == 0 || strcmp(code, "REGION_NOT_ALLOWED") == 0) &&
            ludport_error_route(m, retry_host, sizeof(retry_host), &retry_port, retry_region, sizeof(retry_region)) == 0) {
            retry_ready = 1;
        }
    } else {
        printf("RECV %s\n", ludport_message_text(m, text, sizeof(text)));
    }
    fflush(stdout);
}

int main(int argc, char **argv) {
    ludport_client c;
    int seconds, i, attempt;
    const char *host;
    unsigned short port;
    const char *room;
    if (argc < 4) {
        fprintf(stderr, "usage: %s <host> <port> <publicKey> [seconds] [room] [here]\n", argv[0]);
        return 2;
    }
    host = argv[1];
    port = (unsigned short)atoi(argv[2]);
    seconds = argc > 4 ? atoi(argv[4]) : 3;
    room = argc > 5 && argv[5][0] ? argv[5] : NULL;

    /* The server may name another one: closer to the player, or hosting the room. Follow it once, never in circles. */
    for (attempt = 0; attempt < 2; attempt++) {
        retry_ready = 0;
        if (ludport_connect(&c, host, port) != 0) {
            fprintf(stderr, "could not connect\n");
            return 1;
        }
        if (ludport_wait_challenge(&c, 3000) != 0) {
            ludport_close(&c);
            fprintf(stderr, "no challenge from server\n");
            return 1;
        }
        if (argc > 6 && strcmp(argv[6], "here") == 0) ludport_stay_here(&c);
        ludport_register(&c, argv[3], "PSP Demo", room);
        for (i = 0; i < seconds * 10; i++) {
            unsigned char buf[32];
            ludport_values v;
            if (ludport_poll(&c, on_message, NULL, 100) < 0) break;
            if (retry_ready) break;
            if (joined) {
                ludport_values_start(&v, buf, sizeof(buf));
                ludport_put_int(&v, "x", 320 + (long)(100 * cos(i / 5.0)));
                ludport_put_int(&v, "y", 200 + (long)(100 * sin(i / 5.0)));
                ludport_set_me(&c, &v);
            }
        }
        ludport_close(&c);
        if (joined || !retry_ready || attempt == 1) break;
        printf("RETRY host=%s port=%u region=%s\n", retry_host, (unsigned)retry_port, retry_region);
        fflush(stdout);
        host = retry_host;
        port = retry_port;
    }
    return joined ? 0 : 1;
}

/*
 * Secure demo: joins a game over TLS 1.3 (ludport_secure_connect), moves in a circle, prints what it receives.
 * Host build: make -f Makefile.secure, then
 *   ./build/ludport_secure_demo --host your-server.ludport.com --key pk_... [--port 8790] [--player FILE] [--room CODE]
 *                               [--ca FILE] [--seconds N] [--name NAME] [--twice] [--clock UNIX_SECONDS] [--here]
 *                               [--wait]
 * --ca trusts that PEM file instead of the built-in roots (local test servers). --twice connects a second time
 * (session resumption). --clock pretends the device clock shows that time (tests the clock check).
 * --wait waits in line when the game is full, prints PLACE n, and takes the seat when it is its turn.
 * It follows one redirect to a closer server (RETRY host=... port=...); --here stays on the server it was given.
 * Output lines: RESULT <code>, INFO ..., JOINED room=..., RECV <json>, MOVED n. Never prints a player secret.
 *
 * HTTPS mode (ludport_https_send): --https METHOD PATH [--body JSON] [--auth VALUE] [--buffer BYTES] with --host,
 * --port (default 443) and --ca. Prints RESULT, INFO, STATUS <http status> and BODY <body>. --twice sends it twice.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ludport_secure.h"
#include "mbedtls/platform_time.h"

void ludport_secure_test_set_clock(mbedtls_time_t (*fn)(mbedtls_time_t *));


static long fake_clock = 0;
static mbedtls_time_t fixed_clock(mbedtls_time_t *out) {
    if (out) *out = (mbedtls_time_t)fake_clock;
    return (mbedtls_time_t)fake_clock;
}

/* Where the server's last error sends this player (ludport_error_route_tls). */
static char route_host[64];
static unsigned short route_port = 0;

static int joined;

static void on_message(const ludport_message *m, void *user) {
    char text[2000];
    (void)user;
    if (strcmp(m->type, "welcome") == 0) {
        char room[40] = "", you[48] = "";
        joined = 1;
        ludport_as_text(ludport_get(m->data, "room"), room, sizeof(room));
        ludport_as_text(ludport_get(m->data, "you"), you, sizeof(you));
        printf("JOINED room=%s you=%s\n", room, you);
    } else if (strcmp(m->type, "error") == 0) {
        char code[48] = "", fix[256] = "";
        ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
        ludport_as_text(ludport_get(m->data, "fix"), fix, sizeof(fix));
        printf("ERROR %s: %s\n", code, fix);
        ludport_error_route_tls(m, route_host, sizeof(route_host), &route_port, NULL, 0);
    } else {
        printf("RECV %s\n", ludport_message_text(m, text, sizeof(text)));
    }
    fflush(stdout);
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    if (buf) buf[n] = '\0';
    fclose(f);
    return buf;
}

static int run(const ludport_secure_options *o, double seconds) {
    ludport_client c;
    ludport_secure_info info;
    int err, moves = 0;
    time_t end;
    joined = 0;
    err = ludport_secure_connect(&c, o, on_message, NULL);
    ludport_secure_last_info(&info);
    printf("RESULT %s\n", ludport_secure_error_code(err));
    printf("INFO version=%s cipher=%s handshake_ms=%lu resumed=%d mbedtls_error=-0x%04x verify_flags=0x%x "
           "heap_now=%lu heap_peak=%lu\n",
           info.tls_version, info.cipher_suite, info.handshake_ms, info.resumed, (unsigned)-info.mbedtls_error,
           info.verify_flags, info.heap_now, info.heap_peak);
    while (err == LUDPORT_SECURE_WAITING && !joined) {
        static int shown;
        if (ludport_line_place(&c) != shown) {
            shown = ludport_line_place(&c);
            printf("PLACE %d\n", shown);
            fflush(stdout);
        }
        if (ludport_is_my_turn(&c)) ludport_take_seat(&c);
        if (ludport_poll(&c, on_message, NULL, 50) < 0) {
            ludport_close(&c);
            return 1;
        }
    }
    if (joined) printf("PLAYER_SAVED %d\n", ludport_secure_player_saved(&c));
    if (err < 0) {
        printf("MESSAGE %s\nFIX %s\n", ludport_secure_error_message(err), ludport_secure_error_fix(err));
        if (err == LUDPORT_SECURE_CLOCK_WRONG) printf("DEVICE_DATE %s\n", ludport_secure_device_date());
        if (err == LUDPORT_SECURE_PLAYER_REJECTED) printf("NEW_PLAYER_ALLOWED %d\n", ludport_secure_new_player_allowed());
        fflush(stdout);
        return 1;
    }
    fflush(stdout);
    end = time(NULL) + (time_t)seconds;
    while (time(NULL) < end) {
        unsigned char buf[32];
        ludport_values v;
        double t = (double)moves / 10.0;
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_int(&v, "x", 320 + (long)(100 * cos(t)));
        ludport_put_int(&v, "y", 200 + (long)(100 * sin(t)));
        if (ludport_set_me(&c, &v) != 0) break;
        moves++;
        if (ludport_poll(&c, on_message, NULL, 100) < 0) break;
    }
    printf("MOVED %d\n", moves);
    fflush(stdout);
    ludport_close(&c);
    return 0;
}

static int run_https(const ludport_https_request *rq, size_t buffer) {
    ludport_https_response rs;
    ludport_secure_info info;
    int err;
    memset(&rs, 0, sizeof(rs));
    rs.body = (char *)malloc(buffer);
    rs.body_size = buffer;
    if (!rs.body) return 2;
    err = ludport_https_send(rq, &rs);
    ludport_secure_last_info(&info);
    printf("RESULT %s\n", ludport_secure_error_code(err));
    printf("INFO version=%s cipher=%s handshake_ms=%lu resumed=%d mbedtls_error=-0x%04x verify_flags=0x%x\n",
           info.tls_version, info.cipher_suite, info.handshake_ms, info.resumed, (unsigned)-info.mbedtls_error,
           info.verify_flags);
    printf("STATUS %d\nBODY_LEN %lu\nBODY %s\n", rs.status, (unsigned long)rs.body_len, rs.body);
    if (err != LUDPORT_SECURE_OK) printf("MESSAGE %s\nFIX %s\n", ludport_secure_error_message(err), ludport_secure_error_fix(err));
    if (err == LUDPORT_SECURE_CLOCK_WRONG) printf("DEVICE_DATE %s\n", ludport_secure_device_date());
    fflush(stdout);
    free(rs.body);
    return err == LUDPORT_SECURE_OK ? 0 : 1;
}

int main(int argc, char **argv) {
    ludport_secure_options o;
    ludport_https_request rq;
    double seconds = 2;
    int i, twice = 0, rc, https = 0;
    size_t buffer = 16384;
    char *ca = NULL;
    ludport_https_request_init(&rq);
    ludport_secure_options_init(&o);
    o.name = "Secure Demo";
    for (i = 1; i < argc; i++) {
        const char *k = argv[i], *v;
        if (strcmp(k, "--twice") == 0) {
            twice = 1;
            continue;
        }
        if (strcmp(k, "--wait") == 0) {
            o.wait_in_line = 1;
            continue;
        }
        if (strcmp(k, "--here") == 0) {
            o.stay_here = 1;
            continue;
        }
        v = i + 1 < argc ? argv[++i] : "";
        if (strcmp(k, "--https") == 0) {
            https = 1;
            rq.method = v;
            rq.path = i + 1 < argc ? argv[++i] : "";
        } else if (strcmp(k, "--body") == 0) {
            rq.body = v;
            rq.body_len = strlen(v);
        } else if (strcmp(k, "--auth") == 0) rq.authorization = v;
        else if (strcmp(k, "--buffer") == 0) buffer = (size_t)atol(v);
        else if (strcmp(k, "--host") == 0) o.host = rq.host = v;
        else if (strcmp(k, "--port") == 0) o.port = rq.port = (unsigned short)atoi(v);
        else if (strcmp(k, "--key") == 0) o.public_key = v;
        else if (strcmp(k, "--name") == 0) o.name = v;
        else if (strcmp(k, "--room") == 0) o.room = v;
        else if (strcmp(k, "--player") == 0) o.player_file = v;
        else if (strcmp(k, "--seconds") == 0) seconds = atof(v);
        else if (strcmp(k, "--clock") == 0) {
            fake_clock = atol(v);
            ludport_secure_test_set_clock(fixed_clock);
        } else if (strcmp(k, "--ca") == 0) {
            ca = read_file(v);
            if (!ca) {
                fprintf(stderr, "cannot read %s\n", v);
                return 2;
            }
            o.ca_pem = rq.ca_pem = ca;
        } else {
            fprintf(stderr, "unknown option %s\n", k);
            return 2;
        }
    }
    if (https) {
        rc = run_https(&rq, buffer);
        if (rc == 0 && twice) rc = run_https(&rq, buffer);
    } else {
        rc = run(&o, seconds);
        if (rc != 0 && route_port) {
            printf("RETRY host=%s port=%u\n", route_host, (unsigned)route_port);
            o.host = route_host;
            o.port = route_port;
            rc = run(&o, seconds);
        }
        if (rc == 0 && twice) rc = run(&o, seconds);
    }
    free(ca);
    return rc;
}

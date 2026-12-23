/*
 * Host tests for the secure connection that need no Ludport server:
 * - every error has a code, a message and a fix; the clock error's code is PSP_CLOCK_WRONG;
 * - the randomness source starts with its health tests and gives different output each time;
 * - a device clock before the build date is refused before any network traffic;
 * - missing options and an unreachable server give their own errors;
 * - a server that answers in plaintext (not TLS) fails the handshake, and no hello is ever sent in the clear;
 * - each built-in Let's Encrypt root verifies a real intermediate it signed (RSA-4096 and P-384 signatures).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "ludport_entropy.h"
#include "ludport_secure.h"
#include "mbedtls/platform_time.h"
#include "psa/crypto.h"

void ludport_secure_test_set_clock(mbedtls_time_t (*fn)(mbedtls_time_t *));

static int failures = 0;
#define CHECK(cond, what)                                   \
    do {                                                    \
        if (!(cond)) {                                      \
            fprintf(stderr, "test_secure: FAIL %s\n", what); \
            failures++;                                     \
        }                                                   \
    } while (0)

static mbedtls_time_t year_2001(mbedtls_time_t *out) {
    mbedtls_time_t t = 978307200; /* 2001-01-01 */
    if (out) *out = t;
    return t;
}

static mbedtls_time_t dec_2026(mbedtls_time_t *out) {
    mbedtls_time_t t = 1797811200; /* 2026-12-21 */
    if (out) *out = t;
    return t;
}

static void base_options(ludport_secure_options *o, unsigned short port) {
    ludport_secure_options_init(o);
    o->host = "localhost";
    o->port = port;
    o->public_key = "pk_test";
    o->timeout_ms = 3000;
}

/* A listener on 127.0.0.1 with a free port. */
static int listen_any(unsigned short *port) {
    struct sockaddr_in sa;
    socklen_t len = sizeof(sa);
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 4) != 0) return -1;
    getsockname(fd, (struct sockaddr *)&sa, &len);
    *port = ntohs(sa.sin_port);
    return fd;
}

int main(void) {
    int err, i;
    unsigned char a[32], b[32];
    ludport_secure_options o;
    ludport_client c;

    /* Errors: code, message and fix for every one. */
    for (err = LUDPORT_SECURE_OK; err >= LUDPORT_SECURE_CLOSED; err--) {
        if (err < 0 && err > LUDPORT_SECURE_BAD_OPTIONS) continue;
        CHECK(ludport_secure_error_code(err)[0] != '\0', "error code");
        CHECK(ludport_secure_error_message(err)[0] != '\0', "error message");
        CHECK(err == LUDPORT_SECURE_OK || ludport_secure_error_fix(err)[0] != '\0', "error fix");
    }
    CHECK(strcmp(ludport_secure_error_code(LUDPORT_SECURE_CLOCK_WRONG), "PSP_CLOCK_WRONG") == 0, "PSP_CLOCK_WRONG code");
    CHECK(strstr(ludport_secure_error_fix(LUDPORT_SECURE_CLOCK_WRONG), "Date & Time") != NULL, "clock fix names the setting");

    /* Randomness: jitterentropy passes its power-up tests here and the generator never repeats itself. */
    CHECK(ludport_secure_init() == LUDPORT_SECURE_OK, "randomness starts");
    CHECK(ludport_entropy_init_status() == 0, "jitterentropy power-up health tests pass");
    CHECK(psa_generate_random(a, sizeof(a)) == PSA_SUCCESS && psa_generate_random(b, sizeof(b)) == PSA_SUCCESS,
          "random bytes");
    CHECK(memcmp(a, b, sizeof(a)) != 0, "two random draws differ");
    for (i = 0; i < 8; i++) CHECK(psa_generate_random(a, sizeof(a)) == PSA_SUCCESS, "repeated random bytes");
    CHECK(ludport_entropy_failures() == 0, "no health test failures");

    /* Built-in roots against real Let's Encrypt intermediates, checked at a fixed date inside their validity. */
    {
        ludport_bench bench;
        ludport_secure_test_set_clock(dec_2026);
        CHECK(ludport_secure_bench(&bench) == 0, "self-test passes");
        for (i = 0; i < 4; i++) {
            CHECK(bench.chain[i].ok && bench.chain[i].flags == 0, bench.chain[i].name);
        }
        printf("test_secure: host CPU (measured): X25519 %lu us, P-256 verify %lu us, chains E7 %lu us, R12 %lu us, "
               "YE1 %lu us, YR1 %lu us, ChaCha20-Poly1305 1 KB %lu us\n",
               bench.x25519_us, bench.p256_verify_us, bench.chain[0].us, bench.chain[1].us, bench.chain[2].us,
               bench.chain[3].us, bench.chacha_1k_us);
        ludport_secure_test_set_clock(NULL);
    }

    /* Options. */
    base_options(&o, 1);
    o.public_key = NULL;
    CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_BAD_OPTIONS, "missing key refused");

    {
        char key[200], file[300];
        memset(key, 'k', sizeof(key) - 1);
        memset(file, 'f', sizeof(file) - 1);
        key[sizeof(key) - 1] = file[sizeof(file) - 1] = '\0';
        base_options(&o, 1);
        o.public_key = key;
        CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_BAD_OPTIONS, "too long a key refused");
        base_options(&o, 1);
        o.player_file = file;
        CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_BAD_OPTIONS, "too long a path refused");
    }

    /* Clock before the build date: refused, with the device date, before any connection. */
    ludport_secure_test_set_clock(year_2001);
    base_options(&o, 9); /* nothing listens on port 9; the clock check comes first */
    err = ludport_secure_connect(&c, &o, NULL, NULL);
    CHECK(err == LUDPORT_SECURE_CLOCK_WRONG, "early clock is PSP_CLOCK_WRONG");
    CHECK(strcmp(ludport_secure_device_date(), "2001-01-01") == 0, "device date reported");
    ludport_secure_test_set_clock(NULL);

    /* Unreachable: a port nobody listens on. */
    {
        unsigned short port;
        int fd = listen_any(&port);
        close(fd); /* now nothing listens there */
        base_options(&o, port);
        o.host = "127.0.0.1";
        CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_UNREACHABLE, "closed port is unreachable");
    }

    /* A server that accepts and then says nothing: timeout_ms counts, also without keep_going. */
    {
        unsigned short port;
        int fd = listen_any(&port);
        time_t start = time(NULL);
        base_options(&o, port);
        o.host = "127.0.0.1";
        o.timeout_ms = 1000;
        CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_TIMEOUT, "silent server is a timeout");
        CHECK(time(NULL) - start <= 3, "after timeout_ms");
        close(fd);
    }
#ifdef __linux__
    /* No answer to the connect itself: a listener whose waiting room is full. */
    {
        unsigned short port;
        int fd = listen_any(&port), full[2];
        struct sockaddr_in sa;
        time_t start;
        listen(fd, 0);
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = htons(port);
        for (i = 0; i < 2; i++) {
            full[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
            if (connect(full[i], (struct sockaddr *)&sa, sizeof(sa)) != 0) CHECK(errno == EINPROGRESS, "fill the listener");
        }
        start = time(NULL);
        base_options(&o, port);
        o.host = "127.0.0.1";
        o.timeout_ms = 1000;
        CHECK(ludport_secure_connect(&c, &o, NULL, NULL) == LUDPORT_SECURE_UNREACHABLE, "a connect without an answer ends");
        CHECK(time(NULL) - start <= 3, "after timeout_ms, not after minutes");
        for (i = 0; i < 2; i++) close(full[i]);
        close(fd);
    }
#endif

    /* A plaintext Ludport-like server: it sends a framed challenge in the clear. The client must fail the TLS
     * handshake and must never send a hello (or anything but its TLS ClientHello). */
    {
        unsigned short port;
        int lfd = listen_any(&port);
        pid_t pid = fork();
        if (pid == 0) {
            const char *challenge = "{\"t\":\"challenge\",\"nonce\":\"abc\"}";
            unsigned char hdr[4] = {0, 0, 0, (unsigned char)strlen(challenge)}, buf[4096];
            size_t total = 0;
            int cfd = accept(lfd, NULL, NULL), leaked = 0;
            send(cfd, hdr, 4, 0);
            send(cfd, challenge, strlen(challenge), 0);
            for (;;) {
                fd_set set;
                struct timeval tv = {3, 0};
                ssize_t r;
                FD_ZERO(&set);
                FD_SET(cfd, &set);
                if (select(cfd + 1, &set, NULL, NULL, &tv) <= 0) break;
                r = recv(cfd, (char *)buf + total, sizeof(buf) - 1 - total, 0);
                if (r <= 0) break;
                total += (size_t)r;
                if (total >= sizeof(buf) - 1) break;
            }
            buf[total] = '\0';
            /* A TLS record starts with 0x16 (handshake); a hello in the clear would contain "hello" or "publicKey". */
            for (i = 0; i + 5 <= (int)total; i++)
                if (memcmp(buf + i, "hello", 5) == 0 || memcmp(buf + i, "pk_te", 5) == 0) leaked = 1;
            _exit(total > 0 && buf[0] == 0x16 && !leaked ? 0 : 1);
        }
        base_options(&o, port);
        o.host = "127.0.0.1";
        err = ludport_secure_connect(&c, &o, NULL, NULL);
        CHECK(err == LUDPORT_SECURE_HANDSHAKE_FAILED, "plaintext server fails the handshake");
        {
            int status = 1;
            waitpid(pid, &status, 0);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "only a TLS ClientHello reached the plaintext server");
        }
        close(lfd);
    }

    if (failures) return 1;
    printf("test_secure: errors have code/message/fix; jitterentropy health tests pass and output differs; early clock is "
           "PSP_CLOCK_WRONG before connecting; unreachable and plaintext servers fail without sending a hello; built-in roots "
           "verify Let's Encrypt E7, R12, YE1 and YR1\n");
    return 0;
}

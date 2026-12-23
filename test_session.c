/*
 * Host test for the session (ludport_session.h) against a fake game server that misbehaves on request, and fake Wi-Fi
 * functions. Built with short times (see the Makefile), so "25 seconds of silence" takes one second here. Every call
 * the game makes is timed; the longest is printed at the end.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "ludport_json.h"
#include "ludport_psp.h"
#include "ludport_secure.h"
#include "ludport_session.h"
#include "ludport_transport.h"
#include "test_text.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *test_name = "";
static int failures = 0;
#define CHECK(ok) check((ok), #ok, __LINE__)
static void check(int ok, const char *what, int line) {
    if (ok) return;
    failures++;
    printf("FAIL %s, line %d: %s\n", test_name, line, what);
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
static void nap(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* ---------- how long each call holds up the game ---------- */

static double longest = 0;
static const char *longest_call = "", *longest_test = "";
static unsigned long calls = 0;
static void timed(const char *call, double start) {
    double took = now() - start;
    calls++;
    if (took > longest) {
        longest = took;
        longest_call = call;
        longest_test = test_name;
    }
}
#define TIMED(result, call)      \
    do {                         \
        double t0_ = now();      \
        result = call;           \
        timed(#call, t0_);       \
    } while (0)

/* ---------- fake Wi-Fi ---------- */

static int wifi_up = 1, wifi_switch = 1, wifi_joins = 0, wifi_works = 1, wifi_fails = 0;
#define GET(v) __atomic_load_n(&(v), __ATOMIC_SEQ_CST)
#define SET(v, x) __atomic_store_n(&(v), (x), __ATOMIC_SEQ_CST)
#define ADD(v, x) __atomic_add_fetch(&(v), (x), __ATOMIC_SEQ_CST)
int ludport_psp_wifi_connected(void) { return GET(wifi_up); }
int ludport_psp_wifi_switch_on(void) { return GET(wifi_switch); }
static double wifi_left_at = 0; /* session's thread only */
void ludport_psp_wifi_disconnect(void) {
    SET(wifi_up, 0);
    wifi_left_at = now() + 120; /* like the PSP, it takes a moment; joining before that fails */
}
int ludport_psp_wifi_wait_disconnected(int timeout_ms, volatile int *keep_going) {
    (void)timeout_ms;
    while (now() < wifi_left_at) {
        if (!GET(*keep_going)) return -1;
        nap(5);
    }
    return 0;
}
int ludport_psp_wifi_connect(int connection, int timeout_ms, volatile int *keep_going) {
    double start = now();
    (void)connection;
    if (!GET(wifi_switch)) return LUDPORT_PSP_WLAN_OFF;
    ADD(wifi_joins, 1);
    if (now() < wifi_left_at) return LUDPORT_PSP_NO_CONNECTION;
    if (GET(wifi_fails) > 0) { /* so many joins fail quickly */
        ADD(wifi_fails, -1);
        nap(10);
        return LUDPORT_PSP_NO_CONNECTION;
    }
    while (!GET(wifi_works)) { /* never gets an address */
        if (!GET(*keep_going)) return LUDPORT_PSP_CANCELLED;
        if (now() - start > timeout_ms) return LUDPORT_PSP_NO_CONNECTION;
        nap(5);
    }
    nap(30);
    SET(wifi_up, 1);
    return LUDPORT_PSP_OK;
}
int ludport_psp_wifi_connect_any(int timeout_ms, volatile int *keep_going, int *used) {
    *used = 1;
    return ludport_psp_wifi_connect(1, timeout_ms, keep_going);
}
const char *ludport_psp_error_message(int err) { return err == LUDPORT_PSP_NO_CONNECTION ? "Could not connect to Wi-Fi." : "?"; }
const char *ludport_psp_error_fix(int err) { return err ? "fix" : ""; }

/* ---------- fake game server ---------- */

enum { NORMAL, MUTE /* accepts, says nothing */, NO_WELCOME, FULL, REDIRECT, NOT_ALLOWED, SLOW /* 300 ms per answer */, HOLDING /* holds seats */, LINE /* full: waits in line, see say() */ };
#define MAX_CONNS 16
typedef struct {
    int mode, silent /* in a room: swallow everything */, deaf /* stop reading */, drop /* close everyone */, stop;
    int port, redirect_port;
    int accepted, hellos, pings, leaves, sets, events, last_x; /* what arrived */
    int order_errors;
    char hello[600];
    int seat, forgot; /* number in the current rejoin token; 1: the seat is given away */
    char to[70];
    int takes, say_it, now_sets, lists;
    char say[300]; /* sent to the newest connection when say_it is 1 */
    int push, push_size; /* send this many messages to the player */
    int pushed;
    int fd;
    pthread_t thread;
} server;

static void put_frame(int fd, const char *json) {
    unsigned char buf[4200];
    size_t n = frame_of(json, buf + 4, sizeof(buf) - 4), off = 0;
    buf[0] = 0;
    buf[1] = 0;
    buf[2] = (unsigned char)(n >> 8);
    buf[3] = (unsigned char)n;
    while (off < n + 4) {
        ssize_t w = send(fd, buf + off, n + 4 - off, LUDPORT_SEND_FLAGS);
        if (w <= 0) return;
        off += (size_t)w;
    }
}

static int listen_on(int port, int backlog) {
    struct sockaddr_in a;
    int one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, backlog) != 0) {
        perror("listen");
        exit(2);
    }
    return fd;
}

static int port_of(int fd) {
    struct sockaddr_in a;
    socklen_t n = sizeof(a);
    getsockname(fd, (struct sockaddr *)&a, &n);
    return ntohs(a.sin_port);
}

/* The text under key anywhere in json: enough for these messages. */
static int find_text(const char *json, const char *key, char *out, size_t size) {
    char pattern[40];
    const char *p;
    size_t n = 0;
    snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
    p = strstr(json, pattern);
    if (!p) return -1;
    for (p += strlen(pattern); *p && *p != '"' && n + 1 < size; p++) out[n++] = *p;
    out[n] = '\0';
    return 0;
}

static void on_client_message(server *v, int fd, const char *json) {
    char t[32] = "", out[400];
    find_text(json, "t", t, sizeof(t));
    if (strcmp(t, "hello") == 0) {
        int mode = GET(v->mode);
        snprintf(v->hello, sizeof(v->hello), "%.599s", json);
        ADD(v->hellos, 1);
        if (mode == SLOW) nap(300);
        if (mode == NO_WELCOME) return;
        if (mode == FULL) {
            put_frame(fd, "{\"t\":\"error\",\"code\":\"ROOM_FULL\",\"message\":\"The room is full.\",\"fix\":\"Join another room.\",\"fatal\":true}");
            return;
        }
        if (mode == LINE) return; /* the test says what happens */
        if (mode == NOT_ALLOWED) {
            put_frame(fd, "{\"t\":\"error\",\"code\":\"TRANSPORT_NOT_ALLOWED\",\"message\":\"Not allowed.\",\"fix\":\"Allow it.\",\"fatal\":true}");
            return;
        }
        if (mode == REDIRECT) {
            snprintf(out, sizeof(out),
                     "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"Elsewhere.\",\"fix\":\"Reconnect once.\",\"fatal\":true,"
                     "\"route\":{\"region\":\"eu\",\"host\":\"127.0.0.1\",\"plaintextPort\":%d}}", GET(v->redirect_port));
            put_frame(fd, out);
            return;
        }
        if (mode == HOLDING) {
            char token[70] = "", right[20];
            snprintf(right, sizeof(right), "TOKEN%d", v->seat);
            if (find_text(json, "rejoin", token, sizeof(token)) == 0 && (GET(v->forgot) || strcmp(token, right) != 0)) {
                put_frame(fd, "{\"t\":\"error\",\"code\":\"REJOIN_FAILED\",\"message\":\"Gone.\",\"fix\":\"Join.\",\"fatal\":true}");
                return;
            }
            snprintf(out, sizeof(out), "{\"t\":\"welcome\",\"you\":\"p_1\",\"room\":\"ROOM7\",\"host\":\"p_1\",\"rejoin\":\"TOKEN%d\",\"players\":{}}",
                     ++v->seat);
            put_frame(fd, out);
            return;
        }
        put_frame(fd, "{\"t\":\"welcome\",\"you\":\"p_1\",\"room\":\"ROOM7\",\"players\":{},\"shared\":{}}");
    } else if (strcmp(t, "ping") == 0) {
        ADD(v->pings, 1);
        if (!GET(v->silent)) put_frame(fd, "{\"t\":\"pong\",\"n\":0}");
    } else if (strcmp(t, "rooms") == 0) {
        ADD(v->lists, 1);
        put_frame(fd, GET(v->mode) == NOT_ALLOWED ? "{\"t\":\"error\",\"code\":\"RATE_LIMITED\",\"message\":\"Too often.\",\"fix\":\"Wait.\"}"
                                                  : "{\"t\":\"rooms\",\"full\":false,\"rooms\":{\"ABCDE\":{\"players\":2}}}");
    } else if (strcmp(t, "set") == 0 && strstr(json, "turn_now")) {
        ADD(v->now_sets, 1);
    } else if (strcmp(t, "take") == 0) {
        ADD(v->takes, 1);
    } else if (strcmp(t, "leave") == 0) {
        ADD(v->leaves, 1);
    } else if (strcmp(t, "set") == 0) {
        double x = -1;
        ludport_json_as_number(ludport_json_get(ludport_json_get(json, "patch"), "x"), &x);
        if ((int)x != GET(v->last_x) + 1 && (int)x != 1) ADD(v->order_errors, 1);
        SET(v->last_x, (int)x);
        ADD(v->sets, 1);
    } else if (strcmp(t, "send") == 0) {
        find_text(json, "to", v->to, sizeof(v->to));
        ADD(v->events, 1);
    }
}

static void *serve(void *arg) {
    server *v = (server *)arg;
    int conns[MAX_CONNS], n = 0, i;
    static __thread unsigned char bufs[MAX_CONNS][8192];
    size_t lens[MAX_CONNS];
    while (!GET(v->stop)) {
        fd_set set;
        struct timeval tv = {0, 5000};
        int max = v->fd;
        FD_ZERO(&set);
        FD_SET(v->fd, &set);
        if (!GET(v->deaf))
            for (i = 0; i < n; i++) {
                FD_SET(conns[i], &set);
                if (conns[i] > max) max = conns[i];
            }
        if (GET(v->drop)) {
            for (i = 0; i < n; i++) close(conns[i]);
            n = 0;
            SET(v->drop, 0);
            continue;
        }
        if (n > 0 && GET(v->say_it)) {
            put_frame(conns[n - 1], v->say);
            SET(v->say_it, 0);
        }
        while (n > 0 && GET(v->pushed) < GET(v->push)) {
            char out[4100];
            int size = GET(v->push_size), used;
            used = snprintf(out, sizeof(out), "{\"t\":\"msg\",\"type\":\"n\",\"data\":%d,\"pad\":\"", ADD(v->pushed, 1));
            while (used < size) out[used++] = 'x';
            snprintf(out + used, sizeof(out) - (size_t)used, "\"}");
            put_frame(conns[n - 1], out);
        }
        if (select(max + 1, &set, NULL, NULL, &tv) <= 0) continue;
        if (FD_ISSET(v->fd, &set) && n < MAX_CONNS) {
            int fd = accept(v->fd, NULL, NULL);
            if (fd >= 0) {
                ADD(v->accepted, 1);
                if (GET(v->mode) == SLOW) nap(300);
                if (GET(v->mode) != MUTE) put_frame(fd, "{\"t\":\"challenge\",\"nonce\":\"abc123\"}");
                lens[n] = 0;
                conns[n++] = fd;
            }
            continue;
        }
        for (i = 0; i < n; i++) {
            ssize_t r;
            size_t len;
            if (!FD_ISSET(conns[i], &set)) continue;
            r = recv(conns[i], bufs[i] + lens[i], sizeof(bufs[i]) - lens[i], 0);
            if (r <= 0) {
                close(conns[i]);
                n--;
                conns[i] = conns[n];
                lens[i] = lens[n];
                memcpy(bufs[i], bufs[n], lens[n]);
                break;
            }
            lens[i] += (size_t)r;
            while (lens[i] >= 4 && lens[i] >= 4 + (len = ((size_t)bufs[i][2] << 8) | bufs[i][3])) {
                char json[8200];
                text_of_frame(bufs[i] + 4, len, json, sizeof(json));
                on_client_message(v, conns[i], json);
                memmove(bufs[i], bufs[i] + 4 + len, lens[i] - 4 - len);
                lens[i] -= 4 + len;
            }
        }
    }
    for (i = 0; i < n; i++) close(conns[i]);
    close(v->fd);
    return NULL;
}

static void server_start(server *v, int mode, int port) {
    memset(v, 0, sizeof(*v));
    v->mode = mode;
    v->push_size = 60;
    v->fd = listen_on(port, 16);
    v->port = port_of(v->fd);
    pthread_create(&v->thread, NULL, serve, v);
}
static void server_stop(server *v) {
    SET(v->stop, 1);
    pthread_join(v->thread, NULL);
}

/* ---------- the game ---------- */

static int welcomes, messages, next_message, message_errors, other;
static int lists = 0; /* lists of rooms the game got */
static char last_type[32];
static int stop_in_callback = 0;
static void on_message(const ludport_message *m, void *user) {
    const char *type = m->type;
    CHECK(user == &welcomes);
    snprintf(last_type, sizeof(last_type), "%s", type);
    if (strcmp(type, "welcome") == 0) {
        welcomes++;
        CHECK(strstr(text_of(m), "TOKEN") == NULL); /* never shown to the game */
        CHECK(ludport_session_set_me(values_of("{\"x\":1}")) == LUDPORT_SESSION_OK); /* sending from the callback works */
    } else if (strcmp(type, "msg") == 0) {
        long n = 0;
        ludport_as_int(m->data, &n);
        if (n != ++next_message) message_errors++;
        messages++;
        if (stop_in_callback) ludport_session_stop();
    } else if (strcmp(type, "rooms") == 0) {
        CHECK(ludport_count(ludport_get(m->data, "rooms")) == 1);
        lists++;
    } else if (strcmp(type, "challenge") == 0 || strcmp(type, "pong") == 0) {
        failures++;
    } else {
        other++;
    }
}

static void frame(void) {
    int n;
    TIMED(n, ludport_session_update(on_message, &welcomes));
    (void)n;
}
static ludport_session_status state(void) {
    ludport_session_status st;
    TIMED(st, ludport_session_state());
    return st;
}
static void stop(void) {
    double t = now();
    ludport_session_stop();
    timed("ludport_session_stop()", t);
    CHECK(state() == LUDPORT_SESSION_OFF);
}
/* Plays frames until the state is reached. */
static int reach(ludport_session_status want, int ms) {
    double end = now() + ms;
    while (now() < end) {
        frame();
        if (state() == want) return 1;
        nap(2);
    }
    printf("  (state %d, wanted %d, code %s)\n", (int)state(), (int)want, ludport_session_problem_code());
    return 0;
}
static void play(int ms) {
    double end = now() + ms;
    while (now() < end) {
        frame();
        nap(2);
    }
}
#define UNTIL(cond, ms)                               \
    do {                                              \
        double end_ = now() + (ms);                   \
        while (!(cond) && now() < end_) play(2);      \
        CHECK(cond);                                  \
    } while (0)

static void begin(const char *name) {
    test_name = name;
    welcomes = messages = next_message = message_errors = other = stop_in_callback = 0;
    SET(wifi_up, 1);
    SET(wifi_switch, 1);
    SET(wifi_works, 1);
    SET(wifi_fails, 0);
    SET(wifi_joins, 0);
    printf("%s\n", name);
    fflush(stdout);
}

static int wait_in_line = 0, confirm_turn = 0;
static int start_on(int port, int port2, const char *room) {
    ludport_session_options o;
    int r;
    ludport_session_options_init(&o);
    o.public_key = "pk_test";
    o.name = "Tester";
    o.room = room;
    o.servers[0].host = "127.0.0.1";
    o.servers[0].port = (unsigned short)port;
    if (port2) {
        o.servers[1].host = "127.0.0.1";
        o.servers[1].port = (unsigned short)port2;
    }
    o.max_tries = 5;
    o.wait_in_line = wait_in_line;
    o.confirm_turn = confirm_turn;
    TIMED(r, ludport_session_start(&o));
    return r;
}

/* ---------- tests ---------- */

static void test_join_and_send(void) {
    server v;
    int r;
    begin("join, send, stop");
    server_start(&v, NORMAL, 0);
    CHECK(ludport_session_state() == LUDPORT_SESSION_OFF);
    CHECK(ludport_session_set_me(values_of("{}")) == LUDPORT_SESSION_NOT_ONLINE);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_RUNNING);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 1, 500);
    CHECK(ludport_session_problem()[0] == '\0');
    CHECK(strstr(v.hello, "\"register\":true") && !strstr(v.hello, "\"room\""));
    TIMED(r, ludport_session_set_me(values_of("{\"x\":2}")));
    CHECK(r == 0);
    TIMED(r, ludport_session_set_shared(values_of("{\"x\":3}")));
    CHECK(r == 0);
    TIMED(r, ludport_session_send_event("hit", NULL));
    CHECK(r == 0);
    UNTIL(GET(v.sets) == 3 && GET(v.events) == 1, 500);
    CHECK(GET(v.order_errors) == 0);
    {
        char big[2100];
        memset(big, 'a', sizeof(big) - 1);
        memcpy(big, "{\"x\":\"", 6);
        memcpy(big + sizeof(big) - 3, "\"}", 3);
        CHECK(ludport_session_set_me(values_of(big)) == LUDPORT_SESSION_TOO_BIG);
    }
    CHECK(ludport_session_send_event("bye", values_of("{}")) == 0); /* queued just before stop: still goes out */
    stop();
    UNTIL(GET(v.events) == 2 && GET(v.leaves) == 1, 500);
    CHECK(ludport_session_set_me(values_of("{}")) == LUDPORT_SESSION_NOT_ONLINE);
    server_stop(&v);
}

static void test_slow_answers(void) {
    server v;
    begin("slow server");
    server_start(&v, SLOW, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_JOINING_ROOM, 1000));
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    stop();
    server_stop(&v);
}

#ifdef __linux__
/* A listener whose queue is full: Linux then ignores new connections, like a host that doesn't answer. */
static void test_connect_hangs(void) {
    int fd = listen_on(0, 0), port = port_of(fd), fill[4], i;
    struct sockaddr_in a;
    server v;
    begin("connect that gets no answer, then the second server");
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    for (i = 0; i < 4; i++) {
        fill[i] = socket(AF_INET, SOCK_STREAM, 0);
        fcntl(fill[i], F_SETFL, O_NONBLOCK);
        (void)!connect(fill[i], (struct sockaddr *)&a, sizeof(a));
    }
    nap(20);
    start_on(port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_CONNECTING, 200));
    play(100);
    CHECK(state() == LUDPORT_SESSION_CONNECTING);
    stop(); /* in the middle of connect() */
    server_start(&v, NORMAL, 0);
    start_on(port, v.port, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2500));
    stop();
    server_stop(&v);
    for (i = 0; i < 4; i++) close(fill[i]);
    close(fd);
}
#endif

static void test_never_answers(int mode, const char *name) {
    server v;
    begin(name);
    server_start(&v, mode, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_FAILED, 6000));
    CHECK(strcmp(ludport_session_problem_code(), "SERVER_SILENT") == 0);
    CHECK(ludport_session_problem()[0] && ludport_session_fix()[0]);
    CHECK(GET(v.accepted) == 3);
    play(300);
    CHECK(GET(v.accepted) == 3); /* it really gave up */
    SET(v.mode, NORMAL);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK); /* try again without stop() */
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1500));
    stop();
    server_stop(&v);
}

static void test_no_server(void) {
    int fd = listen_on(0, 1), port = port_of(fd);
    begin("nothing listens there");
    close(fd);
    start_on(port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_FAILED, 3000));
    CHECK(strcmp(ludport_session_problem_code(), "SERVER_UNREACHABLE") == 0);
    stop();
}

static void test_silence(void) {
    server v;
    double t;
    begin("server goes silent, then answers again");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    play(100);
    SET(v.silent, 1);
    t = now();
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 3000));
    t = now() - t;
    printf("  noticed after %.0f ms (limit here: %d)\n", t, LUDPORT_SESSION_LOST_AFTER_MS);
    CHECK(t > LUDPORT_SESSION_LOST_AFTER_MS - 350 && t < LUDPORT_SESSION_LOST_AFTER_MS + 300);
    CHECK(GET(v.pings) >= 2);
    CHECK(strcmp(ludport_session_problem_code(), "CONNECTION_LOST") == 0);
    SET(v.silent, 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    UNTIL(welcomes == 2, 500);
    CHECK(strstr(v.hello, "\"room\":\"ROOM7\"") != NULL); /* back to the same room */
    stop();
    server_stop(&v);
}

static void test_quiet_room(void) {
    server v;
    begin("quiet room with answered pings is never lost");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    play(LUDPORT_SESSION_LOST_AFTER_MS * 5);
    CHECK(state() == LUDPORT_SESSION_ONLINE);
    CHECK(welcomes == 1 && GET(v.accepted) == 1 && GET(v.pings) >= 5);
    stop();
    server_stop(&v);
}

/* A PSP that sleeps stops the whole program. So does SIGSTOP: a child process wakes us up again. */
static void sleep_and_wake(int ms) {
    pid_t parent = getpid(), child = fork();
    if (child == 0) {
        nap(20);
        kill(parent, SIGSTOP);
        nap(ms);
        kill(parent, SIGCONT);
        _exit(0);
    }
    nap(60); /* stopped somewhere in here */
    waitpid(child, NULL, 0);
}

static void test_sleep(void) {
    server v;
    double t;
    begin("sleep and wake");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    /* Longer than the limit for silence, but the server still answers: nothing was lost. */
    sleep_and_wake(LUDPORT_SESSION_LOST_AFTER_MS * 2);
    play(LUDPORT_SESSION_LOST_AFTER_MS);
    CHECK(state() == LUDPORT_SESSION_ONLINE && welcomes == 1 && GET(v.accepted) == 1);
    /* The server gave up on us meanwhile and says nothing: noticed sooner than normal silence, then back in the room. */
    SET(v.silent, 1);
    sleep_and_wake(LUDPORT_SESSION_LOST_AFTER_MS * 2);
    t = now();
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 3000));
    t = now() - t;
    printf("  noticed %.0f ms after waking\n", t);
    CHECK(t < LUDPORT_SESSION_LOST_AFTER_MS / 2);
    SET(v.silent, 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    UNTIL(welcomes == 2, 500);
    stop();
    server_stop(&v);
}

/* A shell takes a stopped program for suspended by the user, so the one that stops is a child. */
static void in_own_process(void (*test)(void)) {
    int status = -1;
    pid_t child;
    fflush(stdout);
    child = fork();
    if (child == 0) {
        test();
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    waitpid(child, &status, 0);
    if (status != 0) failures++;
}

static void test_restart(void) {
    server v;
    int port;
    begin("server restart, and one that never comes back");
    server_start(&v, NORMAL, 0);
    port = v.port;
    start_on(port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    server_stop(&v);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 500));
    CHECK(ludport_session_send_event("late", NULL) == LUDPORT_SESSION_NOT_ONLINE);
    play(150);
    CHECK(state() == LUDPORT_SESSION_RECONNECTING);
    server_start(&v, NORMAL, port);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    UNTIL(welcomes == 2, 500);
    server_stop(&v);
    CHECK(reach(LUDPORT_SESSION_FAILED, 6000));
    CHECK(strcmp(ludport_session_problem_code(), "SERVER_UNREACHABLE") == 0);
    stop();
}

static void test_held_seat(void) {
    server v;
    begin("held seat: taken back after a loss, joined anew when it is gone");
    server_start(&v, HOLDING, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 1, 500);
    CHECK(strstr(v.hello, "\"hold\":true") != NULL);
    CHECK(ludport_session_is_host());
    CHECK(ludport_session_send_to(LUDPORT_TO_HOST, "hit", values_of("{\"n\":1}")) == LUDPORT_SESSION_OK);
    CHECK(ludport_session_send_to("", "hit", NULL) == LUDPORT_SESSION_TOO_BIG);
    UNTIL(GET(v.events) == 1, 500);
    CHECK(strcmp(v.to, "host") == 0);
    /* The server closes the connection. */
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    CHECK(!ludport_session_is_host());
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 2, 500);
    CHECK(strstr(v.hello, "\"rejoin\":\"TOKEN1\"") != NULL);
    /* The connection goes silent: the player must not say goodbye, or the seat would be given up. */
    SET(v.silent, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 2000));
    SET(v.silent, 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 3, 500);
    CHECK(strstr(v.hello, "\"rejoin\":\"TOKEN2\"") != NULL);
    CHECK(GET(v.leaves) == 0);
    CHECK(ludport_session_unsent() == 0);
    /* Too late: joins as a new player in the same try, and the player sees no error about it. */
    SET(v.forgot, 1);
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 4, 500);
    CHECK(strstr(v.hello, "\"register\":true") != NULL && strstr(v.hello, "\"room\":\"ROOM7\"") != NULL);
    CHECK(GET(v.hellos) == 5);
    stop();
    UNTIL(GET(v.leaves) == 1, 500);
    server_stop(&v);
}

static int fill_queue(server *v, int x);

/* A decision that counts only now isn't sent after a dropout, also not from the same seat. Everything else is. */
static void test_only_now(void) {
    server v;
    begin("held seat: a decision that counts only now");
    server_start(&v, HOLDING, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(ludport_session_set_shared_now(values_of("{\"turn_now\":1}")) == LUDPORT_SESSION_OK);
    CHECK(ludport_session_set_shared_now(NULL) == LUDPORT_SESSION_BAD_OPTIONS);
    UNTIL(GET(v.now_sets) == 1, 500);
    UNTIL(GET(v.sets) == 1, 500);
    SET(v.deaf, 1);
    CHECK(fill_queue(&v, 2) > 20);
    CHECK(ludport_session_set_shared_now(values_of("{\"turn_now\":2}")) == LUDPORT_SESSION_OK); /* a small one still fits */
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    SET(v.deaf, 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    CHECK(strstr(v.hello, "\"rejoin\"") != NULL);
    UNTIL(ludport_session_send_event("last", NULL) == LUDPORT_SESSION_OK, 3000);
    UNTIL(GET(v.events) >= 1, 3000); /* everything before it has arrived */
    play(50);
    CHECK(GET(v.now_sets) == 1 && ludport_session_unsent() == 1);
    CHECK(ludport_session_set_shared_now(values_of("{\"turn_now\":3}")) == LUDPORT_SESSION_OK);
    UNTIL(GET(v.now_sets) == 2, 500);
    stop();
    server_stop(&v);
}

/* Only the list, and a new room that others can find. */
/* Stopped while Wi-Fi was gone, then started for another room, with Wi-Fi back only at the second try: the seat in the first
 * room isn't asked for. */
static void test_other_room(void) {
    server v;
    begin("another room after a stop without Wi-Fi");
    server_start(&v, HOLDING, 0);
    start_on(v.port, 0, "ROOMA");
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    SET(wifi_switch, 0);
    SET(wifi_up, 0);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 2500));
    play(100);
    stop();
    SET(wifi_switch, 1);
    SET(wifi_fails, 2); /* the connection that worked before, and then any */
    start_on(v.port, 0, "ROOMB");
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    CHECK(strstr(v.hello, "\"room\":\"ROOMB\"") != NULL && strstr(v.hello, "\"rejoin\"") == NULL);
    stop();
    server_stop(&v);
}

/* The session's side of the secure connection, without one: who it says the player is at each try. */
static int secure_tries;
static char secure_players[8][48];
static int fake_prepare(void) { return LUDPORT_SECURE_OK; }
static int fake_connect(ludport_client *c, const ludport_secure_options *o, ludport_on_message cb, void *user) {
    int n = GET(secure_tries);
    (void)c;
    (void)cb;
    (void)user;
    if (n < 8) strcpy(secure_players[n], o->player_file ? "file" : o->player->id);
    strcpy(o->player->id, "p_kept");
    strcpy(o->player->secret, "s");
    SET(secure_tries, n + 1);
    return LUDPORT_SECURE_UNREACHABLE;
}
static const char *fake_text(int err) {
    (void)err;
    return "SECURE_UNREACHABLE";
}
static int fake_saved(const ludport_client *c) {
    (void)c;
    return 1;
}
static void test_secure_player(void) {
    static const struct ludport_session_secure fake = {fake_prepare, fake_connect, fake_text, fake_text, fake_text, fake_saved};
    ludport_session_options o;
    int first;
    begin("secure without a file: the same player until the game quits, and another one in another game");
    SET(secure_tries, 0);
    CHECK(ludport_session_shutdown() == 0); /* the thread needs a bigger stack for this */
    ludport_session_options_init(&o);
    o.servers[0].host = "127.0.0.1";
    o.servers[0].port = 1;
    o.public_key = "pk_test";
    o.secure = &fake;
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_FAILED, 3000));
    first = GET(secure_tries);
    CHECK(first >= 2 && first < 7 && secure_players[0][0] == '\0' && strcmp(secure_players[1], "p_kept") == 0);
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    UNTIL(GET(secure_tries) > first, 1000);
    stop();
    CHECK(strcmp(secure_players[first], "p_kept") == 0);
    SET(secure_tries, 0);
    o.public_key = "pk_other";
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    UNTIL(GET(secure_tries) > 0, 1000);
    stop();
    CHECK(secure_players[0][0] == '\0');
}

static void test_rooms(void) {
    server v;
    ludport_session_options o;
    begin("the list of rooms without joining, and opening a new one");
    server_start(&v, NORMAL, 0);
    ludport_session_options_init(&o);
    o.servers[0].host = "127.0.0.1";
    o.servers[0].port = (unsigned short)v.port;
    o.public_key = "pk_test";
    o.list_only = 1;
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_OFF, 1000));
    UNTIL(lists == 1, 200);
    CHECK(GET(v.lists) == 1 && GET(v.hellos) == 0 && welcomes == 0);
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK); /* again, without a stop() */
    CHECK(reach(LUDPORT_SESSION_OFF, 1000));
    UNTIL(lists == 2, 200);
    SET(v.mode, NOT_ALLOWED);
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_FAILED, 3000));
    CHECK(lists == 2);
    SET(v.mode, NORMAL);
    o.list_only = 0;
    o.open_new = 1;
    CHECK(ludport_session_start(&o) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(strstr(v.hello, "\"open\":true") != NULL);
    /* Going back after a loss is about the same room, not another new one. */
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(strstr(v.hello, "\"open\"") == NULL && strstr(v.hello, "\"room\":\"ROOM7\"") != NULL);
    stop();
    server_stop(&v);
}

static void test_full(void) {
    server v;
    begin("full room");
    server_start(&v, FULL, 0);
    start_on(v.port, 0, "PARTY");
    CHECK(reach(LUDPORT_SESSION_FULL, 1000));
    CHECK(strcmp(ludport_session_problem_code(), "ROOM_FULL") == 0);
    CHECK(strcmp(ludport_session_problem(), "This room is full.") == 0);
    CHECK(strstr(v.hello, "\"room\":\"PARTY\"") != NULL);
    play(200);
    CHECK(GET(v.accepted) == 1);
    SET(v.mode, NORMAL);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    /* After a loss the player's own old seat may still fill the room: try again instead of giving up. */
    SET(v.mode, FULL);
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 500));
    play(100);
    SET(v.mode, NORMAL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    stop();
    server_stop(&v);
}

#define TURN "{\"t\":\"turn\",\"seconds\":15}"
#define WAITING3 "{\"t\":\"waiting\",\"place\":3,\"ticket\":\"T1\"}"
#define WAITING1 "{\"t\":\"waiting\",\"place\":1,\"ticket\":\"T1\"}"
#define WELCOME "{\"t\":\"welcome\",\"you\":\"p_1\",\"room\":\"ROOM7\",\"players\":{},\"shared\":{}}"

/* The server says something to its newest connection. */
static void say(server *v, const char *json) {
    snprintf(v->say, sizeof(v->say), "%s", json);
    SET(v->say_it, 1);
    UNTIL(!GET(v->say_it), 500);
}

static void test_line(void) {
    server v;
    int i, accepted;
    begin("waiting in line");
    wait_in_line = 1;
    server_start(&v, LINE, 0);
    start_on(v.port, 0, NULL);
    UNTIL(GET(v.hellos) == 1, 1000);
    CHECK(strstr(v.hello, "\"wait\":true") != NULL);
    say(&v, WAITING3);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));
    CHECK(ludport_session_line_place() == 3);
    CHECK(strcmp(ludport_session_problem(), "The game is full. You are number 3 in line.") == 0);
    CHECK(strcmp(ludport_session_problem_code(), "WAITING_IN_LINE") == 0 && ludport_session_fix()[0]);
    CHECK(ludport_session_set_me(values_of("{\"x\":1}")) == LUDPORT_SESSION_NOT_ONLINE);
    CHECK(ludport_session_take_seat() == LUDPORT_SESSION_NOT_YOUR_TURN);
    /* A long wait without news: pings keep it, and it takes longer than any answer may take. */
    for (i = 0; i < 15; i++) {
        play(100);
        CHECK(state() == LUDPORT_SESSION_WAITING);
    }
    CHECK(GET(v.accepted) == 1 && GET(v.pings) >= 2 && other == 0);
    say(&v, WAITING1);
    UNTIL(ludport_session_line_place() == 1, 500);

    /* The connection drops: back with the ticket, to the same place. */
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 500));
    CHECK(ludport_session_line_place() == 0);
    UNTIL(GET(v.hellos) == 2, 1000);
    CHECK(strstr(v.hello, "\"wait\":\"T1\"") != NULL);
    say(&v, WAITING1);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));

    /* So does Wi-Fi. */
    SET(wifi_switch, 0);
    SET(wifi_up, 0);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    CHECK(strcmp(ludport_session_problem_code(), "WIFI_OFF") == 0);
    SET(wifi_switch, 1);
    UNTIL(GET(v.hellos) == 3, 2000);
    CHECK(strstr(v.hello, "\"wait\":\"T1\"") != NULL);
    say(&v, WAITING1);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));

    /* The turn: joins by itself. */
    say(&v, TURN);
    UNTIL(GET(v.takes) == 1, 500);
    CHECK(state() == LUDPORT_SESSION_WAITING && ludport_session_line_place() == 0);
    say(&v, WELCOME);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 500));
    UNTIL(welcomes == 1 && GET(v.sets) == 1, 500);
    CHECK(ludport_session_problem()[0] == '\0' && GET(v.takes) == 1 && other == 0);

    /* Lost while playing, and full on the way back: what was queued doesn't go out from the line. */
    accepted = GET(v.accepted);
    SET(v.drop, 1);
    CHECK(ludport_session_set_me(values_of("{\"x\":2}")) == LUDPORT_SESSION_OK);
    CHECK(ludport_session_set_me(values_of("{\"x\":3}")) == LUDPORT_SESSION_OK);
    UNTIL(GET(v.accepted) == accepted + 1 && GET(v.hellos) == 4, 1500);
    CHECK(strstr(v.hello, "\"wait\":true") != NULL); /* that place was used */
    say(&v, WAITING3);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));
    i = GET(v.sets);
    play(100);
    CHECK(GET(v.sets) == i);

    /* The player has had enough: the place is free at once. */
    i = GET(v.leaves);
    stop();
    UNTIL(GET(v.leaves) == i + 1, 500);
    server_stop(&v);
    wait_in_line = 0;
}

static void test_line_confirm(void) {
    server v;
    begin("waiting in line, and the player says when");
    wait_in_line = confirm_turn = 1;
    server_start(&v, LINE, 0);
    start_on(v.port, 0, NULL);
    UNTIL(GET(v.hellos) == 1, 1000);
    say(&v, WAITING1);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));
    say(&v, TURN);
    CHECK(reach(LUDPORT_SESSION_YOUR_TURN, 500));
    CHECK(strcmp(ludport_session_fix(), "Join within 15 seconds.") == 0);
    play(700); /* longer than an answer may take: it's the player who is slow */
    CHECK(state() == LUDPORT_SESSION_YOUR_TURN && GET(v.takes) == 0);
    CHECK(ludport_session_take_seat() == LUDPORT_SESSION_OK);
    UNTIL(GET(v.takes) == 1, 500);
    CHECK(state() == LUDPORT_SESSION_WAITING);
    CHECK(ludport_session_take_seat() == LUDPORT_SESSION_NOT_YOUR_TURN);
    say(&v, WELCOME);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 500));
    stop();

    /* Nobody there: it doesn't go back in line by itself. An earlier yes doesn't count either. */
    start_on(v.port, 0, NULL);
    UNTIL(GET(v.hellos) == 2, 1000);
    say(&v, TURN);
    CHECK(reach(LUDPORT_SESSION_YOUR_TURN, 500));
    say(&v, "{\"t\":\"error\",\"code\":\"TURN_MISSED\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true}");
    CHECK(reach(LUDPORT_SESSION_FAILED, 500));
    CHECK(strcmp(ludport_session_problem_code(), "TURN_MISSED") == 0);
    play(300);
    CHECK(GET(v.hellos) == 2 && GET(v.takes) == 1);

    /* After a yes, a server that doesn't answer is tried again. */
    start_on(v.port, 0, NULL);
    UNTIL(GET(v.hellos) == 3, 1000);
    CHECK(strstr(v.hello, "\"wait\":true") != NULL);
    say(&v, WAITING1);
    say(&v, TURN);
    CHECK(reach(LUDPORT_SESSION_YOUR_TURN, 500));
    CHECK(ludport_session_take_seat() == LUDPORT_SESSION_OK);
    UNTIL(GET(v.hellos) == 4, 2000);
    CHECK(strstr(v.hello, "\"wait\":\"T1\"") != NULL);
    stop();
    server_stop(&v);
    wait_in_line = confirm_turn = 0;
}

static void test_line_redirect(void) {
    server first, a, b;
    char go[300];
    int reconnecting = 0, i;
    begin("a line whose free place is on another server");
    wait_in_line = 1;
    server_start(&a, LINE, 0);
    server_start(&b, LINE, 0);
    server_start(&first, REDIRECT, 0);
    SET(first.redirect_port, a.port); /* already sent on once, on the way in */
    start_on(first.port, 0, NULL);
    UNTIL(GET(a.hellos) == 1, 1000);
    say(&a, WAITING1);
    CHECK(reach(LUDPORT_SESSION_WAITING, 500));
    snprintf(go, sizeof(go), "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true,"
                             "\"route\":{\"region\":\"eu\",\"host\":\"127.0.0.1\",\"plaintextPort\":%d}}", b.port);
    snprintf(a.say, sizeof(a.say), "%s", go);
    SET(a.say_it, 1);
    for (i = 0; i < 1000 && GET(b.hellos) == 0; i++) {
        frame();
        if (state() != LUDPORT_SESSION_WAITING) reconnecting++;
        nap(1);
    }
    CHECK(GET(b.hellos) == 1 && reconnecting == 0 && strstr(b.hello, "\"wait\":\"T1\""));
    say(&b, TURN);
    UNTIL(GET(b.takes) == 1, 500);
    say(&b, WELCOME);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 500));
    stop();
    server_stop(&first);
    server_stop(&a);
    server_stop(&b);
    wait_in_line = 0;
}

static void test_not_allowed(void) {
    server v;
    begin("a refusal that trying again can't fix");
    server_start(&v, NOT_ALLOWED, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_FAILED, 1000));
    CHECK(strcmp(ludport_session_problem_code(), "TRANSPORT_NOT_ALLOWED") == 0);
    CHECK(strcmp(ludport_session_fix(), "Allow it.") == 0);
    CHECK(GET(v.accepted) == 1 && other == 0);
    stop();
    server_stop(&v);
}

static void test_redirect(void) {
    server a, b;
    begin("redirect");
    server_start(&a, REDIRECT, 0);
    server_start(&b, NORMAL, 0);
    SET(a.redirect_port, b.port);
    start_on(a.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(GET(a.accepted) == 1 && GET(b.accepted) == 1);
    SET(b.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 500));
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    CHECK(GET(a.accepted) == 1 && GET(b.accepted) == 2); /* straight back to the server the room is on */
    stop();
    begin("two servers that redirect to each other");
    SET(b.mode, REDIRECT);
    SET(b.redirect_port, a.port);
    SET(a.accepted, 0);
    SET(b.accepted, 0);
    start_on(a.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_FAILED, 3000));
    CHECK(GET(a.accepted) == 3 && GET(b.accepted) == 3); /* three tries, one redirect each */
    stop();
    server_stop(&a);
    server_stop(&b);
}

static void test_stop_everywhere(void) {
    server v;
    int i;
    begin("stop in every state, start right after");
    server_start(&v, NORMAL, 0);
    /* joining Wi-Fi */
    SET(wifi_up, 0);
    SET(wifi_works, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_JOINING_WIFI, 300));
    UNTIL(GET(wifi_joins) == 1, 500);
    stop();
    SET(wifi_works, 1);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    /* online */
    stop();
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    /* reconnecting */
    SET(v.mode, MUTE);
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    play(100);
    stop();
    /* connecting */
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_CONNECTING, 500));
    play(50);
    stop();
    /* joining the room */
    SET(v.mode, NO_WELCOME);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_JOINING_ROOM, 1000));
    stop();
    /* full, failed */
    SET(v.mode, FULL);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_FULL, 1000));
    stop();
    SET(v.mode, NOT_ALLOWED);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_FAILED, 1000));
    stop();
    /* off already */
    stop();
    /* as fast as it goes, at every possible moment */
    SET(v.mode, NORMAL);
    for (i = 0; i < 400; i++) {
        CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
        if (i % 3) nap(i % 7);
        frame();
        stop();
    }
    welcomes = 0;
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1500));
    UNTIL(welcomes == 1, 500);
    stop();
    play(100);
    CHECK(welcomes == 1); /* nothing from earlier runs */
    server_stop(&v);
}

static void test_game_not_updating(void) {
    server v;
    int i, r = 0;
    double t;
    begin("game that stops calling update");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 1, 500);
    SET(v.push_size, 200);
    SET(v.push, 300); /* 60 KB: far more than the ring */
    t = now();
    while (now() - t < LUDPORT_SESSION_LOST_AFTER_MS * 2) { /* a long loading screen */
        TIMED(r, ludport_session_send_event("tick", NULL));
        CHECK(r == 0);
        nap(20);
    }
    i = GET(v.events);
    CHECK(i > 50 && GET(v.pings) >= 2); /* sending went on */
    CHECK(state() == LUDPORT_SESSION_ONLINE);
    UNTIL(messages == 300, 3000);
    CHECK(message_errors == 0);
    play(100);
    CHECK(state() == LUDPORT_SESSION_ONLINE && GET(v.accepted) == 1);
    /* Messages bigger than half the ring are lent instead of copied (this test's ring is 2 KB). */
    SET(v.push_size, 1800);
    SET(v.push, 320);
    UNTIL(messages == 320, 3000);
    CHECK(message_errors == 0);
    /* stop() while one is on offer, and from inside the callback that reads it */
    SET(v.push, 330);
    nap(50);
    stop();
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    next_message = GET(v.pushed);
    messages = 0;
    stop_in_callback = 1;
    ADD(v.push, 5);
    UNTIL(messages == 1, 1000);
    play(50);
    CHECK(messages == 1 && state() == LUDPORT_SESSION_OFF);
    server_stop(&v);
}

/* Sends 1 KB patches until the queue stays full: the network's own buffers are full too, and a send is stuck. */
static int fill_queue(server *v, int x) {
    char patch[1100];
    int sent = 0, full = 0, r;
    double end = now() + 5000;
    while (full < 20 && now() < end) {
        int used = snprintf(patch, sizeof(patch), "{\"x\":%d,\"p\":\"", x + sent);
        memset(patch + used, 'p', 1000);
        snprintf(patch + used + 1000, 10, "\"}");
        TIMED(r, ludport_session_set_me(values_of(patch)));
        CHECK(r == LUDPORT_SESSION_OK || r == LUDPORT_SESSION_QUEUE_FULL);
        if (r == 0) {
            sent++;
            full = 0;
        } else {
            full++;
            if (full % 5 == 1) __atomic_add_fetch(&v->push, 1, __ATOMIC_SEQ_CST); /* it doesn't read, but it isn't silent */
            nap(3);
        }
    }
    CHECK(full == 20);
    return sent;
}

static void test_server_not_reading(void) {
    server v;
    int sent;
    begin("server that stops reading");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(GET(v.sets) == 1, 500);
    SET(v.deaf, 1);
    sent = fill_queue(&v, 2);
    printf("  queue full reported after %d messages of 1 KB\n", sent);
    CHECK(sent > 20);
    SET(v.deaf, 0);
    UNTIL(GET(v.sets) == sent + 1, 5000); /* everything that was accepted arrives, in order */
    CHECK(GET(v.order_errors) == 0);
    CHECK(ludport_session_unsent() == 0);
    /* The same, and then the connection dies: what was still queued is counted. */
    SET(v.deaf, 1);
    fill_queue(&v, 1);
    SET(v.drop, 1);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    SET(v.deaf, 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    UNTIL(ludport_session_unsent() >= 5, 500);
    printf("  %lu queued messages given up after the loss, and reported\n", ludport_session_unsent());
    /* And stop() while a send is stuck. */
    SET(v.deaf, 1);
    fill_queue(&v, 1);
    stop();
    SET(v.deaf, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(ludport_session_unsent() == 0);
    stop();
    server_stop(&v);
}

static void test_wifi(void) {
    server v;
    double t;
    begin("Wi-Fi: off at the start, lost in the game, back again");
    server_start(&v, NORMAL, 0);
    SET(wifi_up, 0);
    SET(wifi_switch, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_FAILED, 500));
    CHECK(strcmp(ludport_session_problem_code(), "WIFI_OFF") == 0);
    CHECK(strstr(ludport_session_fix(), "WLAN switch") != NULL);
    SET(wifi_switch, 1);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    SET(wifi_switch, 0);
    SET(wifi_up, 0);
    t = now();
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 2500));
    printf("  switch off noticed after %.0f ms\n", now() - t);
    CHECK(strcmp(ludport_session_problem_code(), "WIFI_OFF") == 0);
    play(50);
    SET(wifi_switch, 1);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    SET(wifi_up, 0); /* out of range */
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 2500));
    CHECK(strcmp(ludport_session_problem_code(), "WIFI_LOST") == 0);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    /* The PSP says it has Wi-Fi, but nothing gets through: it is joined anew once. */
    SET(v.mode, MUTE);
    SET(v.drop, 1);
    SET(wifi_joins, 0);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    CHECK(reach(LUDPORT_SESSION_FAILED, 8000));
    CHECK(GET(wifi_joins) == 1);
    stop();
    server_stop(&v);
}

static int job_ran, job_done_calls;
static void slow_job(void *user) {
    int i;
    (void)user;
    for (i = 0; i < 30; i++) {
        nap(20);
        ludport_session_breathe(NULL);
    }
    job_ran++;
}
static void job_done(void *user) {
    (void)user;
    CHECK(job_ran == 1); /* on the game's thread, after the job */
    job_done_calls++;
}
/* What a real PSP did on 22 December 2026: every loss came less than 20 seconds after the one before. The waits kept
 * growing, up to half a minute, although Wi-Fi was back. */
static void test_wifi_again_and_again(void) {
    server v;
    double t, longest_away = 0;
    int i;
    begin("Wi-Fi lost again and again");
    server_start(&v, NORMAL, 0);
    /* The first join after the radio was off can fail: once is no reason to give up. */
    SET(wifi_up, 0);
    SET(wifi_fails, 2);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    for (i = 0; i < 12; i++) { /* more often than the limit on tries */
        /* The switch goes off, and the PSP still says it is connected. */
        SET(wifi_switch, 0);
        t = now();
        CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
        CHECK(now() - t < 400);
        CHECK(strcmp(ludport_session_problem_code(), "WIFI_OFF") == 0);
        CHECK(strstr(ludport_session_fix(), "reconnects by itself") != NULL);
        SET(wifi_fails, i % 3);
        SET(wifi_switch, 1);
        t = now();
        CHECK(reach(LUDPORT_SESSION_ONLINE, 1500));
        if (now() - t > longest_away) longest_away = now() - t;
    }
    printf("  longest time until back: %.0f ms (of it, the fake Wi-Fi takes 150)\n", longest_away);
    CHECK(longest_away < 600);
    CHECK(GET(v.accepted) == 13);
    /* It never comes back: that ends too, and says why. */
    SET(wifi_fails, 100000);
    SET(wifi_up, 0);
    CHECK(reach(LUDPORT_SESSION_RECONNECTING, 1000));
    t = now();
    CHECK(reach(LUDPORT_SESSION_FAILED, 4000));
    printf("  gave up after %.0f ms (limit here: %d)\n", now() - t, 5 * LUDPORT_SESSION_WIFI_TRY_MS);
    CHECK(now() - t > 5 * LUDPORT_SESSION_WIFI_TRY_MS - 100);
    CHECK(strcmp(ludport_session_problem_code(), "WIFI_NOT_CONNECTED") == 0);
    stop();
    server_stop(&v);
}

static void test_job(void) {
    server v;
    int r, before;
    begin("slow work on the session's thread");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    UNTIL(welcomes == 1, 500);
    job_ran = job_done_calls = 0;
    before = GET(v.events);
    TIMED(r, ludport_session_run(slow_job, job_done, NULL));
    CHECK(r == 0);
    CHECK(ludport_session_run(slow_job, job_done, NULL) == LUDPORT_SESSION_BUSY);
    play(200);
    CHECK(ludport_session_send_event("during", NULL) == 0);
    UNTIL(GET(v.events) == before + 1, 200); /* the room goes on while the job waits */
    CHECK(job_done_calls == 0);
    UNTIL(job_done_calls == 1, 2000);
    CHECK(state() == LUDPORT_SESSION_ONLINE);
    stop();
    job_ran = job_done_calls = 0;
    CHECK(ludport_session_run(slow_job, job_done, NULL) == 0); /* also while off */
    UNTIL(job_done_calls == 1, 2000);
    server_stop(&v);
}

static void test_shutdown(void) {
    server v;
    double t;
    int r;
    begin("shutdown");
    server_start(&v, NORMAL, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    t = now();
    CHECK(ludport_session_shutdown() == 0);
    printf("  online: %.0f ms\n", now() - t);
    CHECK(ludport_session_shutdown() == 0);
    CHECK(ludport_session_run(slow_job, NULL, NULL) == LUDPORT_SESSION_NO_THREAD);
    SET(wifi_up, 0);
    SET(wifi_works, 0);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_JOINING_WIFI, 300));
    play(50);
    t = now();
    CHECK(ludport_session_shutdown() == 0);
    printf("  joining Wi-Fi: %.0f ms\n", now() - t);
    /* Something that can't be interrupted: bounded, and the next start() still works. */
    SET(wifi_works, 1);
    start_on(v.port, 0, NULL);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 1000));
    CHECK(ludport_session_run(slow_job, NULL, NULL) == 0);
    nap(30);
    t = now();
    r = ludport_session_shutdown();
    t = now() - t;
    printf("  held up: %.0f ms, returned %d\n", t, r);
    CHECK(r == 1 && t < 600);
    CHECK(start_on(v.port, 0, NULL) == LUDPORT_SESSION_OK);
    CHECK(reach(LUDPORT_SESSION_ONLINE, 2000));
    CHECK(ludport_session_shutdown() == 0);
    server_stop(&v);
}

int main(int argc, char **argv) {
    int part = argc > 1 ? atoi(argv[1]) : 0; /* 1 to 4: a quarter of the tests, to run side by side */
    signal(SIGPIPE, SIG_IGN);
    if (fcntl(0, F_GETFD) < 0) (void)!open("/dev/null", O_RDONLY); /* this program's own file 0, checked at the end */
    if (!part || part == 1) {
        test_join_and_send();
        test_slow_answers();
#ifdef __linux__
        test_connect_hangs();
#endif
        test_no_server();
        test_silence();
        test_stop_everywhere();
    }
    if (!part || part == 2) {
        test_held_seat();
        test_other_room();
        test_secure_player();
        test_only_now();
        test_rooms();
        test_quiet_room();
        test_restart();
        test_full();
        test_line_confirm();
        test_line_redirect();
        test_not_allowed();
        test_redirect();
        test_never_answers(NO_WELCOME, "server never answers the hello");
    }
    if (!part || part == 3) {
        test_never_answers(MUTE, "server accepts but never answers");
        test_line();
        test_game_not_updating();
        test_server_not_reading();
    }
    if (!part || part == 4) {
        in_own_process(test_sleep); /* first: a process that has the session's thread can't be copied */
        test_wifi();
        test_wifi_again_and_again();
        test_job();
        test_shutdown();
    }
    test_name = "own files";
    CHECK(fcntl(0, F_GETFD) >= 0); /* a session that ended before it ever connected must not close somebody else's file */
    test_name = "timing";
    printf("%lu calls timed; the longest held up the game for %.3f ms (%s, in \"%s\")\n", calls, longest, longest_call,
           longest_test);
    CHECK(longest < 20); /* a busy computer may pause this process; the goal for a PSP is under 1 ms */
    if (failures) {
        printf("%d checks FAILED\n", failures);
        return 1;
    }
    printf("test_session passed\n");
    return 0;
}

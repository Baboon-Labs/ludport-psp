/* A room of simulated players for the helpers' tests: a server with the real server's limits,
 * delay, uneven delay, stalls and dropouts, on a clock the test moves. Every player has a ludport_net like the session's.
 * Not part of the library. Include it once, from a test. */
#ifndef TEST_NET_H
#define TEST_NET_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_helpers.h"
#include "test_text.h"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            if (++failures > 20) exit(1);                                     \
        }                                                                     \
    } while (0)

static unsigned net_seed = 1;
static unsigned net_random(void) { return net_seed = net_seed * 1664525u + 1013904223u, (net_seed >> 8) ^ (net_seed << 16); }

#define NET_PLAYERS 8
#define NET_KEYS 200

enum { TO_SET_ME = 1, TO_SET_SHARED, TO_EVENT, TO_PING };

typedef struct packet {
    struct packet *next;
    ludport_ms at; /* when it arrives */
    int kind, now; /* now: only while this connection lasts */
    size_t size; /* bytes, as the server counts them */
    char to[32], type[68];
    char text[1]; /* what is in it, readable; and the rest */
} packet;

typedef struct {
    packet *first, *last;
    ludport_ms last_at;
} line; /* TCP: in order, nothing lost while the connection lives */

typedef struct {
    char key[NET_KEYS][44], *value[NET_KEYS];
    int count;
} state;

typedef struct {
    ludport_net net;
    ludport_on_message on_message;
    void *user;
    char id[32];
    int online, slot;       /* online: for the server */
    int welcomed;           /* and the player knows it, as the session's state says */
    int held;               /* away: the server keeps the seat */
    int since;              /* the server's order */
    int managed, status;    /* once net.start was used: the session's state */
    ludport_ms joins_at;    /* net.start: when the welcome is made */
    ludport_net_join join;
    const char *problem;
    double messages, bytes; /* the server's buckets */
    line queue, up, down;   /* the session's queue; on the wire */
    ludport_session_traffic traffic;
    state me;
    unsigned refused, largest;
    int queue_limit;
    ludport_ms skew;   /* this device's own clock: the test's, plus this */
    int drift;         /* and faster by so many millionths */
    ludport_ms asked;  /* when its ping left, on that clock */
} sim_player;

static struct {
    ludport_ms now;
    int delay, uneven, stall_every, stall; /* ms, one way */
    int max_messages, max_bytes;
    int next_id;
    int old_server;     /* its pong doesn't tell the time, and it knows no format */
    int no_corrections; /* it doesn't send a shared value again after a clash (before ADR 0062) */
    int next_since, seats;
    char rooms[2000];   /* the list it gives, readable */
    ludport_ms opened;  /* the room */
    sim_player p[NET_PLAYERS];
    state shared;
    struct {
        sim_player *last; /* who changed this shared value last */
        ludport_ms at, sent_at; /* when, and when they last heard about it from somebody else */
        int heard, due, corrections;
    } wrote[NET_KEYS];
} sim;

static packet *packet_new(int kind, const char *to, const char *type, const char *text) {
    size_t n = strlen(text);
    packet *k = (packet *)calloc(1, sizeof(*k) + n);
    k->kind = kind;
    snprintf(k->to, sizeof(k->to), "%s", to ? to : "");
    snprintf(k->type, sizeof(k->type), "%s", type ? type : "");
    memcpy(k->text, text, n + 1);
    return k;
}

static void line_add(line *l, packet *k) {
    if (l->last) l->last->next = k;
    else l->first = k;
    l->last = k;
}
static packet *line_take(line *l) {
    packet *k = l->first;
    if (k && !(l->first = k->next)) l->last = NULL;
    return k;
}
static void line_clear(line *l) {
    packet *k;
    while ((k = line_take(l)) != NULL) free(k);
    l->last_at = 0;
}

/* When something sent now arrives. During a stall nothing does; after it everything comes at once. */
static ludport_ms arrival(line *l) {
    ludport_ms at = sim.now + (ludport_ms)(sim.delay + (sim.uneven ? (int)(net_random() % (unsigned)(sim.uneven + 1)) : 0));
    if (sim.stall_every && at % (ludport_ms)sim.stall_every < (ludport_ms)sim.stall)
        at += (ludport_ms)sim.stall - at % (ludport_ms)sim.stall_every;
    if (l->last_at && ludport_ms_until(l->last_at, at) < 0) at = l->last_at;
    return l->last_at = at;
}

static void state_put(state *s, const char *key, const char *value) {
    size_t n = strlen(value);
    int i;
    for (i = 0; i < s->count && strcmp(s->key[i], key) != 0; i++) {}
    if (i == NET_KEYS) return;
    if (i == s->count) strcpy(s->key[s->count++], key);
    free(s->value[i]);
    s->value[i] = (char *)malloc(n + 1);
    memcpy(s->value[i], value, n + 1);
}
/* Merges an object written as text. */
static void state_set(state *s, const char *patch) {
    static char text[20000];
    const ludport_values *v = values_of(patch);
    ludport_cursor at = {0};
    ludport_value value;
    char key[44];
    while (ludport_next(ludport_values_read(v), &at, key, sizeof(key), &value))
        state_put(s, key, ludport_value_text(value, text, sizeof(text)));
}
static inline const char *state_get(const state *s, const char *key) {
    int i;
    for (i = 0; i < s->count; i++)
        if (strcmp(s->key[i], key) == 0) return s->value[i];
    return NULL;
}
static void state_clear(state *s) {
    while (s->count > 0) {
        free(s->value[--s->count]);
        s->value[s->count] = NULL;
    }
}
static size_t state_write(const state *s, char *out, size_t size) {
    size_t n = 0;
    int i;
    n += (size_t)snprintf(out + n, size - n, "{");
    for (i = 0; i < s->count; i++) n += (size_t)snprintf(out + n, size - n, "%s\"%s\":%s", i ? "," : "", s->key[i], s->value[i]);
    n += (size_t)snprintf(out + n, size - n, "}");
    return n;
}

/* This device's ludport_now. */
static ludport_ms sim_clock(const sim_player *p) {
    return sim.now + p->skew + (ludport_ms)((long long)(sim.now + 5000u) * p->drift / 1000000);
}

static void send_down(sim_player *p, const char *type, const char *json) {
    packet *k = packet_new(0, NULL, type, json);
    k->at = arrival(&p->down);
    line_add(&p->down, k);
}
static void send_others(const sim_player *from, const char *type, const char *json) {
    int i;
    for (i = 0; i < NET_PLAYERS; i++)
        if (sim.p[i].online && &sim.p[i] != from) send_down(&sim.p[i], type, json);
}

/* ---------- the server ---------- */

/* Two players changed the same shared value: the last one gets it once more, half a second later (ADR 0062); each time
 * in a row twice as late. */
static void note_writer(sim_player *p, const char *patch) {
    int i;
    for (i = 0; i < sim.shared.count; i++) {
        char key[50];
        snprintf(key, sizeof(key), "\"%s\":", sim.shared.key[i]);
        if (!strstr(patch, key)) continue;
        if (sim.wrote[i].last && sim.wrote[i].last != p) {
            sim.wrote[i].heard = 1;
            sim.wrote[i].sent_at = sim.wrote[i].at;
            sim.wrote[i].corrections = 0;
        }
        sim.wrote[i].last = p;
        sim.wrote[i].at = sim.now;
        sim.wrote[i].due = sim.wrote[i].heard && ludport_ms_until(sim.wrote[i].sent_at, sim.now) < 15000 && sim.wrote[i].corrections < 5;
    }
}
static void correct_writers(void) {
    static char out[20000];
    int i;
    for (i = 0; i < sim.shared.count; i++) {
        if (!sim.wrote[i].due || ludport_ms_until(sim.wrote[i].at, sim.now) < 500 << sim.wrote[i].corrections) continue;
        sim.wrote[i].due = 0;
        if (sim.wrote[i].last->online && !sim.no_corrections) {
            snprintf(out, sizeof(out), "{\"t\":\"state\",\"from\":\"server\",\"shared\":{\"%s\":%s}}", sim.shared.key[i], sim.shared.value[i]);
            send_down(sim.wrote[i].last, "state", out);
            sim.wrote[i].sent_at = sim.now;
            sim.wrote[i].corrections++;
        }
    }
}

static void server_gets(sim_player *p, const packet *k) {
    static char out[70000];
    double counted = (double)k->size;
    if (k->size > p->largest) p->largest = (unsigned)k->size;
    if (p->bytes < counted) {
        p->refused++;
        send_down(p, "error", "{\"t\":\"error\",\"code\":\"DATA_RATE_LIMITED\",\"message\":\"\",\"fix\":\"\"}");
        return;
    }
    p->bytes -= counted;
    if (p->messages < 1) {
        p->refused++;
        send_down(p, "error", "{\"t\":\"error\",\"code\":\"RATE_LIMITED\",\"message\":\"\",\"fix\":\"\"}");
        return;
    }
    p->messages -= 1;
    if (k->kind == TO_PING) {
        if (sim.old_server) snprintf(out, sizeof(out), "{\"t\":\"pong\",\"n\":%s", k->text);
        else snprintf(out, sizeof(out), "{\"t\":\"pong\",\"n\":%s,\"time\":%lu", k->text, (unsigned long)(ludport_ms)(sim.now - sim.opened));
        send_down(p, "pong", out); /* the device adds its own times, and the end */
        return;
    }
    if (k->kind == TO_EVENT) {
        int i;
        snprintf(out, sizeof(out), "{\"t\":\"msg\",\"from\":\"%s\",\"type\":\"%s\",\"data\":%s}", p->id, k->type,
                 k->text[0] ? k->text : "null");
        for (i = 0; i < NET_PLAYERS; i++)
            if (sim.p[i].online && &sim.p[i] != p && (!k->to[0] || strcmp(k->to, sim.p[i].id) == 0))
                send_down(&sim.p[i], "msg", out);
        return;
    }
    if (k->kind == TO_SET_ME) {
        state_set(&p->me, k->text);
        snprintf(out, sizeof(out), "{\"t\":\"state\",\"from\":\"%s\",\"players\":{\"%s\":%s}}", p->id, p->id, k->text);
    } else {
        state_set(&sim.shared, k->text);
        note_writer(p, k->text);
        snprintf(out, sizeof(out), "{\"t\":\"state\",\"from\":\"%s\",\"shared\":%s}", p->id, k->text);
    }
    send_others(p, "state", out);
}

/* The player gets a seat: a new one, or with same_seat the one they had. */
static void sim_join(sim_player *p, int same_seat) {
    static char out[70000];
    size_t n;
    int i, comma = 0, last;
    if (!same_seat) {
        snprintf(p->id, sizeof(p->id), "p_%024x", ++sim.next_id);
        p->since = ++sim.next_since;
        state_clear(&p->me);
        line_clear(&p->queue); /* a new player: the session gives up what was waiting */
        p->traffic.waiting_messages = p->traffic.waiting_bytes = 0;
    }
    {
        line kept = p->queue; /* what counts only now isn't sent later */
        packet *k;
        memset(&p->queue, 0, sizeof(p->queue));
        while ((k = line_take(&kept)) != NULL) {
            k->next = NULL;
            if (!k->now) {
                line_add(&p->queue, k);
                continue;
            }
            p->traffic.waiting_messages--;
            p->traffic.waiting_bytes -= (unsigned)k->size;
            free(k);
        }
    }
    p->online = 1;
    p->welcomed = p->held = 0;
    p->messages = sim.max_messages * 2;
    p->bytes = sim.max_bytes * 4;
    n = (size_t)snprintf(out, sizeof(out), "{\"t\":\"welcome\",\"v\":1,\"you\":\"%s\",\"room\":\"TEST\",\"host\":\"\",\"players\":{", p->id);
    for (last = 0;;) { /* in the order they came */
        int next = -1;
        for (i = 0; i < NET_PLAYERS; i++)
            if ((sim.p[i].online || sim.p[i].held) && sim.p[i].since > last && (next < 0 || sim.p[i].since < sim.p[next].since)) next = i;
        if (next < 0) break;
        last = sim.p[i = next].since;
        {
            n += (size_t)snprintf(out + n, sizeof(out) - n, "%s\"%s\":{\"name\":\"P\",\"state\":", comma++ ? "," : "", sim.p[i].id);
            n += state_write(&sim.p[i].me, out + n, sizeof(out) - n);
            n += (size_t)snprintf(out + n, sizeof(out) - n, "}");
        }
    }
    n += (size_t)snprintf(out + n, sizeof(out) - n, "},\"shared\":");
    n += state_write(&sim.shared, out + n, sizeof(out) - n);
    snprintf(out + n, sizeof(out) - n, ",\"limits\":{\"maxMessagesPerSecond\":%d,\"maxBytesPerSecond\":%d,\"maxFrameBytes\":2048,\"maxPlayers\":%d}",
             sim.max_messages, sim.max_bytes, sim.seats);
    n = strlen(out);
    if (p->join.format && !sim.old_server) n += (size_t)snprintf(out + n, sizeof(out) - n, ",\"format\":%d", p->join.format);
    snprintf(out + n, sizeof(out) - n, "}");
    send_down(p, "welcome", out);
    for (i = 0; i < NET_PLAYERS; i++)
        if (sim.p[i].held) {
            snprintf(out, sizeof(out), "{\"t\":\"away\",\"player\":\"%s\"}", sim.p[i].id);
            send_down(p, "away", out);
        }
    snprintf(out, sizeof(out), same_seat ? "{\"t\":\"back\",\"player\":\"%s\"}" : "{\"t\":\"joined\",\"player\":{\"id\":\"%s\",\"name\":\"P\",\"state\":{}}}", p->id);
    send_others(p, same_seat ? "back" : "joined", out);
}

static void sim_drop(sim_player *p, int seat_kept) {
    char out[100];
    if (!p->online && !(p->held && !seat_kept)) return;
    p->online = 0;
    p->held = seat_kept;
    line_clear(&p->up);
    line_clear(&p->down);
    snprintf(out, sizeof(out), seat_kept ? "{\"t\":\"away\",\"player\":\"%s\"}" : "{\"t\":\"left\",\"player\":\"%s\",\"host\":\"\"}", p->id);
    send_others(p, seat_kept ? "away" : "left", out);
}

/* ---------- what the helpers call ---------- */

static int sim_queue(sim_player *p, int kind, const char *to, const char *type, ludport_value value, size_t n) {
    static char text[20000];
    packet *k;
    size_t size = n + 1 + (type ? strlen(type) + 1 : 0) + (to ? 1 : 0);
    CHECK(n == 0 || ludport_value_check(value.p, value.end, 0) == value.end); /* always a whole value */
    if (size + 3 > LUDPORT_MAX_FRAME) return LUDPORT_SESSION_TOO_BIG;
    if (!p->online || !p->welcomed) return LUDPORT_SESSION_NOT_ONLINE;
    if (p->traffic.waiting_bytes + size > (unsigned)p->queue_limit) return LUDPORT_SESSION_QUEUE_FULL;
    if (n > 0) ludport_value_text(value, text, sizeof(text));
    k = packet_new(kind, to, type, n > 0 ? text : "");
    k->size = size;
    line_add(&p->queue, k);
    p->traffic.waiting_messages++;
    p->traffic.waiting_bytes += (unsigned)size;
    return LUDPORT_SESSION_OK;
}
static int sim_values(void *user, int kind, const char *to, const char *type, const ludport_values *v) {
    ludport_value value = {NULL, NULL};
    if (v) value = ludport_values_read(v);
    if (v && !value.p) return LUDPORT_SESSION_TOO_BIG;
    return sim_queue((sim_player *)user, kind, to, type, value, (size_t)(value.end - value.p));
}
static int sim_set_me(void *user, const ludport_values *patch) { return sim_values(user, TO_SET_ME, NULL, NULL, patch); }
static int sim_set_shared(void *user, const ludport_values *patch) { return sim_values(user, TO_SET_SHARED, NULL, NULL, patch); }
static int sim_set_shared_now(void *user, const ludport_values *patch) {
    int r = sim_set_shared(user, patch);
    if (r == LUDPORT_SESSION_OK) ((sim_player *)user)->queue.last->now = 1;
    return r;
}
static int sim_event(void *user, const char *to, const char *type, const ludport_values *data) {
    return sim_values(user, TO_EVENT, to, type, data);
}
static int sim_event_bytes(void *user, const char *type, const void *bytes, size_t n) {
    unsigned char packed[LUDPORT_MAX_FRAME];
    ludport_values v;
    ludport_value value;
    ludport_values_start_list(&v, packed, sizeof(packed));
    ludport_put_bytes(&v, NULL, bytes, n);
    value = ludport_values_read(&v);
    if (!value.p) return LUDPORT_SESSION_TOO_BIG;
    value.p++;
    return sim_queue((sim_player *)user, TO_EVENT, NULL, type, value, (size_t)(value.end - value.p));
}
static int sim_ping(void *user, unsigned long number) {
    unsigned char packed[16];
    ludport_values v;
    ludport_value value;
    ludport_values_start_list(&v, packed, sizeof(packed));
    ludport_put_int(&v, NULL, (long)number);
    value = ludport_values_read(&v);
    value.p++;
    return sim_queue((sim_player *)user, TO_PING, NULL, NULL, value, (size_t)(value.end - value.p));
}

/* Hands a message, written as text, to a callback: packed and read back as the library does it. */
static unsigned deliver_text(ludport_on_message cb, const char *text, void *user) {
    static unsigned char frame[70000];
    static ludport_players nobody;
    ludport_message m;
    size_t n = frame_of(text, frame, sizeof(frame));
    CHECK(ludport_message_read(&m, &nobody, frame, n) == 1);
    cb(&m, user);
    return (unsigned)n;
}
/* The same with some of its bytes changed or its end missing. Most of those the library throws away itself. */
static inline int deliver_damaged(ludport_on_message cb, const char *text, void *user) {
    static unsigned char frame[70000];
    static ludport_players nobody;
    ludport_message m;
    unsigned char *copy;
    size_t n = frame_of(text, frame, sizeof(frame));
    int k, read;
    for (k = (int)(net_random() % 4); k > 0; k--) frame[1 + net_random() % (n - 1)] = (unsigned char)net_random();
    if (net_random() % 4 == 0) n = 2 + net_random() % (n - 1);
    copy = (unsigned char *)malloc(n); /* so the checkers see a read past its end */
    memcpy(copy, frame, n);
    read = ludport_message_read(&m, &nobody, copy, n);
    if (read) cb(&m, user);
    free(copy);
    return read;
}

static int sim_state(void *user) {
    const sim_player *p = (const sim_player *)user;
    if (p->online && p->welcomed) return LUDPORT_SESSION_ONLINE;
    return p->managed ? p->status : LUDPORT_SESSION_RECONNECTING;
}
static void sim_traffic(void *user, ludport_session_traffic *out) { *out = ((sim_player *)user)->traffic; }

static int net_start(void *user, const ludport_net_join *join) {
    sim_player *p = (sim_player *)user;
    p->managed = 1;
    p->join = *join;
    p->problem = "";
    p->status = LUDPORT_SESSION_CONNECTING;
    p->joins_at = sim.now + 2u * (ludport_ms)sim.delay + 1;
    return LUDPORT_SESSION_OK;
}
static void net_stop(void *user) {
    sim_player *p = (sim_player *)user;
    sim_drop(p, 0);
    p->status = LUDPORT_SESSION_OFF;
}
static const char *net_problem(void *user) { return ((sim_player *)user)->problem ? ((sim_player *)user)->problem : ""; }
/* The server's answer to net_start. */
static void net_answer(sim_player *p) {
    int i, n = 0;
    for (i = 0; i < NET_PLAYERS; i++) n += sim.p[i].online || sim.p[i].held;
    if (p->join.list_only) {
        p->status = sim.rooms[0] ? LUDPORT_SESSION_OFF : LUDPORT_SESSION_FAILED;
        if (sim.rooms[0]) deliver_text(p->on_message, sim.rooms, p->user);
    } else if (n >= sim.seats) {
        p->status = LUDPORT_SESSION_FULL;
        p->problem = "ROOM_FULL";
    } else {
        sim_join(p, 0);
        p->status = LUDPORT_SESSION_RECONNECTING; /* whenever it isn't online */
    }
}

static void sim_start(int delay, int uneven, int stall_every, int stall) {
    int i;
    for (i = 0; i < NET_PLAYERS; i++) {
        line_clear(&sim.p[i].queue);
        line_clear(&sim.p[i].up);
        line_clear(&sim.p[i].down);
        state_clear(&sim.p[i].me);
    }
    state_clear(&sim.shared);
    memset(&sim, 0, sizeof(sim));
    sim.now = 0u - 5000u; /* so every test also passes the point where the clock wraps */
    sim.opened = sim.now;
    sim.delay = delay;
    sim.uneven = uneven;
    sim.stall_every = stall_every;
    sim.stall = stall;
    sim.max_messages = 30;
    sim.max_bytes = 8192;
    sim.seats = NET_PLAYERS;
    for (i = 0; i < NET_PLAYERS; i++) {
        sim.p[i].slot = i;
        sim.p[i].queue_limit = 8192;
        sim.p[i].net.user = &sim.p[i];
        sim.p[i].net.set_me = sim_set_me;
        sim.p[i].net.set_shared = sim_set_shared;
        sim.p[i].net.set_shared_now = sim_set_shared_now;
        sim.p[i].net.send_event = sim_event;
        sim.p[i].net.send_event_bytes = sim_event_bytes;
        sim.p[i].net.ping = sim_ping;
        sim.p[i].net.state = sim_state;
        sim.p[i].net.start = net_start;
        sim.p[i].net.stop = net_stop;
        sim.p[i].net.problem_code = sim.p[i].net.problem = sim.p[i].net.fix = net_problem;
        sim.p[i].net.traffic = sim_traffic;
    }
}

static void deliver_down(sim_player *p) {
    while (p->down.first && ludport_ms_until(p->down.first->at, sim.now) >= 0) {
        packet *k = line_take(&p->down);
        p->traffic.received_messages++;
        if (strcmp(k->type, "welcome") == 0) p->welcomed = 1;
        if (strcmp(k->type, "pong") == 0) {
            char text[160];
            snprintf(text, sizeof(text), "%s,\"sent\":%lu,\"got\":%lu}", k->text, (unsigned long)(p->asked & 0x7fffffffu),
                     (unsigned long)(sim_clock(p) & 0x7fffffffu));
            if (p->on_message) p->traffic.received_bytes += deliver_text(p->on_message, text, p->user);
        } else if (p->on_message) {
            p->traffic.received_bytes += deliver_text(p->on_message, k->text, p->user);
        }
        free(k);
    }
}

/* Moves the clock, and everything that is due. The players' callbacks run in here. */
static void sim_step(int ms) {
    int i;
    sim.now += (ludport_ms)ms;
    for (i = 0; i < NET_PLAYERS; i++) {
        sim_player *p = &sim.p[i];
        packet *k;
        if (p->managed && p->status == LUDPORT_SESSION_CONNECTING && !p->online && ludport_ms_until(p->joins_at, sim.now) >= 0) net_answer(p);
        p->messages += (double)sim.max_messages * ms / 1000.0;
        p->bytes += (double)sim.max_bytes * ms / 1000.0;
        if (p->messages > sim.max_messages * 2) p->messages = sim.max_messages * 2;
        if (p->bytes > sim.max_bytes * 4) p->bytes = sim.max_bytes * 4;
        /* The network takes nothing during a stall, so the queue fills up. */
        while (p->online && !(sim.stall_every && sim.now % (ludport_ms)sim.stall_every < (ludport_ms)sim.stall) &&
               (k = line_take(&p->queue)) != NULL) {
            p->traffic.sent_messages++; /* on its way, as the session counts it */
            p->traffic.sent_bytes += (unsigned)k->size;
            p->traffic.waiting_messages--;
            p->traffic.waiting_bytes -= (unsigned)k->size;
            k->next = NULL;
            if (k->kind == TO_PING) p->asked = sim_clock(p);
            k->at = arrival(&p->up);
            line_add(&p->up, k);
        }
        while (p->up.first && ludport_ms_until(p->up.first->at, sim.now) >= 0) {
            k = line_take(&p->up);
            server_gets(p, k);
            free(k);
        }
    }
    correct_writers();
    for (i = 0; i < NET_PLAYERS; i++) deliver_down(&sim.p[i]);
}

#endif

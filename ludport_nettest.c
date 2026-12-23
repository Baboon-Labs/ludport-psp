/* Always in the library, but a game only gets it when it was built with LUDPORT_NETTEST: nothing else refers to it. */
#ifndef LUDPORT_NETTEST
#define LUDPORT_NETTEST
#endif
#include "ludport_nettest.h"

#include <string.h>

#include "ludport_transport.h"

/* The tests put a simulated session in their place. */
#ifndef LUDPORT_NETTEST_SESSION_UPDATE
#define LUDPORT_NETTEST_SESSION_UPDATE ludport_session_update
#endif
#ifndef LUDPORT_NETTEST_SESSION_RUN
#define LUDPORT_NETTEST_SESSION_RUN ludport_session_run
#endif

#define METER_STEP_MS 250
#define METER_STEPS 8
#define PING_MS 2000
#define PING_NUMBER 0x4e455400L /* our own; helpers count up from 1 */

/* ---------- messages that are held back, oldest first ---------- */

enum { IN_MESSAGE = 1, IN_PLAYERS, OUT_ME, OUT_SHARED, OUT_SHARED_NOW, OUT_EVENT, OUT_EVENT_BYTES, OUT_PING };

typedef struct {
    ludport_ms at;             /* when it arrives */
    ludport_ms from;           /* when it was sent */
    unsigned short kind, len;
    unsigned char to, name;    /* lengths with the NUL; 0: NULL */
} held; /* then to, name and the data */

typedef struct {
    unsigned head, tail;
    ludport_ms last_at;
    unsigned messages, bytes; /* in it, as the limits count them */
    unsigned char mem[LUDPORT_NETTEST_BYTES];
} line;

static struct {
    const ludport_net *real;
    ludport_nettest_conditions bad;
    ludport_ms now, since, dropped; /* since: the conditions count from here */
    unsigned random;
    int drop, on;             /* on: update ran, so `now` is right */
    int welcomed;             /* the game has seen this connection's welcome */
    int was_welcomed, coming; /* it saw one before; the session has one that is still held back */
    ludport_on_message cb;
    void *user;
    int count;
    ludport_players players, last_players; /* as the game has seen them; as last put in the line */
    line in, out;
    ludport_session_traffic shown;
    ludport_ms asked_at, pong_at, sampled;
    unsigned long asked;
    int delayed_ms; /* how long the ping was held back on its way out */
    int pinged, ping_ms, limit;
    int samples, newest;
    struct {
        ludport_ms at;
        ludport_session_traffic traffic;
    } sample[METER_STEPS + 1];
} t; /* all zero, so it takes no room in the program's file */

static unsigned next_random(void) {
    if (t.random == 0) t.random = 2463534242u;
    t.random ^= t.random << 13;
    t.random ^= t.random >> 17;
    return t.random ^= t.random << 5;
}

static void line_clear(line *l) {
    l->head = l->tail = 0;
    l->messages = l->bytes = 0;
}

static int line_put(line *l, const held *h, const char *to, const char *name, const void *data) {
    unsigned need = (unsigned)sizeof(*h) + h->to + h->name + h->len;
    unsigned char *p;
    if (sizeof(l->mem) - (l->tail - l->head) < need) return 0;
    if (sizeof(l->mem) - l->tail < need) {
        memmove(l->mem, l->mem + l->head, l->tail - l->head);
        l->tail -= l->head;
        l->head = 0;
    }
    p = l->mem + l->tail;
    memcpy(p, h, sizeof(*h));
    p += sizeof(*h);
    if (h->to) memcpy(p, to, h->to);
    if (h->name) memcpy(p + h->to, name, h->name);
    if (h->len) memcpy(p + h->to + h->name, data, h->len);
    l->tail += need;
    l->last_at = h->at;
    return 1;
}

/* The oldest one: its header is copied out, and the rest is at the returned address. */
static const unsigned char *line_peek(const line *l, held *h) {
    if (l->head == l->tail) return NULL;
    memcpy(h, l->mem + l->head, sizeof(*h));
    return l->mem + l->head + sizeof(*h);
}
/* Its bytes stay as they are until the next line_put. */
static void line_drop(line *l, const held *h) {
    l->head += (unsigned)sizeof(*h) + h->to + h->name + h->len;
    if (l->head == l->tail) l->head = l->tail = 0;
}

/* When something that is sent now arrives. */
static ludport_ms arrival(const line *l) {
    ludport_ms at = t.now;
    if (t.bad.delay_ms > 0) at += (ludport_ms)t.bad.delay_ms / 2;
    if (t.bad.uneven_ms > 0) at += next_random() % ((ludport_ms)t.bad.uneven_ms / 2 + 1);
    if (t.bad.stall_every_s > 0 && t.bad.stall_ms > 0) {
        ludport_ms every = (ludport_ms)t.bad.stall_every_s * 1000, stall = (ludport_ms)t.bad.stall_ms, in = (at - t.since) % every;
        if (stall > every) stall = every;
        if (in >= every - stall) at += every - in;
    }
    if (l->head != l->tail && ludport_ms_until(l->last_at, at) < 0) at = l->last_at; /* TCP keeps the order */
    return at;
}

/* ---------- on the way in ---------- */

/* The device's own times in the answer to a ping, as if the delay were real. */
static size_t late_pong(const ludport_message *m, ludport_ms late, unsigned char *out, size_t size) {
    ludport_values v;
    ludport_value time = ludport_get(m->data, "time");
    long number, sent, got;
    if (ludport_as_int(ludport_get(m->data, "n"), &number) != 0 || ludport_as_int(ludport_get(m->data, "sent"), &sent) != 0 ||
        ludport_as_int(ludport_get(m->data, "got"), &got) != 0)
        return 0;
    out[0] = LUDPORT_FRAME_WHOLE;
    ludport_values_start(&v, out + 1, size - 1);
    ludport_put_text(&v, "t", "pong");
    ludport_put_int(&v, "n", number);
    if (time.p) ludport_put_value(&v, "time", time);
    if ((unsigned long)number == t.asked) sent -= t.delayed_ms;
    ludport_put_int(&v, "sent", (long)((uint32_t)sent & 0x7fffffffu));
    ludport_put_int(&v, "got", (long)(((uint32_t)got + late) & 0x7fffffffu));
    return ludport_values_size(&v) > 0 ? ludport_values_size(&v) + 1 : 0;
}

static void show(const ludport_message *m) {
    long n, sent, got;
    if (strcmp(m->type, "welcome") == 0) {
        t.welcomed = t.was_welcomed = 1;
        t.coming = 0;
    }
    if (strcmp(m->type, "welcome") == 0 || strcmp(m->type, "limits") == 0) {
        if (ludport_as_int(ludport_get(ludport_get(m->data, "limits"), "maxBytesPerSecond"), &n) == 0 && n > 0) t.limit = (int)(n / 1024);
    } else if (strcmp(m->type, "pong") == 0 && ludport_as_int(ludport_get(m->data, "n"), &n) == 0) {
        if (ludport_as_int(ludport_get(m->data, "sent"), &sent) == 0 && ludport_as_int(ludport_get(m->data, "got"), &got) == 0) {
            t.ping_ms = (int)(((uint32_t)got - (uint32_t)sent) & 0x7fffffffu);
            t.pong_at = t.now;
            t.pinged = 1;
        }
        if (n == PING_NUMBER) return;
    }
    t.count++;
    if (t.cb) t.cb(m, t.user);
}

static void show_oldest(void) {
    held h;
    const unsigned char *frame = line_peek(&t.in, &h);
    ludport_message m;
    if (!frame) return;
    line_drop(&t.in, &h);
    if (h.kind == IN_PLAYERS) {
        memcpy(&t.players, frame, sizeof(t.players));
        return;
    }
    t.in.messages--;
    t.in.bytes -= h.len;
    if (ludport_message_read(&m, &t.players, frame, h.len)) show(&m);
}

static void lost(void) {
    line_clear(&t.in);
    line_clear(&t.out);
    t.welcomed = t.coming = 0;
}

/* The session's callback: this just arrived for real. */
static void hold(const ludport_message *m, void *user) {
    static unsigned char pong[96];
    const unsigned char *frame = m->frame;
    held h = {0};
    size_t size = m->size;
    (void)user;
    if (strcmp(m->type, "welcome") == 0) {
        lost(); /* a new connection: what was on its way over the old one is gone */
        t.coming = 1;
        memset(&t.last_players, 0, sizeof(t.last_players));
        memset(&t.players, 0, sizeof(t.players));
    } else if (!t.welcomed && !t.coming) {
        show(m); /* not in a room: the list of rooms, or an error. The state tells the game at the same moment */
        return;
    }
    h.from = t.now;
    h.at = arrival(&t.in);
    if (strcmp(m->type, "pong") == 0) {
        size = late_pong(m, h.at - t.now, pong, sizeof(pong));
        frame = pong;
        if (size == 0) return;
    }
    if (m->players && memcmp(m->players, &t.last_players, sizeof(t.last_players)) != 0) {
        t.last_players = *m->players;
        h.kind = IN_PLAYERS;
        h.len = (unsigned short)sizeof(t.last_players);
        while (!line_put(&t.in, &h, NULL, NULL, &t.last_players)) show_oldest();
    }
    h.kind = IN_MESSAGE;
    h.len = (unsigned short)size;
    while (size > 0xffff || !line_put(&t.in, &h, NULL, NULL, frame)) {
        if (t.in.head == t.in.tail) { /* larger than all the memory */
            show(m);
            return;
        }
        show_oldest();
    }
    t.in.messages++;
    t.in.bytes += (unsigned)size;
}

/* ---------- on the way out ---------- */

static int out_now(int kind, const char *to, const char *name, const void *data, size_t n) {
    const ludport_net *r = t.real;
    ludport_values v = {0};
    unsigned long number;
    v.buf = (unsigned char *)(uintptr_t)data; /* finished values: only read from here on */
    v.cap = v.len = n;
    switch (kind) {
        case OUT_ME: return r->set_me(r->user, &v);
        case OUT_SHARED: return r->set_shared(r->user, &v);
        case OUT_SHARED_NOW: return r->set_shared_now(r->user, &v);
        case OUT_EVENT: return r->send_event(r->user, to, name, n ? &v : NULL);
        case OUT_EVENT_BYTES: return r->send_event_bytes(r->user, name, data, n);
        default: memcpy(&number, data, sizeof(number)); return r->ping(r->user, number);
    }
}

/* What the limits count for it, near enough. */
static unsigned counted(const held *h) { return (unsigned)h->to + h->name + h->len + 4; }

static int send_or_hold(int kind, int frame, const char *to, const char *name, const void *data, size_t n) {
    size_t to_len = to ? strlen(to) + 1 : 0, name_len = name ? strlen(name) + 1 : 0;
    held h = {0};
    /* A mistake is the game's to hear at once, not later when nobody listens. */
    if (to_len > 65 || name_len > 65 || n + (frame ? ludport_packed_overhead(frame, to, name) : 0) > LUDPORT_MAX_FRAME)
        return LUDPORT_SESSION_TOO_BIG;
    h.at = arrival(&t.out);
    if (t.out.head == t.out.tail && ludport_ms_until(t.now, h.at) <= 0) return out_now(kind, to, name, data, n);
    if (t.real->state(t.real->user) != LUDPORT_SESSION_ONLINE) return out_now(kind, to, name, data, n);
    h.from = t.now;
    h.kind = (unsigned short)kind;
    h.len = (unsigned short)n;
    h.to = (unsigned char)to_len;
    h.name = (unsigned char)name_len;
    if (!line_put(&t.out, &h, to, name, data)) return LUDPORT_SESSION_QUEUE_FULL;
    t.out.messages++;
    t.out.bytes += counted(&h);
    return LUDPORT_SESSION_OK;
}

static void send_due(void) {
    held h;
    const unsigned char *p;
    while ((p = line_peek(&t.out, &h)) != NULL && ludport_ms_until(t.now, h.at) <= 0) {
        const char *to = h.to ? (const char *)p : NULL, *name = h.name ? (const char *)p + h.to : NULL;
        if (h.kind == OUT_PING) {
            memcpy(&t.asked, p + h.to + h.name, sizeof(t.asked));
            t.delayed_ms = (int)(t.now - h.from);
        }
        if (out_now(h.kind, to, name, p + h.to + h.name, h.len) == LUDPORT_SESSION_QUEUE_FULL) return; /* next frame */
        line_drop(&t.out, &h);
        t.out.messages--;
        t.out.bytes -= counted(&h);
    }
}

static int send_values(int kind, int frame, const char *to, const char *name, const ludport_values *v) {
    size_t n = v ? ludport_values_size(v) : 0;
    if (!v && kind != OUT_EVENT) return LUDPORT_SESSION_BAD_OPTIONS;
    if (v && n == 0) return LUDPORT_SESSION_TOO_BIG;
    return send_or_hold(kind, frame, to, name, v ? v->buf : NULL, n);
}

static int net_set_me(void *user, const ludport_values *v) { (void)user; return send_values(OUT_ME, LUDPORT_FRAME_ME, NULL, NULL, v); }
static int net_set_shared(void *user, const ludport_values *v) { (void)user; return send_values(OUT_SHARED, LUDPORT_FRAME_SHARED, NULL, NULL, v); }
static int net_set_shared_now(void *user, const ludport_values *v) {
    (void)user;
    return send_values(OUT_SHARED_NOW, LUDPORT_FRAME_SHARED, NULL, NULL, v);
}
static int net_event(void *user, const char *to, const char *name, const ludport_values *v) {
    (void)user;
    return send_values(OUT_EVENT, to ? LUDPORT_FRAME_TO : LUDPORT_FRAME_EVENT, to, name, v);
}
static int net_event_bytes(void *user, const char *name, const void *bytes, size_t n) {
    (void)user;
    return send_or_hold(OUT_EVENT_BYTES, LUDPORT_FRAME_EVENT, NULL, name, bytes, n);
}
static int net_ping(void *user, unsigned long number) {
    int r;
    (void)user;
    t.asked = number;
    t.delayed_ms = 0;
    r = send_or_hold(OUT_PING, 0, NULL, NULL, &number, sizeof(number));
    if (r == LUDPORT_SESSION_OK) t.asked_at = t.now;
    return r;
}

/* What is held back counts as sent, as it does when it is in the system's own buffers on a real bad network. */
static void net_traffic(void *user, ludport_session_traffic *out) {
    ludport_session_traffic r;
    (void)user;
    t.real->traffic(t.real->user, &r);
    if ((int)(r.sent_messages + t.out.messages - t.shown.sent_messages) > 0) t.shown.sent_messages = r.sent_messages + t.out.messages;
    if ((int)(r.sent_bytes + t.out.bytes - t.shown.sent_bytes) > 0) t.shown.sent_bytes = r.sent_bytes + t.out.bytes;
    t.shown.received_messages = r.received_messages - t.in.messages;
    t.shown.received_bytes = r.received_bytes - t.in.bytes;
    t.shown.waiting_messages = r.waiting_messages;
    t.shown.waiting_bytes = r.waiting_bytes;
    *out = t.shown;
}

static int net_start(void *user, const ludport_net_join *join) {
    (void)user;
    lost();
    t.was_welcomed = 0;
    return t.real->start(t.real->user, join);
}
static void net_stop(void *user) {
    (void)user;
    lost();
    t.was_welcomed = 0;
    t.real->stop(t.real->user);
}
static int net_state(void *user) {
    int state = t.real->state(t.real->user);
    (void)user;
    if (state != LUDPORT_SESSION_ONLINE || t.welcomed) return state;
    return t.was_welcomed ? LUDPORT_SESSION_RECONNECTING : LUDPORT_SESSION_JOINING_ROOM; /* its welcome is on its way */
}
static const char *net_problem_code(void *user) { (void)user; return t.real->problem_code(t.real->user); }
static const char *net_problem(void *user) { (void)user; return t.real->problem(t.real->user); }
static const char *net_fix(void *user) { (void)user; return t.real->fix(t.real->user); }

const ludport_net *ludport_nettest_net(const ludport_net *real) {
    static const ludport_net net = {.set_me = net_set_me,
                                    .set_shared = net_set_shared,
                                    .set_shared_now = net_set_shared_now,
                                    .send_event = net_event,
                                    .send_event_bytes = net_event_bytes,
                                    .ping = net_ping,
                                    .traffic = net_traffic,
                                    .start = net_start,
                                    .stop = net_stop,
                                    .state = net_state,
                                    .problem_code = net_problem_code,
                                    .problem = net_problem,
                                    .fix = net_fix};
    t.real = real;
    return &net;
}

/* ---------- once per frame ---------- */

void ludport_nettest_set(const ludport_nettest_conditions *c) {
    static const ludport_nettest_conditions good;
    t.bad = c ? *c : good;
    t.random = 0;
    t.since = t.dropped = t.on ? t.now : ludport_now();
}

void ludport_nettest_drop_now(void) { t.drop = 1; }

static void measure(void) {
    if (t.samples > 0 && ludport_ms_until(t.sampled, t.now) < METER_STEP_MS) return;
    t.sampled = t.now;
    t.newest = (t.newest + 1) % (METER_STEPS + 1);
    if (t.samples <= METER_STEPS) t.samples++;
    t.sample[t.newest].at = t.now;
    net_traffic(NULL, &t.sample[t.newest].traffic);
}

int ludport_nettest_update(ludport_on_message cb, void *user, ludport_ms now) {
    int online;
    held h;
    if (!t.real) t.real = ludport_net_session();
    t.now = now;
    t.on = 1;
    t.cb = cb;
    t.user = user;
    t.count = 0;
    LUDPORT_NETTEST_SESSION_UPDATE(hold, NULL);
    online = t.real->state(t.real->user) == LUDPORT_SESSION_ONLINE;
    if (!online && t.welcomed) lost();
    while (line_peek(&t.in, &h) && ludport_ms_until(now, h.at) <= 0) show_oldest();
    send_due();
    if (t.bad.drop_every_s > 0 && ludport_ms_until(t.dropped, now) >= t.bad.drop_every_s * 1000) t.drop = 1;
    if (t.drop && t.welcomed && LUDPORT_NETTEST_SESSION_RUN(ludport_session_lose, NULL, NULL) == LUDPORT_SESSION_OK) {
        t.drop = 0;
        t.dropped = now;
    }
    if (t.welcomed && ludport_ms_until(t.asked_at, now) >= PING_MS && ludport_ms_until(t.pong_at, now) >= PING_MS)
        net_ping(NULL, PING_NUMBER);
    measure();
    return t.count;
}

int ludport_nettest_meter(ludport_meter *out) {
    int first = t.samples > METER_STEPS ? (t.newest + 1) % (METER_STEPS + 1) : 1;
    const ludport_session_traffic *a = &t.sample[first].traffic, *b = &t.sample[t.newest].traffic;
    int32_t ms = t.samples > 1 ? ludport_ms_until(t.sample[first].at, t.sample[t.newest].at) : 0;
    float per_second = ms > 0 ? 1000.0f / (float)ms : 0.0f;
    out->sent_kbs = (float)(b->sent_bytes - a->sent_bytes) * per_second / 1024.0f;
    out->received_kbs = (float)(int)(b->received_bytes - a->received_bytes) * per_second / 1024.0f;
    out->messages_out = (float)(b->sent_messages - a->sent_messages) * per_second;
    out->messages_in = (float)(int)(b->received_messages - a->received_messages) * per_second;
    out->ping_ms = t.pinged ? t.ping_ms : -1;
    out->limit_kbs = t.limit;
    out->waiting_bytes = (int)(b->waiting_bytes + t.out.bytes);
    return 1;
}

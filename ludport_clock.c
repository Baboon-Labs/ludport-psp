#include "ludport_clock.h"

#include <string.h>

#define FIRST_ANSWERS 5      /* pings right after joining */
#define MORE_ANSWERS 8       /* on an uneven connection */
#define READY_ANSWERS 3      /* enough on an even one */
#define UNEVEN 100           /* ms between the quickest and the slowest answer */
#define BETWEEN_FIRST 20     /* ms */
#define BETWEEN 10000
#define NO_ANSWER 3000       /* ask again after this */
#define SLEPT 1000           /* a frame this long: the device slept, or loaded something */
#define LONGEST_TRIP 10000   /* anything above is nonsense */
#define OTHER_ROOM 2000      /* after a welcome, this much less than expected: the room was opened anew */
#define LONGEST_START 600000 /* 10 minutes */
#define START "_go"
#define NUMBERS 0x40000000UL /* the clock's own pings start here */

static void forget(ludport_clock *c) {
    c->known = c->start_set = c->count = c->next = 0;
    c->offset = c->target = 0;
    c->last_time = 0;
}

void ludport_clock_init(ludport_clock *c, const ludport_net *net) {
    memset(c, 0, sizeof(*c));
    c->net = net;
    c->number = NUMBERS;
}

static void measure(ludport_clock *c, ludport_ms now) {
    c->state = LUDPORT_CLOCK_MEASURING;
    c->answers = 0;
    c->next_ping = now;
}

/* Whole ms of the room's time. A room can be open for longer than 32 bits hold: only differences count. */
static int read_ms(ludport_value value, uint32_t *out) {
    long v;
    double large;
    if (ludport_as_int(value, &v) == 0) {
        *out = (uint32_t)v;
        return 0;
    }
    if (ludport_as_double(value, &large) != 0 || !(large >= 0.0 && large < 9e15)) return -1;
    *out = (uint32_t)(uint64_t)large;
    return 0;
}

/* The session stamps its pings with 31 bits of this device's clock. The full time, seen from a moment close by. */
static ludport_ms near_to(ludport_ms close, uint32_t stamp) {
    uint32_t before = (close - stamp) & 0x7fffffffu;
    return close - (before < 0x40000000u ? before : before - 0x80000000u);
}

ludport_ms ludport_clock_time(ludport_clock *c, ludport_ms now) {
    ludport_ms t = now + c->offset;
    if (!c->known) return c->state == LUDPORT_CLOCK_NO_SERVER_TIME ? now : 0;
    if (ludport_ms_until(c->last_time, t) < 0) return c->last_time;
    return c->last_time = t;
}

void ludport_clock_update(ludport_clock *c, ludport_ms now) {
    int32_t passed = ludport_ms_until(c->last_update, now), off;
    c->last_update = now;
    if (c->state == LUDPORT_CLOCK_OFF) return;
    if (c->net->state) {
        int state = c->net->state(c->net->user);
        if (state == LUDPORT_SESSION_OFF || state == LUDPORT_SESSION_FULL || state == LUDPORT_SESSION_FAILED) {
            c->state = LUDPORT_CLOCK_OFF;
            return;
        }
    }
    if ((passed > SLEPT || passed < 0) && c->state != LUDPORT_CLOCK_NO_SERVER_TIME) {
        measure(c, now);
        c->number = NUMBERS + ((c->number + 1) & 0xffffffUL); /* an answer from before it slept counts for nothing */
    }
    if (c->state != LUDPORT_CLOCK_NO_SERVER_TIME && ludport_ms_until(c->next_ping, now) >= 0 && c->net->ping) {
        unsigned long number = NUMBERS + ((c->number + 1) & 0xffffffUL);
        if (c->net->ping(c->net->user, number) == LUDPORT_SESSION_OK) {
            c->number = number;
            c->next_ping = now + NO_ANSWER;
        }
    }
    /* Little by little to the measured time: 5% faster or slower, so nothing stops or jumps. Far behind: at once. */
    off = (int32_t)(c->target - c->offset);
    if (off == 0 || !c->known || passed <= 0) return;
    if (off > 250) {
        c->offset = c->target;
    } else {
        int32_t most = passed > 100 ? 100 : passed;
        most = off < -250 ? most / 2 : (most + 19) / 20;
        c->offset += (uint32_t)(off > most ? most : off < -most ? -most : off);
    }
}

static int quickest(const ludport_clock *c) {
    int i, least = LONGEST_TRIP;
    for (i = 0; i < c->count; i++)
        if (c->trips[i] < least) least = c->trips[i];
    return least;
}

static int even(const ludport_clock *c) {
    int i, most = 0;
    for (i = 0; i < c->count; i++)
        if (c->trips[i] > most) most = c->trips[i];
    return most - quickest(c) <= UNEVEN;
}

/* An answer says: the room's time lies between what the server said when the ping left and when the answer came. All
 * answers are right at once, so what they have in common is much narrower than the quickest one alone. */
static void use_all(ludport_clock *c, ludport_ms now) {
    uint32_t base = c->offsets[0];
    int32_t low = -LONGEST_TRIP * 10, high = LONGEST_TRIP * 10;
    int i, best = 0;
    for (i = 0; i < c->count; i++) {
        /* Two clocks drift apart by up to 100 ms in 1,000 seconds, and each time is rounded to a ms. */
        int32_t around = (c->trips[i] + 1) / 2 + ludport_ms_until(c->measured_at[i], now) / 10000 + 1;
        int32_t middle = (int32_t)(c->offsets[i] - base);
        if (middle - around > low) low = middle - around;
        if (middle + around < high) high = middle + around;
        if (c->trips[i] <= c->trips[best]) best = i;
    }
    if (low <= high) {
        c->target = base + (uint32_t)(low + (high - low) / 2);
        c->off = (unsigned short)((high - low + 1) / 2);
    } else { /* they contradict each other: something is wrong with one of the clocks */
        c->target = c->offsets[best];
        c->off = (unsigned short)((c->trips[best] + 1) / 2);
    }
}

static void on_pong(ludport_clock *c, ludport_value pong, ludport_ms now) {
    uint32_t n, time, sent, got;
    int32_t trip;
    int steady;
    if (read_ms(ludport_get(pong, "n"), &n) != 0 || n != c->number || c->state == LUDPORT_CLOCK_OFF) return;
    if (read_ms(ludport_get(pong, "sent"), &sent) != 0 || read_ms(ludport_get(pong, "got"), &got) != 0) return;
    got = near_to(now, got);
    sent = near_to(got, sent);
    trip = ludport_ms_until(sent, got);
    if (trip < 0 || trip > LONGEST_TRIP || ludport_ms_until(got, now) < -50) return;
    c->trip = (unsigned short)trip;
    if (read_ms(ludport_get(pong, "time"), &time) != 0) {
        c->state = LUDPORT_CLOCK_NO_SERVER_TIME;
        return;
    }
    if (c->answers == 0) c->count = c->next = 0; /* what was measured before the sleep or the dropout is no use now */
    if (c->answers < 255) c->answers++;
    c->offsets[c->next] = time + (uint32_t)trip / 2u - got;
    c->trips[c->next] = (unsigned short)trip;
    c->measured_at[c->next] = now;
    c->next = (unsigned char)((c->next + 1) % LUDPORT_CLOCK_SAMPLES);
    if (c->count < LUDPORT_CLOCK_SAMPLES) c->count++;
    steady = even(c);
    c->next_ping = now + (c->answers < (steady ? FIRST_ANSWERS : MORE_ANSWERS) ? BETWEEN_FIRST : BETWEEN);
    if (c->state == LUDPORT_CLOCK_MEASURING && c->answers < (steady ? READY_ANSWERS : FIRST_ANSWERS)) return;
    use_all(c, now);
    if (c->state == LUDPORT_CLOCK_MEASURING) {
        if (c->known && (int32_t)(c->target - c->offset) < -OTHER_ROOM) c->known = 0;
        if (!c->known) {
            c->offset = c->target;
            c->last_time = now + c->offset;
            c->known = 1;
        }
        c->state = LUDPORT_CLOCK_READY;
    }
}

/* What start_set says is known: */
enum { START_HERE = 1, START_ROOM = 2 };

/* {"at": room time, "in": ms from when it was sent}, or null: no start. */
static void on_start(ludport_clock *c, ludport_value value, int old, ludport_ms now) {
    uint32_t at = 0, in;
    if (ludport_is_null(value)) {
        c->start_set = 0;
        return;
    }
    if (read_ms(ludport_get(value, "in"), &in) != 0 || in > LONGEST_START) return;
    c->start_set = read_ms(ludport_get(value, "at"), &at) == 0 ? START_ROOM : 0;
    /* Set before we joined: only the room's time can tell how long it takes. Without that, it counts as begun. */
    if (!old || !c->start_set) c->start_set |= START_HERE;
    c->start_at = at;
    c->start_in = (int32_t)in;
    c->start_here = old ? now : now + in;
}

void ludport_clock_on_message(ludport_clock *c, const ludport_message *m, ludport_ms now) {
    int welcome = strcmp(m->type, "welcome") == 0;
    int old = welcome || strcmp(m->from, "server") == 0; /* set a while ago: part of the welcome, or a correction */
    ludport_value start;
    if (strcmp(m->type, "pong") == 0) {
        on_pong(c, m->data, now);
        return;
    }
    if (!welcome && strcmp(m->type, "state") != 0) return;
    if (welcome) {
        char room[sizeof(c->room)] = "";
        ludport_as_text(ludport_get(m->data, "room"), room, sizeof(room));
        if (strcmp(room, c->room) != 0) forget(c);
        memcpy(c->room, room, sizeof(room));
        measure(c, now);
    }
    start = ludport_get(m->shared, START);
    if (start.p && !(old && c->start_set)) on_start(c, start, old, now);
    else if (start.p) { /* back in the room: only a different start is news */
        uint32_t at;
        if (ludport_is_null(start)) c->start_set = 0;
        else if (read_ms(ludport_get(start, "at"), &at) == 0 && (!(c->start_set & START_ROOM) || at != c->start_at)) on_start(c, start, 1, now);
    } else if (welcome) c->start_set = 0;
}

ludport_clock_status ludport_clock_state(const ludport_clock *c) { return (ludport_clock_status)c->state; }

int ludport_clock_error(const ludport_clock *c) {
    int off = (int32_t)(c->target - c->offset);
    if (c->state != LUDPORT_CLOCK_READY) return -1;
    return c->off + (off < 0 ? -off : off) + 1;
}

int ludport_clock_ping(const ludport_clock *c) {
    return c->count > 0 || c->state == LUDPORT_CLOCK_NO_SERVER_TIME ? c->trip : -1;
}

int ludport_clock_start_in(ludport_clock *c, ludport_ms now, int ms) {
    unsigned char buf[32];
    ludport_values v;
    int r;
    ludport_ms at;
    if (ms < 0) ms = 0;
    if (ms > LONGEST_START) ms = LONGEST_START;
    at = ludport_clock_time(c, now) + (ludport_ms)ms;
    if (c->state == LUDPORT_CLOCK_OFF || (!c->known && c->state != LUDPORT_CLOCK_NO_SERVER_TIME)) return LUDPORT_SESSION_NOT_ONLINE;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_object(&v, START);
    if (c->known) ludport_put_int(&v, "at", (int32_t)at);
    ludport_put_int(&v, "in", ms);
    ludport_put_end(&v);
    r = ludport_net_set_shared_now(c->net, &v);
    if (r != LUDPORT_SESSION_OK) return r;
    c->start_set = c->known ? START_ROOM | START_HERE : START_HERE; /* the server doesn't send our own change back */
    c->start_at = at;
    c->start_in = ms;
    c->start_here = now + (ludport_ms)ms;
    return r;
}

int ludport_clock_start_clear(ludport_clock *c) {
    unsigned char buf[8];
    ludport_values v;
    int r;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_null(&v, START);
    r = ludport_net_set_shared_now(c->net, &v);
    if (r == LUDPORT_SESSION_OK) c->start_set = 0;
    return r;
}

int ludport_clock_start_left(ludport_clock *c, ludport_ms now, int32_t *left) {
    if (!c->start_set || c->state == LUDPORT_CLOCK_OFF) return 0;
    if ((c->start_set & START_ROOM) && c->known) {
        *left = ludport_ms_until(ludport_clock_time(c, now), c->start_at);
        /* Further away than when it was set, and more than two clocks can differ: a kept world was opened again, so its time
         * began anew. That start is over, and stays so when the new time gets there. */
        if (*left > c->start_in + LONGEST_TRIP / 2) {
            c->start_set = START_HERE;
            c->start_here = now - LONGEST_START;
            *left = -LONGEST_START;
        }
    } else if (c->start_set & START_HERE) *left = ludport_ms_until(now, c->start_here);
    else return 0; /* known in a moment, once the clock is ready */
    return 1;
}

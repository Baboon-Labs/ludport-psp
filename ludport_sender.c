#include "ludport_sender.h"

#include <string.h>

/* ludport_send_value.state */
#define IS_ON 1      /* ludport_sender_enable */
#define IS_SET 2     /* the game has given it a value */
#define IS_KNOWN 4   /* the others have `sent` */
#define IS_GOING 8   /* in the message being built */

#define DEFAULT_RATE 15
#define HIGHEST_RATE 60
#define LONGEST_GAP 500 /* ms: 2 a second */
#define LATER_GAP_MS 1000
#define TURN_MS 250 /* the longest that values wait behind important messages, unless the speed is lower anyway */
#define SLOW_MS 3000
#define ASK_MS 1000       /* nothing came from the server for this long while sending: ask for an answer */
#define HANGS_MS 1800     /* and for this long: the network hangs, so stop */
#define ASK_NUMBER 0x7fffffffUL /* not one of ludport_clock.h's pings */
#define MOST_WAITING 2048 /* bytes in the session's queue: the network isn't keeping up */
#define TIME_BYTES 8       /* "_t" and its number */
#define ROOM_TIME_BYTES 10 /* "_rt" and its number */
#define REST_AFTER_MS 60   /* nothing moved for this long: say so, or the others carry the movement on */
#define PATCH_BYTES (LUDPORT_MAX_FRAME - 16) /* what the server puts around it for the others also has to fit */
#define LARGEST 2000000000.0f

/* Thousandths in one second at nine tenths of the server's limit: how much the sender lets pile up. */
static int32_t full(int per_second) { return (int32_t)per_second * 900; }

void ludport_sender_init(ludport_sender *s, const ludport_net *net, ludport_send_value *values, int capacity) {
    memset(s, 0, sizeof(*s));
    s->net = net;
    s->values = values;
    s->capacity = capacity;
    s->rate = DEFAULT_RATE;
    s->gap_now = 1000 / DEFAULT_RATE;
    s->max_messages = 30; /* until the server says */
    s->max_bytes = 8192;
}

void ludport_sender_rate(ludport_sender *s, int per_second) {
    s->rate = per_second < 1 ? 1 : per_second > HIGHEST_RATE ? HIGHEST_RATE : per_second;
    s->gap_now = 1000 / s->rate;
}

void ludport_sender_times(ludport_sender *s) { s->times = 1; }

/* ---------- values ---------- */

static int add(ludport_sender *s, const char *key, ludport_send_priority priority) {
    ludport_send_value *v;
    size_t n = key ? strlen(key) : 0;
    if (s->count >= s->capacity || n < 1 || n > 40) return -1;
    v = &s->values[s->count];
    memset(v, 0, sizeof(*v));
    v->key = key;
    v->priority = (unsigned char)priority;
    v->state = IS_ON;
    return s->count++;
}

int ludport_sender_number(ludport_sender *s, const char *key, int decimals, ludport_send_priority priority) {
    int at = add(s, key, priority);
    if (at >= 0) s->values[at].decimals = (unsigned char)(decimals < 0 ? 0 : decimals > 3 ? 3 : decimals);
    return at;
}

static int add_data(ludport_sender *s, const char *key, void *buffer, size_t size, ludport_send_priority priority, int raw) {
    int at;
    if (!buffer || size < 2 || size > 4096) return -1;
    at = add(s, key, priority);
    if (at < 0) return -1;
    s->values[at].data = (unsigned char *)buffer;
    s->values[at].data_size = (unsigned short)(size / 2);
    s->values[at].raw = (unsigned char)raw;
    return at;
}

int ludport_sender_text(ludport_sender *s, const char *key, void *buffer, size_t size, ludport_send_priority priority) {
    return add_data(s, key, buffer, size, priority, 0);
}

int ludport_sender_bytes(ludport_sender *s, const char *key, void *buffer, size_t size, ludport_send_priority priority) {
    return add_data(s, key, buffer, size, priority, 1);
}

static ludport_send_value *value_at(ludport_sender *s, int value) {
    return value >= 0 && value < s->count ? &s->values[value] : NULL;
}

void ludport_sender_shared(ludport_sender *s, int value) {
    ludport_send_value *v = value_at(s, value);
    if (v) v->shared = 1;
}

void ludport_sender_enable(ludport_sender *s, int value, int on) {
    ludport_send_value *v = value_at(s, value);
    if (!v || !on == !(v->state & IS_ON)) return;
    v->state = (unsigned char)(on ? (v->state | IS_ON) & ~IS_KNOWN : v->state & ~IS_ON);
}

void ludport_sender_set(ludport_sender *s, int value, float number) {
    static const float scale[] = {1.0f, 10.0f, 100.0f, 1000.0f};
    ludport_send_value *v = value_at(s, value);
    if (!v || v->data || number != number) return; /* "not a number" keeps the old value */
    number *= scale[v->decimals];
    if (number > LARGEST) number = LARGEST;
    if (number < -LARGEST) number = -LARGEST;
    v->now = (int32_t)(number < 0.0f ? number - 0.5f : number + 0.5f);
    v->state |= IS_SET;
}

void ludport_sender_set_int(ludport_sender *s, int value, int32_t number) {
    ludport_send_value *v = value_at(s, value);
    int i;
    if (!v || v->data) return;
    for (i = 0; i < v->decimals; i++) {
        if (number > 200000000) number = 200000000;
        if (number < -200000000) number = -200000000;
        number *= 10;
    }
    v->now = number;
    v->state |= IS_SET;
}

/* The most bytes a value can take in a message, its key included. */
static size_t room_for(const ludport_send_value *v, size_t n) { return strlen(v->key) + 2 + (v->data ? n + 3 : 6); }

static size_t time_bytes(const ludport_sender *s) { return TIME_BYTES + (s->room_time ? ROOM_TIME_BYTES : 0); }

static int set_data(const ludport_sender *s, ludport_send_value *v, const void *bytes, size_t n) {
    if (n > v->data_size || room_for(v, n) + time_bytes(s) + 4 > PATCH_BYTES) return -1; /* it would never fit in a message */
    if (n > 0) memcpy(v->data, bytes, n);
    v->now = (int32_t)n;
    v->state |= IS_SET;
    return 0;
}

int ludport_sender_set_text(ludport_sender *s, int value, const char *text) {
    ludport_send_value *v = value_at(s, value);
    return v && v->data && !v->raw ? set_data(s, v, text, text ? strlen(text) : 0) : -1;
}

int ludport_sender_set_bytes(ludport_sender *s, int value, const void *bytes, size_t n) {
    ludport_send_value *v = value_at(s, value);
    return v && v->data && v->raw && (bytes || n == 0) ? set_data(s, v, bytes, n) : -1;
}

static int waits(const ludport_send_value *v) {
    if ((v->state & (IS_ON | IS_SET)) != (IS_ON | IS_SET)) return 0;
    if (!(v->state & IS_KNOWN) || v->now != v->sent) return 1;
    return v->data && memcmp(v->data, v->data + v->data_size, (size_t)v->now) != 0;
}

static void put_value(ludport_values *out, const ludport_send_value *v) {
    if (!v->data) ludport_put_fixed(out, v->key, v->now, v->decimals);
    else if (v->raw) ludport_put_bytes(out, v->key, v->data, (size_t)v->now);
    else ludport_put_text_n(out, v->key, (const char *)v->data, (size_t)v->now);
}

/* ---------- how fast ---------- */

static void slow_down(ludport_sender *s, ludport_ms now) { s->slow_until = now + SLOW_MS; }

/* The smaller share that is left of what may pile up, messages or bytes: 0 to 256. */
static int left_share(const ludport_sender *s) {
    int m = s->messages_left / (full(s->max_messages) / 256 + 1), b = s->bytes_left / (full(s->max_bytes) / 256 + 1);
    return m < b ? m : b;
}

/* How many ms apart `cost` can go out for good, next to everything else that is sent. With more than half of what may
 * pile up left it's a little sooner, with less a little later. */
static int lasting_gap(int per_second, int other, int cost, int share) {
    int32_t left = ((int32_t)per_second * 9 / 10 - other) * (128 + share) / 256;
    int32_t gap = left > 0 ? (int32_t)cost * 1000 / left : LONGEST_GAP;
    return gap > LONGEST_GAP ? LONGEST_GAP : (int)gap;
}

/* How long to wait until the next update: as chosen, or what lasts, up to half a second. Never more than 15% longer than
 * the last time, so the others see it coming. since: ms after the one before; below 0 when there was none. */
static void next_gap(ludport_sender *s, int chosen, int32_t since, ludport_ms now) {
    int share = left_share(s), goal = chosen, step, gap;
    if (since > 0 && since <= 1000) {
        s->other_bytes += (s->between_bytes * 1000 / since - s->other_bytes) / 4;
        s->other_messages += (s->between_messages * 1000 / since - s->other_messages) / 4;
    }
    if (chosen < LONGEST_GAP) {
        gap = lasting_gap(s->max_bytes, s->other_bytes, s->spent_bytes, share);
        if (gap > goal) goal = gap;
        gap = lasting_gap(s->max_messages * 100, s->other_messages * 100, s->spent_messages * 100, share);
        if (gap > goal) goal = gap;
        if (ludport_ms_until(now, s->slow_until) > 0) goal = LONGEST_GAP;
    }
    s->spent_bytes = s->spent_messages = 0;
    step = s->gap_now * 15 / 100;
    if (step < 1) step = 1;
    if (goal > s->gap_now + step) goal = s->gap_now + step;
    if (goal < s->gap_now - step) goal = s->gap_now - step;
    s->gap_now = goal;
}

static void forget_sent(ludport_sender *s) {
    int i;
    for (i = 0; i < s->count; i++) s->values[i].state &= (unsigned char)~IS_KNOWN;
}

/* Takes off what went out since the last look, whoever sent it. What waits in the queue counts as sent; once it is, its
 * real size replaces the estimate, so this can also give something back. */
static void settle(ludport_sender *s) {
    ludport_session_traffic t;
    int32_t messages, bytes;
    s->net->traffic(s->net->user, &t);
    t.sent_messages += t.waiting_messages;
    t.sent_bytes += t.waiting_bytes;
    messages = (int32_t)(t.sent_messages - s->messages_counted);
    bytes = (int32_t)(t.sent_bytes - s->bytes_counted);
    s->messages_left -= messages * 1000;
    s->bytes_left -= bytes * 1000;
    s->spent_messages += messages;
    s->spent_bytes += bytes;
    s->messages_counted = t.sent_messages;
    s->bytes_counted = t.sent_bytes;
}

static int32_t refilled(int32_t left, int per_second, int32_t passed) {
    int64_t now = (int64_t)left + (int64_t)passed * per_second * 9 / 10;
    return now > full(per_second) ? full(per_second) : (int32_t)now;
}

/* What may go out grows with the time that passed. */
static void refill(ludport_sender *s, ludport_ms now) {
    int32_t passed = s->started ? ludport_ms_until(s->last_update, now) : 1000;
    if (passed < 0) passed = 0;
    if (passed > 10000) passed = 10000;
    s->last_update = now;
    s->started = 1;
    settle(s);
    s->messages_left = refilled(s->messages_left, s->max_messages, passed);
    s->bytes_left = refilled(s->bytes_left, s->max_bytes, passed);
}

/* A new connection starts with fresh limits. */
static void fill_up(ludport_sender *s) {
    settle(s);
    s->messages_left = full(s->max_messages);
    s->bytes_left = full(s->max_bytes);
}

/* Returns 1 when it went out. */
static int went_out(ludport_sender *s, int result, ludport_ms now) {
    if (result == LUDPORT_SESSION_OK) {
        settle(s);
        return 1;
    }
    if (result == LUDPORT_SESSION_NOT_ONLINE) s->joined = 0; /* until the next welcome */
    if (result == LUDPORT_SESSION_QUEUE_FULL) slow_down(s, now);
    return 0;
}

/* ---------- important messages: "to" and the name, each with its NUL, two length bytes, and the data as it is sent ---------- */

static int add_event(ludport_sender *s, const char *to, const char *name, const unsigned char *data, size_t n) {
    size_t to_size = (to ? strlen(to) : 0) + 1, name_size = (name ? strlen(name) : 0) + 1;
    size_t size = to_size + name_size + 2 + n;
    unsigned char *p = s->events + s->events_used;
    /* An empty receiver is a mistake, not everybody. */
    if (to && (to_size < 2 || to_size > 65)) return LUDPORT_SESSION_TOO_BIG;
    if (name_size < 2 || name_size > 65 || size > sizeof(s->events)) return LUDPORT_SESSION_TOO_BIG;
    if (!s->joined) return LUDPORT_SESSION_NOT_ONLINE;
    if (size > sizeof(s->events) - s->events_used) return LUDPORT_SESSION_QUEUE_FULL;
    memcpy(p, to ? to : "", to_size);
    memcpy(p += to_size, name, name_size);
    p += name_size;
    *p++ = (unsigned char)(n >> 8);
    *p++ = (unsigned char)n;
    if (n > 0) memcpy(p, data, n);
    s->events_used = (unsigned short)(s->events_used + size);
    return LUDPORT_SESSION_OK;
}

int ludport_sender_event_to(ludport_sender *s, const char *to, const char *name, const ludport_values *data) {
    size_t n = data ? ludport_values_size(data) : 0;
    if (data && n == 0) return LUDPORT_SESSION_TOO_BIG; /* they didn't fit their own buffer */
    return add_event(s, to, name, data ? data->buf : NULL, n);
}

int ludport_sender_event(ludport_sender *s, const char *name, const ludport_values *data) {
    return ludport_sender_event_to(s, NULL, name, data);
}

int ludport_sender_event_bytes(ludport_sender *s, const char *name, const void *bytes, size_t n) {
    unsigned char packed[LUDPORT_SENDER_EVENTS];
    ludport_values v;
    /* A list of one is packed as its head and the item. Only the item goes out. */
    ludport_values_start_list(&v, packed, sizeof(packed));
    ludport_put_bytes(&v, NULL, bytes, n);
    if (ludport_values_size(&v) == 0) return LUDPORT_SESSION_TOO_BIG;
    return add_event(s, NULL, name, packed + 1, ludport_values_size(&v) - 1);
}

/* leave_room: the values have waited long enough, so what they need to go out next is left for them. */
static void send_events(ludport_sender *s, int leave_room, ludport_ms now) {
    int32_t messages = leave_room ? 2000 : 1000, bytes = leave_room ? full(s->max_bytes) / 16 : 0;
    size_t at = 0;
    while (at < s->events_used && s->messages_left >= messages && s->bytes_left > bytes) {
        const char *to = (const char *)s->events + at, *name = to + strlen(to) + 1;
        unsigned char *p = (unsigned char *)name + strlen(name) + 1;
        size_t n = (size_t)p[0] << 8 | p[1];
        ludport_values v;
        memset(&v, 0, sizeof(v));
        v.buf = p + 2;
        v.cap = v.len = n;
        if (!went_out(s, s->net->send_event(s->net->user, to[0] ? to : NULL, name, n > 0 ? &v : NULL), now)) break;
        at = (size_t)(p + 2 + n - s->events);
    }
    s->events_used = (unsigned short)(s->events_used - at);
    if (at > 0 && s->events_used > 0) memmove(s->events, s->events + at, s->events_used);
}

/* ---------- once per frame ---------- */

/* When this is. After a rest also how long ago it ended, because the others don't know that it stood still until then. */
static void put_time(const ludport_sender *s, ludport_values *out, ludport_ms now) {
    int32_t rest = 0;
    if (s->was_idle) {
        rest = (ludport_ms_until(s->last_idle, now) + 5) / 10;
        rest = rest < 1 ? 1 : rest > 99 ? 99 : rest;
    }
    ludport_put_int(out, LUDPORT_SENT_KEY, (long)(now % LUDPORT_SENT_ROUND) + rest * LUDPORT_SENT_ROUND);
}

/* The room time, for ludport_ahead.h. Returns 1 when it is known. */
static int put_room_time(const ludport_sender *s, ludport_values *out, ludport_ms now) {
    ludport_ms t = s->room_time ? s->room_time(s->room_clock, now) : 0;
    if (t == 0 || t > 0x7fffffffu) return 0;
    ludport_put_int(out, LUDPORT_ROOM_TIME_KEY, (long)t);
    return 1;
}

/* Sends the waiting values of one kind (mine or shared) in one message. Returns 1 when it went out. */
static int send_values(ludport_sender *s, int shared, int later_too, ludport_ms now) {
    unsigned char buf[PATCH_BYTES];
    ludport_values out;
    int n, i, count = 0, result, left_over = -1, timed;
    ludport_values_start(&out, buf, sizeof(buf));
    for (n = 0; n < s->count; n++) {
        ludport_send_value *v;
        i = (s->first_value + n) % s->count;
        v = &s->values[i];
        if (v->shared != shared || !waits(v) || (v->priority == LUDPORT_SEND_LATER && !later_too)) continue;
        /* 2: the count in front grows when there are many values. */
        if (out.len + room_for(v, (size_t)v->now) + time_bytes(s) + 2 > sizeof(buf)) {
            if (left_over < 0) left_over = i; /* it stays waiting for the next message */
            continue;
        }
        put_value(&out, v);
        v->state |= IS_GOING;
        count++;
    }
    if (count == 0) return 0;
    if (s->times) put_time(s, &out, now);
    timed = !shared && put_room_time(s, &out, now);
    result = (shared ? s->net->set_shared : s->net->set_me)(s->net->user, &out);
    result = went_out(s, result, now);
    for (i = 0; i < s->count; i++) {
        ludport_send_value *v = &s->values[i];
        if (!(v->state & IS_GOING)) continue;
        v->state &= (unsigned char)~IS_GOING;
        if (!result) continue;
        v->state |= IS_KNOWN;
        v->sent = v->now;
        if (v->data) memcpy(v->data + v->data_size, v->data, (size_t)v->now);
    }
    if (result && left_over >= 0) s->first_value = left_over;
    if (result && timed) {
        s->moving = 1;
        s->last_time = now;
    }
    return result;
}

/* My values stay the same: says once when that was, with the room time alone. */
static void send_rest(ludport_sender *s, ludport_ms now) {
    unsigned char buf[16];
    ludport_values out;
    int32_t after = s->gap_now * 3 / 2;
    if (ludport_ms_until(s->last_time, now) < (after > REST_AFTER_MS ? after : REST_AFTER_MS)) return;
    if (s->messages_left < 1000 || s->bytes_left <= 0) return;
    ludport_values_start(&out, buf, sizeof(buf));
    if (put_room_time(s, &out, now) && went_out(s, s->net->set_me(s->net->user, &out), now)) s->moving = 0;
}

/* 1 while the network hangs. TCP keeps what is sent then and delivers it all at once later, more than the server takes in
 * one go. So it stops until something comes from the server again; in a quiet room it asks for that with a ping. */
static int hangs(ludport_sender *s, ludport_ms now) {
    ludport_session_traffic t;
    int32_t quiet;
    s->net->traffic(s->net->user, &t);
    if (t.received_messages != s->heard) {
        s->heard = t.received_messages;
        s->last_heard = now;
        s->asked = 0;
        if (s->hung) {
            /* All that was sent meanwhile has just arrived and used up what the server lets pile up. */
            s->hung = 0;
            if (s->messages_left > full(s->max_messages) / 8) s->messages_left = full(s->max_messages) / 8;
            if (s->bytes_left > full(s->max_bytes) / 8) s->bytes_left = full(s->max_bytes) / 8;
        }
    }
    quiet = ludport_ms_until(s->last_heard, now);
    if (quiet < ASK_MS || (s->gap_now > 250 && s->events_used == 0)) return 0; /* or so few that it doesn't matter */
    if (!s->asked) {
        /* After a rest this is the first sign that somebody is needed at the other end: count from here. */
        if (s->net->ping == NULL || s->net->ping(s->net->user, ASK_NUMBER) != LUDPORT_SESSION_OK) return 0;
        s->asked = 1;
        s->last_heard = now - ASK_MS;
        return 0;
    }
    if (quiet >= HANGS_MS) s->hung = 1;
    return s->hung;
}

void ludport_sender_update(ludport_sender *s, ludport_ms now) {
    int i, waiting = 0, mine = 0, first = 0, turn, later_too, sent, most = s->max_messages * 9 / 10, chosen;
    int32_t since;
    ludport_session_traffic t;
    refill(s, now);
    if (!s->joined) return;
    for (i = 0; i < s->count; i++)
        if (waits(&s->values[i])) {
            waiting = 1;
            if (!s->values[i].shared && s->values[i].priority != LUDPORT_SEND_LATER) mine = 1;
            if (s->values[i].priority == LUDPORT_SEND_FIRST) first = 1;
        }
    if (!waiting) {
        s->last_idle = now;
        s->was_idle = 1;
    }
    if ((!waiting && !s->moving && s->events_used == 0) || hangs(s, now)) return;
    if (s->moving && !mine) send_rest(s, now);
    /* Many important messages can wait, above all after a hang. They would take everything there is until the last one
     * is out, and the others would see this player in an old place for seconds. So the values get their turn in between. */
    since = ludport_ms_until(s->last_send, now);
    turn = waiting && (since < 0 || (since >= TURN_MS && since >= s->gap_now));
    send_events(s, turn, now);
    if (!waiting || !s->joined) return;
    if (most < 1) most = 1;
    chosen = 1000 / (s->rate < most ? s->rate : most);
    if (s->gap_now < chosen) s->gap_now = chosen;
    if (since >= 0 && since < s->gap_now && !(first && since >= 1000 / most)) return;
    s->net->traffic(s->net->user, &t);
    if (t.waiting_bytes > MOST_WAITING) { /* the network isn't keeping up */
        slow_down(s, now);
        return;
    }
    /* An eighth stays free for important messages, except when they are what the values wait for. */
    if (turn && s->events_used > 0 ? s->messages_left < 1000 || s->bytes_left <= 0 : left_share(s) < 32) return;
    later_too = s->gap_now <= chosen || ludport_ms_until(s->last_later, now) >= LATER_GAP_MS;
    s->between_bytes = s->spent_bytes; /* everything but the values */
    s->between_messages = s->spent_messages;
    s->spent_bytes = s->spent_messages = 0;
    sent = send_values(s, 0, later_too, now);
    if (s->joined) sent |= send_values(s, 1, later_too, now);
    if (!sent) return;
    s->was_idle = 0;
    /* Counted from when it was due, not from this frame, so the rate comes out right whatever the frame rate is. */
    s->last_send = since >= s->gap_now && since < 2 * s->gap_now ? s->last_send + (ludport_ms)s->gap_now : now;
    if (later_too) s->last_later = now;
    next_gap(s, chosen, since, now);
}

static void read_limits(ludport_sender *s, const ludport_message *m) {
    ludport_value limits = ludport_get(m->data, "limits");
    long n;
    if (ludport_as_int(ludport_get(limits, "maxMessagesPerSecond"), &n) == 0 && n > 0) s->max_messages = n > 1000 ? 1000 : (int)n;
    if (ludport_as_int(ludport_get(limits, "maxBytesPerSecond"), &n) == 0 && n > 0) s->max_bytes = n > 1000000 ? 1000000 : (int)n;
}

void ludport_sender_on_message(ludport_sender *s, const ludport_message *m, ludport_ms now) {
    if (strcmp(m->type, "welcome") == 0) {
        char me[sizeof(s->me)];
        if (ludport_as_text(ludport_get(m->data, "you"), me, sizeof(me)) != 0) me[0] = '\0';
        if (strcmp(me, s->me) != 0) {
            s->events_used = 0; /* a new player: the old messages would be wrong here */
            strcpy(s->me, me);
        }
        read_limits(s, m);
        fill_up(s);
        s->joined = 1;
        s->gap_now = 1000 / s->rate;
        s->other_bytes = s->other_messages = s->spent_bytes = s->spent_messages = 0;
        s->slow_until = now;
        s->was_idle = s->moving = 0;
        s->last_heard = now;
        s->asked = s->hung = 0;
        forget_sent(s);
    } else if (strcmp(m->type, "limits") == 0) {
        read_limits(s, m);
    } else if (strcmp(m->type, "error") == 0) {
        char code[24];
        if (ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code)) != 0) return;
        if (strcmp(code, "RATE_LIMITED") != 0 && strcmp(code, "DATA_RATE_LIMITED") != 0) return;
        s->refused++;
        /* The refused message is lost and nobody says which it was: slow down, then send every value again. */
        if (ludport_ms_until(now, s->slow_until) < SLOW_MS - 500) slow_down(s, now);
        /* What it thought was left wasn't. Enough stays to go on at a lower speed. */
        if (s->messages_left > full(s->max_messages) / 4) s->messages_left = full(s->max_messages) / 4;
        if (s->bytes_left > full(s->max_bytes) / 4) s->bytes_left = full(s->max_bytes) / 4;
        forget_sent(s);
    }
}

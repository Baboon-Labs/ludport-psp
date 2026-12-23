#include "ludport_turns.h"

#include <string.h>

/* Shared, by the leader: {"n": number, "at": place in the order, -1 when stopped, "end": room time, "ms": the timer,
 * "acc": which of the last turn numbers ended with an accepted move}. */
#define TURN "_turn"
#define ORDER "_order" /* shared, by the leader: the player ids, in order. Written only when it changes */
#define MOVE "_move"   /* an event by the player: {"n": number, "d": the values, "done": 1} */
#define NO "_no"       /* an event by the leader: {"n": number}: that move isn't allowed */

#define CROSS_MS 3000 /* another player's word this soon after the leader's can have crossed it */
#define AGAIN_MS 2000 /* a move without an answer is sent again */
#define REMEMBERED 30 /* turn numbers in "acc" */

enum { SAID_NOW = 1, SAID_LATELY };

static const ludport_value nothing = {NULL, NULL};

static unsigned short after(unsigned short n) { return n == 65535 ? 1 : (unsigned short)(n + 1); }
/* How many turn numbers from a to b; negative when b is the older one. */
static int steps(unsigned short a, unsigned short b) { return (int16_t)(unsigned short)(b - a); }

void ludport_turns_init(ludport_turns *t, ludport_room *r, ludport_clock *c, const ludport_net *net) {
    memset(t, 0, sizeof(*t));
    t->room = r;
    t->clock = c;
    t->net = net;
    t->at = -1;
    t->newcomers = 1;
    t->patience_ms = 15000;
}

void ludport_turns_rules(ludport_turns *t, ludport_turns_allowed allowed, ludport_turns_apply apply, void *user) {
    t->allowed = allowed;
    t->apply = apply;
    t->user = user;
}

void ludport_turns_players(ludport_turns *t, uint32_t places) { t->players = places; }
void ludport_turns_patience(ludport_turns *t, uint32_t ms) { t->patience_ms = ms; }
void ludport_turns_newcomers(ludport_turns *t, int on) {
    t->newcomers = (unsigned char)(on != 0);
    t->order_ok = 0;
}

/* ---------- whose turn ---------- */

static int slot_of(const ludport_turns *t, int at) {
    return at >= 0 && at < t->order_count ? ludport_room_find(t->room, t->order[at]) : -1;
}

int ludport_turns_whose(const ludport_turns *t) { return slot_of(t, t->at); }

int ludport_turns_mine(const ludport_turns *t) {
    int slot = ludport_turns_whose(t);
    return slot >= 0 && slot == t->room->me && !(t->move_status == LUDPORT_MOVE_SENT && t->move_number == t->number);
}

/* Away for longer than anybody waits. */
static int gone(const ludport_turns *t, int slot, ludport_ms now) {
    return slot < 0 || (t->room->players[slot].away && (t->away & 1u << slot) &&
                        ludport_ms_until(t->away_since[slot], now) >= 0 && now - t->away_since[slot] >= t->patience_ms);
}

/* The next in this order after `at`: somebody who is there, or else somebody who may come back. -1: nobody. */
static int find_next(const ludport_turns *t, const char (*order)[28], int count, int at, ludport_ms now) {
    int i, waiting = -1;
    for (i = 1; i <= count; i++) {
        int next = (at + i) % count, slot = ludport_room_find(t->room, order[next]);
        if (slot < 0) continue;
        if (!gone(t, slot, now)) return next;
        if (waiting < 0) waiting = next;
    }
    return waiting;
}

int ludport_turns_next(const ludport_turns *t) {
    return t->at < 0 || t->order_count < 1 ? -1 : slot_of(t, find_next(t, t->order, t->order_count, t->at, t->now));
}

/* Below 0 once the time is up. Only with a timer. */
static int32_t left(const ludport_turns *t, ludport_ms now) {
    if (t->has_end && t->clock->known) return ludport_ms_until(ludport_clock_time(t->clock, now), t->ends_at);
    return ludport_ms_until(now, t->ends_here);
}

int32_t ludport_turns_left(const ludport_turns *t, ludport_ms now) {
    int32_t ms;
    if (t->at < 0 || !t->turn_ms) return -1;
    ms = left(t, now);
    return ms < 0 ? 0 : ms;
}

/* ---------- the leader writes ---------- */

typedef struct {
    int at;
    int accepted;  /* this turn number ends with an accepted move */
    int same_turn; /* only the order changes */
    int new_time;
    uint32_t turn_ms;
    const char (*order)[28]; /* NULL: as it was */
    int count;
} plan;

static void settle_move(ludport_turns *t);

/* One message with the move's values, the order when it changed, and the turn. Nothing changes here when it isn't sent. */
static int say(ludport_turns *t, ludport_ms now, const plan *p, ludport_value move) {
    unsigned char buf[LUDPORT_TURNS_MOVE + LUDPORT_ROOM_PLAYERS * 32 + 96];
    ludport_values v;
    ludport_cursor at = {0};
    ludport_value value;
    char key[LUDPORT_TURNS_MOVE + 1];
    unsigned short number = p->same_turn ? t->number : after(t->number);
    unsigned accepted = p->same_turn ? t->accepted : (t->accepted << 1 | (unsigned)(p->accepted != 0)) & ((1u << REMEMBERED) - 1);
    ludport_ms ends_at = t->ends_at, ends_here = t->ends_here;
    int i, r, has_end = t->has_end;
    if (p->new_time) {
        has_end = t->clock->known;
        ends_at = (has_end ? ludport_clock_time(t->clock, now) : now) + p->turn_ms;
        ends_here = now + p->turn_ms;
    }
    ludport_values_start(&v, buf, sizeof(buf));
    while (ludport_next(move, &at, key, sizeof(key), &value)) ludport_put_value(&v, key, value);
    if (p->order) {
        ludport_put_list(&v, ORDER);
        for (i = 0; i < p->count; i++) ludport_put_text(&v, NULL, p->order[i]);
        ludport_put_end(&v);
    }
    ludport_put_object(&v, TURN);
    ludport_put_int(&v, "n", number);
    ludport_put_int(&v, "at", p->at);
    if (accepted) ludport_put_int(&v, "acc", (long)accepted);
    if (p->turn_ms && p->at >= 0) {
        ludport_put_int(&v, "ms", (long)p->turn_ms);
        if (has_end) ludport_put_int(&v, "end", (int32_t)ends_at);
    }
    ludport_put_end(&v);
    r = ludport_net_set_shared_now(t->net, &v);
    if (r != LUDPORT_SESSION_OK) return r;
    /* The server doesn't send our own change back. */
    if (p->order) {
        memcpy(t->order, p->order, (size_t)p->count * sizeof(t->order[0]));
        t->order_count = p->count;
    }
    t->order_ok = 0;
    t->number = number;
    t->accepted = accepted;
    t->at = p->at;
    t->turn_ms = p->turn_ms;
    t->has_end = (unsigned char)(has_end != 0);
    t->ends_at = ends_at;
    t->ends_here = ends_here;
    t->said = SAID_NOW;
    t->say_again = 0;
    if (!p->same_turn) t->holding = t->refusing = 0;
    settle_move(t);
    if (t->apply) t->apply(t->user, ludport_values_read(&v));
    return r;
}

static int leads(const ludport_turns *t) {
    return t->net->state(t->net->user) == LUDPORT_SESSION_ONLINE && ludport_room_i_lead(t->room);
}

int ludport_turns_begin(ludport_turns *t, ludport_ms now, uint32_t turn_ms) {
    const ludport_room *room = t->room;
    char ids[LUDPORT_ROOM_PLAYERS][28];
    plan p = {0, 0, 0, 1, 0, NULL, 0};
    int order, i;
    if (!leads(t)) return LUDPORT_TURNS_NOT_LEADER;
    for (order = 0; order < 256 && order < room->count + room->unlisted; order++)
        for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
            if (room->players[i].used && room->players[i].order == order && (!t->players || t->players & 1u << i))
                memcpy(ids[p.count++], room->players[i].id, sizeof(ids[0]));
    p.order = (const char(*)[28])ids;
    p.turn_ms = turn_ms;
    p.at = find_next(t, p.order, p.count, -1, now);
    return say(t, now, &p, nothing);
}

int ludport_turns_stop(ludport_turns *t) {
    plan p = {-1, 0, 0, 0, 0, NULL, 0};
    if (!leads(t)) return LUDPORT_TURNS_NOT_LEADER;
    return t->at < 0 ? LUDPORT_SESSION_OK : say(t, 0, &p, nothing);
}

int ludport_turns_give(ludport_turns *t, ludport_ms now, int slot) {
    plan p = {0, 0, 0, 1, 0, NULL, 0};
    if (!leads(t)) return LUDPORT_TURNS_NOT_LEADER;
    if (t->at < 0) return LUDPORT_TURNS_NOT_NOW;
    p.turn_ms = t->turn_ms;
    for (p.at = 0; p.at < t->order_count; p.at++)
        if (slot >= 0 && slot_of(t, p.at) == slot) return say(t, now, &p, nothing);
    return LUDPORT_TURNS_NOT_NOW;
}

/* ---------- moves ---------- */

static ludport_value value_of(const unsigned char *bytes, size_t n) {
    ludport_value v;
    v.p = bytes;
    v.end = bytes + n;
    return v;
}

/* The player's values must not touch the helpers' own. */
static int keys_ok(ludport_value move) {
    ludport_cursor at = {0};
    ludport_value value;
    char key[LUDPORT_TURNS_MOVE + 1];
    while (ludport_next(move, &at, key, sizeof(key), &value))
        if (key[0] == '_' || key[0] == '\0') return 0;
    return 1;
}

int ludport_turns_change(ludport_turns *t, const ludport_values *changes) {
    ludport_value value = ludport_values_read(changes);
    int r;
    if (!leads(t)) return LUDPORT_TURNS_NOT_LEADER;
    if (!value.p) return LUDPORT_SESSION_TOO_BIG;
    if (!keys_ok(value)) return LUDPORT_TURNS_BAD_KEY;
    r = ludport_net_set_shared_now(t->net, changes);
    if (r == LUDPORT_SESSION_OK && t->apply) t->apply(t->user, value); /* the server doesn't send our own change back */
    return r;
}

static void hold(ludport_turns *t, const unsigned char *bytes, size_t n, int done, unsigned char number, ludport_ms now) {
    if (t->holding && t->held_try == number) return; /* the same one again, after a dropout */
    memcpy(t->held, bytes, n);
    t->held_size = (unsigned short)n;
    t->held_done = (unsigned char)(done != 0);
    t->held_try = number;
    t->held_at = now;
    t->holding = 1;
    t->refusing = 0;
}

static void send_move(ludport_turns *t, ludport_ms now) {
    unsigned char buf[LUDPORT_TURNS_MOVE + 48];
    ludport_values v;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "n", t->move_number);
    ludport_put_int(&v, "k", t->move_try);
    if (t->move_done) ludport_put_int(&v, "done", 1);
    ludport_put_value(&v, "d", value_of(t->move, t->move_size));
    t->move_unsent = (unsigned char)(ludport_net_event(t->net, MOVE, &v) != LUDPORT_SESSION_OK);
    t->move_at = now;
}

int ludport_turns_move(ludport_turns *t, ludport_ms now, const ludport_values *move, int done) {
    ludport_value value = ludport_values_read(move);
    size_t size = value.p ? (size_t)(value.end - value.p) : 0;
    if (t->net->state(t->net->user) != LUDPORT_SESSION_ONLINE) return LUDPORT_SESSION_NOT_ONLINE;
    if (!ludport_turns_mine(t) || (t->turn_ms && left(t, now) <= 0)) return LUDPORT_TURNS_NOT_NOW;
    if (!size || size > LUDPORT_TURNS_MOVE) return LUDPORT_SESSION_TOO_BIG;
    if (!keys_ok(value)) return LUDPORT_TURNS_BAD_KEY;
    memcpy(t->move, value.p, size);
    t->move_size = (unsigned short)size;
    t->move_number = t->number;
    t->move_done = (unsigned char)(done != 0);
    t->move_status = LUDPORT_MOVE_SENT;
    t->move_try++;
    hold(t, t->move, size, done, t->move_try, now); /* when I lead, or do so before the answer comes */
    if (ludport_room_i_lead(t->room)) t->move_at = now;
    else send_move(t, now);
    return LUDPORT_SESSION_OK;
}

ludport_move_status ludport_turns_move_state(const ludport_turns *t) { return (ludport_move_status)t->move_status; }

int ludport_turns_end(ludport_turns *t, ludport_ms now) {
    unsigned char buf[8];
    ludport_values v;
    ludport_values_start(&v, buf, sizeof(buf));
    return ludport_turns_move(t, now, &v, 1);
}

/* ---------- messages ---------- */

static void on_order(ludport_turns *t, ludport_value list) {
    ludport_cursor at = {0};
    ludport_value id;
    t->order_count = 0;
    while (t->order_count < LUDPORT_ROOM_PLAYERS && ludport_next(list, &at, NULL, 0, &id))
        if (ludport_as_text(id, t->order[t->order_count], sizeof(t->order[0])) == 0) t->order_count++;
}

/* My move's turn is over: how did it end? */
static void settle_move(ludport_turns *t) {
    int back = steps(t->move_number, t->number);
    if (t->move_status != LUDPORT_MOVE_SENT || back == 0) return;
    if (back < 0) back += 65535; /* the numbers went round */
    t->move_status = (unsigned char)(back >= 1 && back <= REMEMBERED && t->accepted >> (back - 1) & 1 ? LUDPORT_MOVE_ACCEPTED : LUDPORT_MOVE_LATE);
}

/* 0: this crossed what I, the leader, said a moment ago, and doesn't count. */
static int on_turn(ludport_turns *t, ludport_value turn, int found, ludport_ms now) {
    long number, at, accepted = 0, ms = 0, end;
    if (ludport_as_int(ludport_get(turn, "n"), &number) != 0 || number < 1 || number > 65535) return 1;
    if (ludport_as_int(ludport_get(turn, "at"), &at) != 0 || at < 0 || at >= LUDPORT_ROOM_PLAYERS) at = -1;
    if (ludport_as_int(ludport_get(turn, "acc"), &accepted) != 0 || accepted < 0) accepted = 0;
    if (ludport_as_int(ludport_get(turn, "ms"), &ms) != 0 || ms < 0) ms = 0;
    if (number == t->number && at == t->at && (unsigned)accepted == t->accepted) return 1; /* known: my own, or once more */
    if (!found && t->said && ludport_room_i_lead(t->room)) {
        /* Mine counts, with a number above both, so that everybody sees it is the newest. */
        if (steps(t->number, (unsigned short)number) > 0) {
            t->number = (unsigned short)number;
            t->accepted = (unsigned)accepted;
        }
        t->say_again = 1;
        return 0;
    }
    if (number != t->number) t->holding = t->refusing = 0;
    t->has_end = (unsigned char)(ludport_as_int(ludport_get(turn, "end"), &end) == 0);
    if (t->has_end) t->ends_at = (ludport_ms)(int32_t)end;
    if (number != t->number) t->ends_here = now + (ludport_ms)ms;
    t->number = (unsigned short)number;
    t->accepted = (unsigned)accepted;
    t->turn_ms = (uint32_t)ms;
    t->at = (int)at;
    settle_move(t);
    return 1;
}

static void on_move(ludport_turns *t, const ludport_message *m, ludport_ms now) {
    ludport_value move = ludport_get(m->data, "d");
    size_t size = move.p ? (size_t)(move.end - move.p) : 0;
    long number, k = 0, done = 0;
    int whose = ludport_turns_whose(t);
    if (ludport_as_int(ludport_get(m->data, "n"), &number) != 0 || number != t->number) return; /* late: the mover knows by now */
    if (whose < 0 || whose != ludport_room_find(t->room, m->from)) return;
    if (!size || size > LUDPORT_TURNS_MOVE || !keys_ok(move)) return;
    ludport_as_int(ludport_get(m->data, "done"), &done);
    ludport_as_int(ludport_get(m->data, "k"), &k);
    hold(t, move.p, size, done == 1, (unsigned char)k, now);
}

void ludport_turns_on_message(ludport_turns *t, const ludport_message *m, ludport_ms now) {
    int welcome = strcmp(m->type, "welcome") == 0;
    ludport_value turn, order;
    int before;
    t->now = now;
    t->away &= ~(t->room->fresh | t->room->left);
    if (strcmp(m->type, "msg") == 0) {
        long number, k;
        if (strcmp(m->name, MOVE) == 0) {
            on_move(t, m, now);
        } else if (strcmp(m->name, NO) == 0 && ludport_as_int(ludport_get(m->data, "n"), &number) == 0 && number == t->number &&
                   ludport_as_int(ludport_get(m->data, "k"), &k) == 0) {
            if (t->holding && t->held_try == (unsigned char)k) t->holding = t->refusing = 0;
            if (t->move_status == LUDPORT_MOVE_SENT && t->move_number == t->number && t->move_try == (unsigned char)k)
                t->move_status = LUDPORT_MOVE_REFUSED;
        }
        return;
    }
    if (welcome) {
        t->said = t->say_again = t->led = t->holding = t->refusing = 0;
        if (!t->room->same_seat) {
            if (t->move_status == LUDPORT_MOVE_SENT) t->move_status = LUDPORT_MOVE_LATE;
            t->number = 0;
            t->accepted = 0;
            t->at = -1;
            t->order_count = 0;
        } else if (t->move_status == LUDPORT_MOVE_SENT) {
            t->move_unsent = 1;
        }
    } else if (strcmp(m->type, "state") != 0) {
        return;
    }
    if (welcome && t->apply) t->apply(t->user, nothing); /* also what I wrote myself when it never reached the server */
    if (!m->shared.p) return;
    turn = ludport_get(m->shared, TURN);
    order = ludport_get(m->shared, ORDER);
    t->order_ok = 0;
    before = ludport_turns_whose(t);
    if ((!turn.p || on_turn(t, turn, welcome || !t->number, now)) && order.p) on_order(t, order);
    if (ludport_turns_whose(t) != before) {
        /* After a change of leader the same number can be another player's turn. */
        t->holding = t->refusing = 0;
        if (t->move_status == LUDPORT_MOVE_SENT && t->move_number == t->number && ludport_turns_whose(t) != t->room->me)
            t->move_status = LUDPORT_MOVE_LATE;
    }
    if (t->apply && ludport_count(m->shared)) t->apply(t->user, m->shared);
}

/* ---------- every frame ---------- */

/* Takes who left out of the order, and adds who came. Returns 1 when it changed: then *p says it. */
static int new_order(const ludport_turns *t, char (*order)[28], plan *p, ludport_ms now) {
    int n = 0, i, k, changed = 0, current = -1, before = -1;
    for (i = 0; i < t->order_count; i++) {
        if (slot_of(t, i) < 0) {
            changed = 1;
            continue;
        }
        if (i == t->at) current = n;
        if (i < t->at) before = n;
        memcpy(order[n++], t->order[i], sizeof(order[0]));
    }
    if (t->newcomers)
        for (k = 0; k < t->room->count + t->room->unlisted && n < LUDPORT_ROOM_PLAYERS; k++)
            for (i = 0; i < LUDPORT_ROOM_PLAYERS && n < LUDPORT_ROOM_PLAYERS; i++) {
                const ludport_room_player *player = &t->room->players[i];
                int known = 0, j;
                if (!player->used || player->order != k) continue;
                for (j = 0; j < n; j++) known |= strcmp(order[j], player->id) == 0;
                if (known) continue;
                memcpy(order[n++], player->id, sizeof(order[0]));
                changed = 1;
            }
    if (!changed && current >= 0) return 0;
    p->order = (const char(*)[28])order;
    p->count = n;
    p->same_turn = current >= 0;
    p->new_time = current < 0;
    p->at = current >= 0 ? current : find_next(t, p->order, n, before, now);
    return 1;
}

/* The move in `held`: into the shared state, or back to the player. */
static void decide_move(ludport_turns *t, plan *p, int whose, ludport_ms now) {
    ludport_value move = value_of(t->held, t->held_size);
    if (t->refusing || (t->allowed && !t->allowed(t->user, whose, move))) {
        unsigned char buf[24];
        ludport_values v;
        t->refusing = 1;
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_int(&v, "n", t->number);
        ludport_put_int(&v, "k", t->held_try);
        if (whose != t->room->me && ludport_net_event(t->net, NO, &v) != LUDPORT_SESSION_OK) return; /* next frame */
        t->holding = t->refusing = 0;
        if (whose == t->room->me) t->move_status = LUDPORT_MOVE_REFUSED;
        return;
    }
    p->accepted = 1;
    p->new_time = t->held_done;
    p->at = t->held_done ? find_next(t, t->order, t->order_count, t->at, now) : t->at;
    say(t, now, p, move); /* when the queue is full: next frame */
}

static void lead(ludport_turns *t, ludport_ms now) {
    char order[LUDPORT_ROOM_PLAYERS][28];
    plan p = {0, 0, 0, 1, 0, NULL, 0};
    int whose = ludport_turns_whose(t);
    p.turn_ms = t->turn_ms;
    if (t->say_again) {
        p.at = t->at;
        p.new_time = 0;
        p.order = (const char(*)[28])t->order;
        p.count = t->order_count;
        say(t, now, &p, nothing);
        return;
    }
    if (t->at < 0 || ludport_ms_until(t->leads_since, now) < LUDPORT_TURNS_SETTLE_MS) return;
    if (!t->order_ok || t->room_seen != t->room->changes) {
        if (new_order(t, order, &p, now)) {
            say(t, now, &p, nothing);
            return;
        }
        t->order_ok = 1;
        t->room_seen = t->room->changes;
    }
    if (t->holding) {
        /* It counts when it arrived in time, however long it waited here. */
        if (!t->turn_ms || left(t, now) + ludport_ms_until(t->held_at, now) >= -LUDPORT_TURNS_GRACE_MS) {
            decide_move(t, &p, whose, now);
            return;
        }
        t->holding = t->refusing = 0;
    }
    if (t->turn_ms && left(t, now) < -LUDPORT_TURNS_GRACE_MS) {
        p.at = find_next(t, t->order, t->order_count, t->at, now);
        say(t, now, &p, nothing);
    } else if (gone(t, whose, now)) {
        p.at = find_next(t, t->order, t->order_count, t->at, now);
        if (p.at != t->at && !gone(t, slot_of(t, p.at), now)) say(t, now, &p, nothing);
    }
}

void ludport_turns_update(ludport_turns *t, ludport_ms now) {
    int i;
    t->now = now;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++) {
        if (!t->room->players[i].used || !t->room->players[i].away) {
            t->away &= ~(1u << i);
        } else if (!(t->away & 1u << i)) {
            t->away |= 1u << i;
            t->away_since[i] = now;
        }
    }
    if (t->net->state(t->net->user) != LUDPORT_SESSION_ONLINE) return;
    if (!ludport_room_i_lead(t->room)) {
        t->led = t->say_again = 0;
    } else if (!t->led) {
        t->led = 1;
        t->leads_since = now;
    }
    if (t->said == SAID_NOW) {
        t->said = SAID_LATELY;
        t->said_at = now;
    } else if (t->said && ludport_ms_until(t->said_at, now) > CROSS_MS) {
        t->said = 0;
    }
    if (t->move_status == LUDPORT_MOVE_SENT && t->move_number == t->number) {
        if (t->room->leader != t->leader_seen) t->move_unsent = 1;
        if (t->led) hold(t, t->move, t->move_size, t->move_done, t->move_try, now);
        else if (t->move_unsent || ludport_ms_until(t->move_at, now) >= AGAIN_MS) send_move(t, now);
    }
    t->leader_seen = t->room->leader;
    if (t->led) lead(t, now);
}

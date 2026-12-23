#include "ludport_lobby.h"

#include <string.h>
#include <time.h>

#define ROUND "_round" /* shared, by the leader: {"n": number, "on": 1 from the start on, "min": players it needs} */
#define READY "_ready" /* a player's own: the round they are ready for, 0 for none */
#define PLAYS "_plays" /* a player's own: the round they play */

#define LIST_AGAIN_MS 2000
#define EMPTY_MS 3000 /* after the start: time for everybody's "I play" to arrive, before nobody plays */

#define CROSS_MS 3000 /* another player's word this soon after the leader's can have crossed it */

enum { SAID_NOW = 1, SAID_LATELY };
enum { STEP_OUTSIDE = 0, STEP_LISTING, STEP_JOINING, STEP_IN, STEP_PROBLEM };
enum { ASKED_QUICK = 1, ASKED_CODE, ASKED_NEW }; /* how the player asked for a room */
enum { SEND_READY = 1, SEND_PLAYS = 2 };

static unsigned short after(unsigned short round) { return round == 65535 ? 1 : (unsigned short)(round + 1); }

void ludport_lobby_init(ludport_lobby *l, ludport_room *r, ludport_clock *c, const ludport_net *net) {
    memset(l, 0, sizeof(*l));
    l->room = r;
    l->clock = c;
    l->net = net;
    l->round = 1;
    l->random = ((unsigned)time(NULL) * 2654435761u) ^ (unsigned)ludport_now();
}

/* ---------- into a room ---------- */

static int go(ludport_lobby *l, const char *room, int another_if_full, int open_new, int asked) {
    ludport_net_join join;
    int r;
    memset(&join, 0, sizeof(join));
    join.room = room;
    join.format = l->room->format;
    join.another_if_full = another_if_full;
    join.open_new = open_new;
    if (l->net->state(l->net->user) != LUDPORT_SESSION_OFF) l->net->stop(l->net->user);
    if (l->list == LUDPORT_LIST_ASKING) l->list = LUDPORT_LIST_NONE;
    l->too_old = 0;
    if (!room || strcmp(room, l->room->code) != 0) l->wanted_ready = 0;
    r = l->net->start(l->net->user, &join);
    l->step = r == LUDPORT_SESSION_OK ? STEP_JOINING : STEP_OUTSIDE;
    l->asked = (unsigned char)asked;
    l->joins_seen = l->room->joins;
    return r;
}

int ludport_lobby_quick(ludport_lobby *l) { return go(l, NULL, 0, 0, ASKED_QUICK); }

int ludport_lobby_join_listed(ludport_lobby *l, int index) {
    if (index < 0 || index >= l->room_count) return LUDPORT_LOBBY_BAD_CODE;
    memcpy(l->wanted, l->rooms[index].code, sizeof(l->wanted));
    return go(l, l->wanted, 1, 0, ASKED_QUICK);
}

int ludport_lobby_join(ludport_lobby *l, const char *code) {
    char clean[sizeof(l->wanted)];
    size_t n = 0;
    for (; code && *code; code++) {
        char ch = *code;
        if (ch == ' ') continue;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') || n + 1 >= sizeof(clean))
            return LUDPORT_LOBBY_BAD_CODE;
        clean[n++] = ch;
    }
    if (n == 0) return LUDPORT_LOBBY_BAD_CODE;
    clean[n] = '\0';
    memcpy(l->wanted, clean, n + 1);
    return go(l, l->wanted, 0, 0, ASKED_CODE);
}

int ludport_lobby_create(ludport_lobby *l, int open) {
    static const char letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; /* 32, without the ones that look alike */
    int i;
    if (open) return go(l, NULL, 0, 1, ASKED_QUICK);
    l->random ^= (unsigned)ludport_now();
    for (i = 0; i < 6; i++) {
        l->random = l->random * 1103515245u + 12345u;
        l->wanted[i] = letters[(l->random >> 16) & 31];
    }
    l->wanted[i] = '\0';
    return go(l, l->wanted, 0, 0, ASKED_NEW);
}

void ludport_lobby_leave(ludport_lobby *l) {
    if (l->net->state(l->net->user) != LUDPORT_SESSION_OFF) l->net->stop(l->net->user);
    if (l->list == LUDPORT_LIST_ASKING) l->list = LUDPORT_LIST_NONE;
    l->step = STEP_OUTSIDE;
}

/* ---------- the list ---------- */

int ludport_lobby_list(ludport_lobby *l) {
    ludport_net_join join;
    ludport_ms now = ludport_now();
    int r;
    if (l->step == STEP_JOINING || l->step == STEP_IN) return LUDPORT_SESSION_RUNNING;
    if (l->step == STEP_LISTING) return LUDPORT_SESSION_OK;
    if (l->list != LUDPORT_LIST_NONE && ludport_ms_until(l->listed_at, now) < LIST_AGAIN_MS) return LUDPORT_SESSION_OK;
    memset(&join, 0, sizeof(join));
    join.format = l->room->format;
    join.list_only = 1;
    if (l->net->state(l->net->user) != LUDPORT_SESSION_OFF) l->net->stop(l->net->user);
    r = l->net->start(l->net->user, &join);
    if (r != LUDPORT_SESSION_OK) return r;
    l->step = STEP_LISTING;
    l->list = LUDPORT_LIST_ASKING;
    l->list_due = 0;
    l->listed_at = now;
    return r;
}

static unsigned short small_number(ludport_value v) {
    long n;
    return ludport_as_int(v, &n) == 0 && n > 0 && n < 65536 ? (unsigned short)n : 0;
}

/* {"CODE": {"players", "maxPlayers", "region": "us", "format"}}: the best first, as the server sorted them.
 * regions: {"us": "USA"}. */
static void on_rooms(ludport_lobby *l, ludport_value rooms, ludport_value regions) {
    ludport_cursor at = {0};
    ludport_value value;
    char code[sizeof(l->rooms[0].code)], region[24];
    l->room_count = l->older_rooms = l->newer_rooms = 0;
    while (ludport_next(rooms, &at, code, sizeof(code), &value)) {
        int format = small_number(ludport_get(value, "format"));
        ludport_lobby_room *to;
        if (format != l->room->format) {
            if (format < l->room->format) l->older_rooms++;
            else l->newer_rooms++;
            continue;
        }
        if (l->room_count == LUDPORT_LOBBY_ROOMS || !code[0]) continue;
        to = &l->rooms[l->room_count++];
        memset(to, 0, sizeof(*to));
        strcpy(to->code, code);
        to->players = small_number(ludport_get(value, "players"));
        to->seats = small_number(ludport_get(value, "maxPlayers"));
        if (ludport_as_text(ludport_get(value, "region"), region, sizeof(region)) != 0 ||
            ludport_as_text(ludport_get(regions, region), to->region, sizeof(to->region)) != 0)
            to->region[0] = '\0';
    }
    l->list = LUDPORT_LIST_READY;
}

/* ---------- what the room says about the round ---------- */

static int may_lead(const ludport_lobby *l) { return l->step == STEP_IN && ludport_room_i_lead(l->room); }

static int here(const ludport_lobby *l, int slot) {
    return slot >= 0 && slot < LUDPORT_ROOM_PLAYERS && l->room->players[slot].used;
}

/* found: it was set before I came, so its start may be long ago. */
static void on_round(ludport_lobby *l, ludport_value value, int found) {
    unsigned short round = small_number(ludport_get(value, "n"));
    int on = small_number(ludport_get(value, "on")) != 0;
    if (!round) return;
    l->seen = 1;
    if (!found && l->said && may_lead(l) && (round != l->round || on != l->on || small_number(ludport_get(value, "min")) != l->min_players)) {
        /* This crossed what I, the leader, said a moment ago. Mine counts, and saying it again makes sure of that. */
        l->say_again = 1;
        return;
    }
    l->min_players = small_number(ludport_get(value, "min"));
    if (round == l->round && on == l->on) return;
    if (round != l->round || !on) l->decided = 0;
    l->round = round;
    l->on = (unsigned char)on;
    l->found_on = (unsigned char)(on && found);
    l->stop_round = 0;
}

static void on_player(ludport_lobby *l, const ludport_player *p) {
    ludport_value ready = ludport_get(p->state, READY), plays = ludport_get(p->state, PLAYS);
    int slot;
    if (!ready.p && !plays.p) return; /* nearly always: they only moved */
    slot = ludport_room_find(l->room, p->id);
    if (slot < 0 || slot == l->room->me) return;
    if (ready.p) {
        unsigned short was = l->ready_for[slot];
        l->ready_for[slot] = small_number(ready);
        if (l->on && was == l->round && l->ready_for[slot] != l->round) l->stop_round = l->round;
    }
    if (plays.p) l->plays[slot] = small_number(plays);
}

void ludport_lobby_on_message(ludport_lobby *l, const ludport_message *m, ludport_ms now) {
    int welcome = strcmp(m->type, "welcome") == 0, i;
    ludport_value round;
    (void)now;
    if (strcmp(m->type, "rooms") == 0) {
        if (l->step == STEP_LISTING) on_rooms(l, ludport_get(m->data, "rooms"), ludport_get(m->data, "regions"));
        return;
    }
    for (i = 0; i < LUDPORT_ROOM_PLAYERS && (l->room->left | l->room->fresh); i++)
        if ((l->room->left | l->room->fresh) & 1u << i) l->ready_for[i] = l->plays[i] = 0;
    if (welcome) {
        l->seen = l->said = l->say_again = 0;
        if (!l->room->same_seat && here(l, l->room->me)) {
            /* A new player. "Ready" was about me, not about the seat, so it is said again. Playing was about the seat. */
            l->unsent = l->wanted_ready ? SEND_READY : 0;
            l->ready_for[l->room->me] = l->wanted_ready;
            l->plays[l->room->me] = 0;
            l->decided = 0;
        } else if (l->room->same_seat) {
            l->unsent = SEND_READY | SEND_PLAYS; /* what was on its way when the connection broke is lost */
        }
    } else if (strcmp(m->type, "state") != 0) {
        return;
    }
    round = ludport_get(m->shared, ROUND);
    if (round.p) on_round(l, round, welcome || (!l->seen && strcmp(m->from, "server") == 0));
    else if (welcome) {
        l->round = 1; /* nobody has said anything here yet, or it follows in a moment */
        l->on = 0;
        l->min_players = 0;
    }
    {
        ludport_player p = {0};
        while (ludport_next_player(m, &p)) on_player(l, &p);
    }
}

/* ---------- ready ---------- */

/* Sends what this player's state should say. Kept until the session takes it. */
static int send_mine(ludport_lobby *l) {
    unsigned char buf[40];
    ludport_values v;
    int r, me = l->room->me;
    if (!l->unsent || !here(l, me)) return LUDPORT_SESSION_OK;
    ludport_values_start(&v, buf, sizeof(buf));
    if (l->unsent & SEND_READY) ludport_put_int(&v, READY, l->ready_for[me]);
    if (l->unsent & SEND_PLAYS) ludport_put_int(&v, PLAYS, l->plays[me]);
    r = ludport_net_set_me(l->net, &v);
    if (r == LUDPORT_SESSION_OK) l->unsent = 0;
    return r;
}

int ludport_lobby_ready(ludport_lobby *l, int ready) {
    int me = l->room->me;
    unsigned short value = ready ? l->round : 0;
    if (l->step != STEP_IN || !here(l, me)) return LUDPORT_SESSION_NOT_ONLINE;
    if (l->ready_for[me] == value) return LUDPORT_SESSION_OK;
    if (l->on && l->ready_for[me] == l->round) l->stop_round = l->round;
    l->ready_for[me] = l->wanted_ready = value;
    l->unsent |= SEND_READY;
    send_mine(l); /* or with the next update */
    return LUDPORT_SESSION_OK;
}

int ludport_lobby_is_ready(const ludport_lobby *l, int slot) { return here(l, slot) && l->ready_for[slot] == l->round; }

static int present(const ludport_lobby *l) {
    int i, n = 0;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++) n += l->room->players[i].used && !l->room->players[i].away;
    return n;
}

int ludport_lobby_all_ready(const ludport_lobby *l, int min_players) {
    int i;
    if (l->step != STEP_IN || l->on || present(l) < min_players || present(l) == 0) return 0;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (l->room->players[i].used && !l->room->players[i].away && l->ready_for[i] != l->round) return 0;
    return 1;
}

int ludport_lobby_plays(const ludport_lobby *l, int slot) { return l->on && here(l, slot) && l->plays[slot] == l->round; }

uint32_t ludport_lobby_players(const ludport_lobby *l) {
    uint32_t places = 0;
    int i;
    for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
        if (ludport_lobby_plays(l, i)) places |= 1u << i;
    return places;
}

/* ---------- the leader ---------- */

static int say_round(ludport_lobby *l, unsigned short round, int on, int min_players) {
    unsigned char buf[48];
    ludport_values v;
    int r;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_object(&v, ROUND);
    ludport_put_int(&v, "n", round);
    ludport_put_int(&v, "on", on);
    ludport_put_int(&v, "min", min_players);
    ludport_put_end(&v);
    r = ludport_net_set_shared_now(l->net, &v);
    if (r != LUDPORT_SESSION_OK) return r;
    /* The server doesn't send our own change back. */
    if (round != l->round || !on) l->decided = 0;
    l->round = round;
    l->on = (unsigned char)on;
    l->min_players = (unsigned short)min_players;
    l->found_on = 0;
    l->seen = 1;
    l->stop_round = 0;
    l->said = SAID_NOW;
    l->say_again = 0;
    return r;
}

int ludport_lobby_start(ludport_lobby *l, ludport_ms now, int ms, int min_players) {
    int r;
    if (!may_lead(l)) return LUDPORT_LOBBY_NOT_LEADER;
    if (l->on) return LUDPORT_SESSION_OK;
    if (min_players < 1) min_players = 1;
    /* The start first: a start nobody has announced a round for does nothing. */
    r = ludport_clock_start_in(l->clock, now, ms);
    if (r == LUDPORT_SESSION_OK) r = say_round(l, l->round, 1, min_players);
    return r;
}

int ludport_lobby_cancel(ludport_lobby *l) {
    if (!may_lead(l)) return LUDPORT_LOBBY_NOT_LEADER;
    return l->on ? say_round(l, after(l->round), 0, 0) : LUDPORT_SESSION_OK;
}

int ludport_lobby_finish(ludport_lobby *l) { return ludport_lobby_cancel(l); }

/* ---------- every frame ---------- */

/* Do I play the round that is on? */
static void decide(ludport_lobby *l, ludport_ms now) {
    int32_t left;
    int me = l->room->me;
    if (!l->on || l->decided || !here(l, me)) return;
    if (l->plays[me] == l->round) {
        l->decided = 1;
        return;
    }
    if (l->found_on) {
        if (!ludport_clock_start_left(l->clock, now, &left)) return; /* the clock knows in a moment */
        if (left <= 0) {
            l->decided = 1; /* too late: watching */
            return;
        }
    }
    l->decided = 1;
    l->plays[me] = l->round;
    l->unsent |= SEND_PLAYS;
}

static void lead(ludport_lobby *l, ludport_ms now) {
    int32_t left;
    if (!l->on || !ludport_clock_start_left(l->clock, now, &left)) return;
    if (left > 0) {
        /* The same round again: who is ready stays ready. */
        if (l->stop_round == l->round || present(l) < l->min_players) say_round(l, l->round, 0, 0);
    } else if (left < -EMPTY_MS && ludport_lobby_players(l) == 0) {
        say_round(l, after(l->round), 0, 0);
    }
}

void ludport_lobby_update(ludport_lobby *l, ludport_ms now) {
    int state = l->net->state(l->net->user), ended = state == LUDPORT_SESSION_FULL || state == LUDPORT_SESSION_FAILED;
    switch (l->step) {
        case STEP_LISTING:
            if (state != LUDPORT_SESSION_OFF && !ended) return;
            /* The list can have arrived just after this frame's messages were read: it comes with the next one. */
            if (l->list != LUDPORT_LIST_READY && !ended && !l->list_due) {
                l->list_due = 1;
                return;
            }
            if (l->list != LUDPORT_LIST_READY) l->list = LUDPORT_LIST_FAILED;
            l->step = STEP_OUTSIDE;
            return;
        case STEP_JOINING:
            if (ended) l->step = STEP_PROBLEM;
            if (state != LUDPORT_SESSION_ONLINE || l->room->joins == l->joins_seen) return;
            if (l->asked == ASKED_NEW && l->room->count > 1) { /* this code was taken: another one */
                ludport_lobby_create(l, 0);
                return;
            }
            if (l->asked == ASKED_QUICK && l->room->format && !ludport_room_same_format(l->room)) {
                l->net->stop(l->net->user);
                l->too_old = 1;
                l->step = STEP_PROBLEM;
                return;
            }
            l->step = STEP_IN;
            break;
        case STEP_IN:
            if (ended) l->step = STEP_PROBLEM;
            if (state != LUDPORT_SESSION_ONLINE) return;
            break;
        default:
            return;
    }
    if (l->said == SAID_NOW) {
        l->said = SAID_LATELY;
        l->said_at = now;
    } else if (l->said && ludport_ms_until(l->said_at, now) > CROSS_MS) {
        l->said = 0;
    }
    if (l->say_again) say_round(l, l->round, l->on, l->min_players);
    if (may_lead(l)) lead(l, now);
    decide(l, now);
    send_mine(l);
}

ludport_lobby_status ludport_lobby_state(const ludport_lobby *l, ludport_ms now) {
    int32_t left;
    int state = l->net->state(l->net->user);
    if (l->step == STEP_JOINING || l->step == STEP_IN) {
        if (state == LUDPORT_SESSION_WAITING) return LUDPORT_LOBBY_IN_LINE;
        if (state == LUDPORT_SESSION_YOUR_TURN) return LUDPORT_LOBBY_YOUR_TURN;
    }
    if (l->step == STEP_JOINING) return LUDPORT_LOBBY_JOINING;
    if (l->step == STEP_PROBLEM) return LUDPORT_LOBBY_PROBLEM;
    if (l->step != STEP_IN) return LUDPORT_LOBBY_OUTSIDE;
    if (state != LUDPORT_SESSION_ONLINE) return LUDPORT_LOBBY_RETURNING;
    if (!l->on) return LUDPORT_LOBBY_WAITING;
    if (ludport_clock_start_left(l->clock, now, &left) && left > 0) return LUDPORT_LOBBY_COUNTDOWN;
    return ludport_lobby_plays(l, l->room->me) ? LUDPORT_LOBBY_PLAYING : LUDPORT_LOBBY_WATCHING;
}

const char *ludport_lobby_problem_code(const ludport_lobby *l) {
    if (l->step != STEP_PROBLEM) return "";
    return l->too_old ? "SERVER_TOO_OLD" : l->net->problem_code(l->net->user);
}

const char *ludport_lobby_problem(const ludport_lobby *l) {
    if (l->step != STEP_PROBLEM) return "";
    return l->too_old ? "This game server is too old to find other players for this version of the game." : l->net->problem(l->net->user);
}

const char *ludport_lobby_fix(const ludport_lobby *l) {
    if (l->step != STEP_PROBLEM) return "";
    return l->too_old ? "Join a friend with a room code, or try again later." : l->net->fix(l->net->user);
}

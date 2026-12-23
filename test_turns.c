/* Host test for ludport_turns: up to eight devices play a game with cells to fill, with delay, uneven delay, stalls,
 * dropouts, late and forbidden moves, and a leader who leaves at the worst moment (run with: make test). */
#include "test_net.h"

#include "ludport_turns.h"

#define CELLS 12
#define MOVES 20000

typedef struct {
    ludport_room room;
    ludport_clock clock;
    ludport_turns turns;
    long board[CELLS];
    int moves[MOVES / 32 + 1]; /* bits: the moves this board has seen */
    int restarts;                      /* it has seen only what came after */
    int mine_restarts;
    long mine;                         /* the move whose answer I wait for */
} device;

static device d[NET_PLAYERS];
static long next_move;
static unsigned char outcome[MOVES]; /* what the mover was told */

static ludport_ms clock_of(int i) { return sim_clock(&sim.p[i]); }
static int saw(int i, long move) { return d[i].moves[move / 32] >> (move % 32) & 1; }

static void apply(void *user, ludport_value changes) {
    device *me = (device *)user;
    char key[16];
    int c;
    if (!changes.p) {
        memset(me->board, 0, sizeof(me->board));
        memset(me->moves, 0, sizeof(me->moves));
        me->restarts++;
        return;
    }
    for (c = 0; c < CELLS; c++) {
        long move;
        snprintf(key, sizeof(key), "c%d", c);
        if (ludport_is_null(ludport_get(changes, key))) me->board[c] = 0;
        if (ludport_as_int(ludport_get(changes, key), &move) != 0 || move < 1 || move >= MOVES) continue;
        me->board[c] = move;
        me->moves[move / 32] |= (int)(1u << (move % 32));
    }
}

/* Every fifth move is against the rules. */
static int allowed(void *user, int slot, ludport_value move) {
    long value = 1;
    char key[16];
    int c;
    (void)user;
    CHECK(slot >= 0);
    for (c = 0; c < CELLS; c++) {
        snprintf(key, sizeof(key), "c%d", c);
        ludport_as_int(ludport_get(move, key), &value);
    }
    return value % 5 != 0;
}

static void on_message(const ludport_message *m, void *user) {
    device *me = (device *)user;
    int i = (int)(me - d);
    ludport_room_on_message(&me->room, m);
    ludport_clock_on_message(&me->clock, m, clock_of(i));
    ludport_turns_on_message(&me->turns, m, clock_of(i));
}

static void begin(int players, int delay, int uneven, int stall_every, int stall) {
    int i;
    sim_start(delay, uneven, stall_every, stall);
    memset(outcome, 0, sizeof(outcome));
    next_move = 1;
    for (i = 0; i < NET_PLAYERS; i++) {
        memset(&d[i], 0, sizeof(d[i]));
        sim.p[i].skew = net_random();
        sim.p[i].on_message = on_message;
        sim.p[i].user = &d[i];
        ludport_room_init(&d[i].room, 0);
        ludport_clock_init(&d[i].clock, &sim.p[i].net);
        ludport_turns_init(&d[i].turns, &d[i].room, &d[i].clock, &sim.p[i].net);
        ludport_turns_rules(&d[i].turns, allowed, apply, &d[i]);
        if (i < players) sim_join(&sim.p[i], 0);
    }
}

/* What the mover was told, once there is an answer. */
static void answers(int i) {
    ludport_move_status s = ludport_turns_move_state(&d[i].turns);
    if (!d[i].mine || s == LUDPORT_MOVE_SENT) return;
    outcome[d[i].mine] = (unsigned char)s;
    if (s == LUDPORT_MOVE_ACCEPTED && d[i].restarts == d[i].mine_restarts) CHECK(saw(i, d[i].mine)); /* or a newer one is there */
    d[i].mine = 0;
}

static void run(int ms) {
    int i;
    for (; ms > 0; ms -= 16) {
        sim_step(16);
        for (i = 0; i < NET_PLAYERS; i++) {
            ludport_clock_update(&d[i].clock, clock_of(i));
            ludport_turns_update(&d[i].turns, clock_of(i));
            answers(i);
        }
    }
}

static int play_move(int i, long number, int done) {
    unsigned char buf[32];
    ludport_values v;
    char key[16];
    int r;
    snprintf(key, sizeof(key), "c%d", (int)(net_random() % CELLS));
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, key, number);
    answers(i);
    r = ludport_turns_move(&d[i].turns, clock_of(i), &v, done);
    if (r == LUDPORT_SESSION_OK) d[i].mine = number, d[i].mine_restarts = d[i].restarts;
    return r;
}
static long legal(void) {
    if (next_move % 5 == 0) next_move++;
    return next_move++;
}
static long illegal(void) {
    while (next_move % 5) next_move++;
    return next_move++;
}

/* The leader changes a square itself; number 0 clears it. */
static int change(int i, int cell, long number) {
    unsigned char buf[32];
    ludport_values v;
    char key[16];
    snprintf(key, sizeof(key), "c%d", cell);
    ludport_values_start(&v, buf, sizeof(buf));
    if (number) ludport_put_int(&v, key, number);
    else ludport_put_null(&v, key);
    return ludport_turns_change(&d[i].turns, &v);
}

/* The device whose turn it is, as seen by device i. */
static int current(int i) {
    int slot = ludport_turns_whose(&d[i].turns), k;
    for (k = 0; k < NET_PLAYERS && slot >= 0; k++)
        if (strcmp(sim.p[k].id, d[i].room.players[slot].id) == 0) return k;
    return -1;
}
static int leader(void) {
    int i;
    for (i = 0; i < NET_PLAYERS; i++)
        if (sim.p[i].online && ludport_room_i_lead(&d[i].room)) return i;
    return -1;
}

/* A turn that just ended needs a moment to reach everybody, and so does the server's correction after the leader changed. */
static void calm(void) {
    int waited, i, c, same = 0;
    char key[16];
    for (waited = 0; waited < 2000 && !same; waited += 16) {
        const char *turn = state_get(&sim.shared, "_turn");
        int number = turn && strncmp(turn, "{\"n\":", 5) == 0 ? atoi(turn + 5) : 0;
        same = 1;
        for (i = 0; i < NET_PLAYERS; i++) {
            if (!sim.p[i].online) continue;
            if (d[i].turns.number != number) same = 0;
            for (c = 0; c < CELLS; c++) {
                const char *stored;
                snprintf(key, sizeof(key), "c%d", c);
                stored = state_get(&sim.shared, key);
                if (d[i].board[c] != (stored ? atol(stored) : 0)) same = 0;
            }
        }
        if (!same) run(16);
    }
}

/* Everybody sees the same board and the same turn, and it is what the server has. */
static void agree(void) {
    int i, c, first = -1;
    char key[16];
    calm();
    for (i = 0; i < NET_PLAYERS; i++) {
        if (!sim.p[i].online) continue;
        if (first < 0) first = i;
        CHECK(d[i].turns.number == d[first].turns.number && current(i) == current(first));
        CHECK(d[i].turns.order_count == d[first].turns.order_count);
        CHECK(memcmp(d[i].turns.order, d[first].turns.order, (size_t)d[i].turns.order_count * 28) == 0);
        for (c = 0; c < CELLS; c++) {
            const char *stored;
            snprintf(key, sizeof(key), "c%d", c);
            stored = state_get(&sim.shared, key);
            CHECK(d[i].board[c] == (stored ? atol(stored) : 0));
        }
    }
}
/* No move that its player was told is late or refused is on any board; every accepted one was on everybody's. */
static void honest(int players) {
    long m;
    int i;
    for (m = 1; m < next_move; m++) {
        for (i = 0; i < players; i++) {
            if (outcome[m] == LUDPORT_MOVE_LATE || outcome[m] == LUDPORT_MOVE_REFUSED) CHECK(!saw(i, m));
            if (outcome[m] == LUDPORT_MOVE_ACCEPTED) CHECK(saw(i, m) || !sim.p[i].online || d[i].restarts > 1);
        }
        if (m % 5 == 0) CHECK(outcome[m] != LUDPORT_MOVE_ACCEPTED);
    }
}

/* ---------- the tests ---------- */

static void in_order(int players, int delay, int uneven, int stall_every, int stall) {
    int i, turn, last = -1;
    begin(players, delay, uneven, stall_every, stall);
    run(2500);
    CHECK(ludport_turns_begin(&d[1].turns, clock_of(1), 0) == LUDPORT_TURNS_NOT_LEADER);
    CHECK(ludport_turns_begin(&d[0].turns, clock_of(0), 0) == LUDPORT_SESSION_OK);
    run(1200 + stall);
    agree();
    for (turn = 0; turn < players * 3; turn++) {
        int now = current(0), other = (now + 1) % players;
        CHECK(now == (last + 1) % players);
        if (now < 0) return;
        last = now;
        for (i = 0; i < players; i++) CHECK(ludport_turns_mine(&d[i].turns) == (i == now) && ludport_turns_left(&d[i].turns, clock_of(i)) == -1);
        CHECK(ludport_turns_next(&d[0].turns) == ludport_room_find(&d[0].room, sim.p[other].id));
        CHECK(play_move(other, legal(), 1) == LUDPORT_TURNS_NOT_NOW);
        CHECK(play_move(now, illegal(), 1) == LUDPORT_SESSION_OK);
        CHECK(play_move(now, legal(), 1) == LUDPORT_TURNS_NOT_NOW); /* one at a time */
        run(1200 + 2 * stall);
        CHECK(ludport_turns_move_state(&d[now].turns) == LUDPORT_MOVE_REFUSED && ludport_turns_mine(&d[now].turns));
        CHECK(play_move(now, legal(), 0) == LUDPORT_SESSION_OK); /* and once more in the same turn */
        run(1200 + 2 * stall);
        CHECK(ludport_turns_move_state(&d[now].turns) == LUDPORT_MOVE_ACCEPTED && ludport_turns_mine(&d[now].turns));
        agree();
        CHECK((turn % 3 ? play_move(now, legal(), 1) : ludport_turns_end(&d[now].turns, clock_of(now))) == LUDPORT_SESSION_OK);
        run(1200 + 2 * stall);
        agree();
    }
    honest(players);
}

static void own_mistakes(void) {
    unsigned char buf[400], bytes[300] = {0};
    ludport_values v;
    begin(2, 20, 0, 0, 0);
    run(1500);
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "c1", 1);
    CHECK(ludport_turns_move(&d[0].turns, clock_of(0), &v, 1) == LUDPORT_TURNS_NOT_NOW);
    ludport_turns_begin(&d[0].turns, clock_of(0), 0);
    ludport_put_int(&v, "_turn", 1);
    CHECK(ludport_turns_move(&d[0].turns, clock_of(0), &v, 1) == LUDPORT_TURNS_BAD_KEY);
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_bytes(&v, "c1", bytes, LUDPORT_TURNS_MOVE);
    CHECK(ludport_turns_move(&d[0].turns, clock_of(0), &v, 1) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_turns_mine(&d[0].turns));
    sim_drop(&sim.p[0], 1);
    CHECK(play_move(0, legal(), 1) == LUDPORT_SESSION_NOT_ONLINE);
}

/* A move that leaves `before` ms before the end of the timer. What the player is told is what happened, everywhere. */
static void near_the_end(int delay, int uneven) {
    int before, accepted = 0, late = 0, kept = 0, not_now = 0, promised = 0, promised_ok = 0;
    for (before = 600; before >= -300; before -= 12) {
        long move;
        int32_t left;
        int r, k;
        begin(3, delay, uneven, 0, 0);
        run(2000);
        ludport_turns_begin(&d[0].turns, clock_of(0), 3000);
        run(1000);
        ludport_turns_end(&d[0].turns, clock_of(0)); /* so it is the turn of one who doesn't lead */
        for (k = 0; k < 400; k++) {
            run(4);
            left = ludport_turns_left(&d[1].turns, clock_of(1));
            if (current(1) == 1 && left <= (before > 0 ? before : 0)) break;
        }
        if (before < 0) run(-before);
        move = legal();
        r = play_move(1, move, 1);
        if (r != LUDPORT_SESSION_OK) {
            not_now++;
            CHECK(before < 30);
        }
        run(1800);
        for (k = 0; k < 3; k++) kept += saw(k, move);
        agree();
        honest(3);
        if (r != LUDPORT_SESSION_OK) {
            CHECK(!saw(0, move));
            continue;
        }
        CHECK(outcome[move] == LUDPORT_MOVE_ACCEPTED || outcome[move] == LUDPORT_MOVE_LATE);
        accepted += outcome[move] == LUDPORT_MOVE_ACCEPTED;
        late += outcome[move] == LUDPORT_MOVE_LATE;
        if (2 * (delay + uneven) + uneven < LUDPORT_TURNS_GRACE_MS - 50) { /* to the server, to the leader, and what the clocks are off */
            promised++;
            promised_ok += outcome[move] == LUDPORT_MOVE_ACCEPTED;
        }
    }
    printf("  the end of the timer, %d to %d ms to the server: %d moves accepted, %d late, %d after the end\n", delay, delay + uneven, accepted, late, not_now);
    CHECK(kept == 3 * accepted && promised == promised_ok && not_now > 10);
}

/* A changed copy of the game that sends its move after the end, and out of turn. */
static void cheating(void) {
    unsigned char buf[64];
    ludport_values v;
    int i;
    begin(3, 50, 0, 0, 0);
    run(1500);
    ludport_turns_begin(&d[0].turns, clock_of(0), 1000);
    run(1100);
    for (i = 0; i < 100; i++) {
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_int(&v, "n", d[0].turns.number - (long)(net_random() % 3));
        ludport_put_int(&v, "k", i);
        ludport_put_int(&v, "done", 1);
        ludport_put_object(&v, "d");
        ludport_put_int(&v, i % 2 ? "c1" : "_turn", 7);
        ludport_put_end(&v);
        if (current(0) != 2) sim.p[2].net.send_event(&sim.p[2], NULL, "_move", &v);
        run(100);
        CHECK(!saw(0, 7) && !saw(1, 7));
    }
    agree();
}

static int turns_over(int i, int ms, unsigned short number) { /* how long until the turn number changes */
    int waited = 0;
    while (d[i].turns.number == number && waited < ms) {
        run(16);
        waited += 16;
    }
    return waited;
}

static void dropping_out(void) {
    int waited;
    /* 25 seconds left and 15 of patience: 15. */
    begin(3, 50, 0, 0, 0);
    run(1500);
    ludport_turns_begin(&d[0].turns, clock_of(0), 30000);
    run(1000);
    ludport_turns_end(&d[0].turns, clock_of(0));
    run(5000);
    CHECK(current(0) == 1);
    sim_drop(&sim.p[1], 1);
    waited = turns_over(0, 40000, d[0].turns.number);
    printf("  dropped out with 25 s left and 15 s of patience: over after %.1f s\n", waited / 1000.0);
    CHECK(waited > 14900 && waited < 15300 && current(0) == 2);
    /* Still away when it comes round: skipped at once. Back in the same seat: plays again. */
    run(500);
    play_move(2, legal(), 1);
    run(500);
    play_move(0, legal(), 1);
    run(500);
    CHECK(current(0) == 2);
    sim_join(&sim.p[1], 1);
    run(1500);
    agree();
    play_move(2, legal(), 1);
    run(500);
    play_move(0, legal(), 1);
    run(500);
    CHECK(current(0) == 1 && ludport_turns_mine(&d[1].turns));
    /* 5 seconds left: 5. */
    run(24500);
    sim_drop(&sim.p[1], 1);
    waited = turns_over(0, 40000, d[0].turns.number);
    printf("  with 5 s left: over after %.1f s\n", waited / 1000.0);
    CHECK(waited > 4500 && waited < 5700 && current(0) == 2);
    /* Back before anybody loses patience: still their turn. */
    sim_join(&sim.p[1], 1);
    run(1000);
    sim_drop(&sim.p[2], 1);
    run(8000);
    sim_join(&sim.p[2], 1);
    run(1500);
    CHECK(current(0) == 2 && ludport_turns_mine(&d[2].turns));
    /* A move that was on its way when the connection broke isn't lost. */
    CHECK(play_move(2, legal(), 1) == LUDPORT_SESSION_OK);
    sim_drop(&sim.p[2], 1);
    run(3000);
    sim_join(&sim.p[2], 1);
    run(2500);
    CHECK(ludport_turns_move_state(&d[2].turns) == LUDPORT_MOVE_ACCEPTED && current(0) == 0);
    agree();
    honest(3);
}

static void coming_and_going(void) {
    int slot;
    char old[28];
    begin(3, 50, 20, 0, 0);
    run(1500);
    ludport_turns_begin(&d[0].turns, clock_of(0), 0);
    run(1000);
    play_move(0, legal(), 1);
    run(500);
    /* The one whose turn it is leaves; a new player gets the same place, and goes to the end. */
    slot = ludport_room_find(&d[0].room, sim.p[1].id);
    strcpy(old, sim.p[1].id);
    sim_drop(&sim.p[1], 0);
    run(300);
    CHECK(current(0) == 2);
    sim_join(&sim.p[1], 0);
    run(1500);
    CHECK(ludport_room_find(&d[0].room, sim.p[1].id) == slot && strcmp(old, sim.p[1].id) != 0);
    CHECK(current(0) == 2 && d[0].turns.order_count == 3);
    agree();
    play_move(2, legal(), 1);
    run(500);
    CHECK(current(0) == 1 && ludport_turns_mine(&d[1].turns));
    play_move(1, legal(), 1);
    run(500);
    CHECK(current(0) == 0);
    play_move(0, legal(), 1);
    run(500);
    CHECK(current(0) == 2);
    agree();
}

/* A place that changes hands while its player's turn or move is on: nothing of the old player counts for the new one. */
static void new_player_same_place(void) {
    long move;
    begin(3, 50, 0, 0, 0);
    run(1500);
    ludport_turns_newcomers(&d[0].turns, 0);
    ludport_turns_newcomers(&d[1].turns, 0);
    ludport_turns_newcomers(&d[2].turns, 0);
    ludport_turns_begin(&d[0].turns, clock_of(0), 0);
    run(1000);
    play_move(0, legal(), 1);
    run(500);
    move = legal();
    play_move(1, move, 1);
    sim_drop(&sim.p[1], 0);
    sim_join(&sim.p[1], 0);
    run(2500);
    CHECK(current(0) == 2 && !ludport_turns_mine(&d[1].turns) && d[0].turns.order_count == 2);
    CHECK(ludport_turns_move_state(&d[1].turns) != LUDPORT_MOVE_SENT);
    agree();
    honest(3);
    /* Everybody in the order leaves: whoever is left leads, and nobody has the turn. */
    sim_drop(&sim.p[0], 0);
    run(1500);
    sim_drop(&sim.p[2], 0);
    run(1500);
    CHECK(leader() == 1 && ludport_turns_whose(&d[1].turns) == -1 && d[1].turns.at == -1);
    CHECK(ludport_turns_begin(&d[1].turns, clock_of(1), 0) == LUDPORT_SESSION_OK && ludport_turns_mine(&d[1].turns));
}

static void by_hand(void) {
    unsigned char buf[32];
    ludport_values v;
    int slot;
    begin(4, 50, 20, 0, 0);
    run(1500);
    ludport_turns_players(&d[0].turns, ~(1u << ludport_room_find(&d[0].room, sim.p[1].id)));
    ludport_turns_newcomers(&d[0].turns, 0);
    ludport_turns_begin(&d[0].turns, clock_of(0), 5000);
    run(1000);
    CHECK(d[3].turns.order_count == 3 && current(3) == 0);
    CHECK(ludport_turns_give(&d[0].turns, clock_of(0), ludport_room_find(&d[0].room, sim.p[3].id)) == LUDPORT_SESSION_OK);
    CHECK(ludport_turns_give(&d[0].turns, clock_of(0), ludport_room_find(&d[0].room, sim.p[1].id)) == LUDPORT_TURNS_NOT_NOW);
    CHECK(ludport_turns_give(&d[3].turns, clock_of(3), 0) == LUDPORT_TURNS_NOT_LEADER);
    run(500);
    CHECK(current(1) == 3 && ludport_turns_mine(&d[3].turns));
    CHECK(ludport_turns_left(&d[3].turns, clock_of(3)) > 4000);
    ludport_turns_stop(&d[0].turns);
    run(500);
    CHECK(current(1) == -1 && ludport_turns_left(&d[1].turns, clock_of(1)) == -1);
    agree();
    /* The leader sets up the board, and clears it for the next round. */
    CHECK(change(3, 2, 77) == LUDPORT_TURNS_NOT_LEADER);
    for (slot = 0; slot < CELLS; slot++) CHECK(change(0, slot, 100 + slot) == LUDPORT_SESSION_OK && d[0].board[slot] == 100 + slot);
    run(500);
    CHECK(d[3].board[CELLS - 1] == 100 + CELLS - 1);
    agree();
    for (slot = 0; slot < CELLS; slot++) change(0, slot, 0);
    run(500);
    for (slot = 0; slot < CELLS; slot++) CHECK(d[0].board[slot] == 0 && d[3].board[slot] == 0);
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "_turn", 5);
    CHECK(ludport_turns_change(&d[0].turns, &v) == LUDPORT_TURNS_BAD_KEY);
}

/* The leader leaves, or drops out, around the moment a turn ends: by the timer, or by a move that is on its way. */
static void leader_leaves(void) {
    int when, kind, rounds = 0;
    for (kind = 0; kind < 4; kind++)
        for (when = -600; when <= 900; when += 20) {
            int with_move = kind & 1, seat_kept = kind >> 1, k;
            long move = 0;
            int32_t left = 0;
            begin(4, 40 + (int)(net_random() % 80), (int)(net_random() % 60), 0, 0);
            run(1500);
            ludport_turns_begin(&d[0].turns, clock_of(0), 2500);
            run(900);
            ludport_turns_end(&d[0].turns, clock_of(0));
            run(500);
            for (k = 0; k < 400 && !with_move; k++) {
                left = ludport_turns_left(&d[1].turns, clock_of(1));
                if (left <= (when < 0 ? -when : 0)) break;
                run(4);
            }
            if (with_move) {
                move = legal();
                CHECK(play_move(1, move, 1) == LUDPORT_SESSION_OK);
                run(when + 600 > 300 ? (when + 600) % 300 : when + 600);
            } else if (when > 0) {
                run(when);
            }
            sim_drop(&sim.p[0], seat_kept);
            run(1700);
            if (with_move) CHECK(outcome[move] == LUDPORT_MOVE_ACCEPTED || outcome[move] == LUDPORT_MOVE_LATE);
            CHECK(leader() == 1 || leader() == 2 || leader() == 3);
            agree();
            honest(4);
            if (seat_kept) { /* back, and leading again */
                sim_join(&sim.p[0], 1);
                run(2000);
                CHECK(leader() == 0);
                agree();
            }
            for (k = 0; k < 6; k++) { /* and it goes on */
                int now = current(1);
                CHECK(now >= 0);
                if (now >= 0 && sim.p[now].online) play_move(now, legal(), 1);
                run(700);
            }
            agree();
            honest(4);
            rounds++;
            if (failures) {
                printf("  kind %d, %d ms\n", kind, when);
                return;
            }
        }
    printf("  the leader left around the end of a turn %d times: every board was the same\n", rounds);
}

static void anything_goes(int rounds, int corrections) {
    int n, i, k, moves = 0;
    for (n = 0; n < rounds; n++) {
        begin(4, (int)(net_random() % 200), (int)(net_random() % 150), 0, 0);
        sim.no_corrections = !corrections;
        run(2500);
        ludport_turns_begin(&d[0].turns, clock_of(0), net_random() % 2 ? 1500 + net_random() % 4000 : 0);
        for (k = 0; k < 60; k++) {
            i = (int)(net_random() % 8);
            switch (net_random() % 10) {
                case 0:
                    if (!sim.p[i].online) {
                        if (sim.p[i].held && net_random() % 2) {
                            sim_join(&sim.p[i], 1);
                        } else {
                            if (sim.p[i].held) sim_drop(&sim.p[i], 0);
                            sim_join(&sim.p[i], 0);
                        }
                    }
                    break;
                case 1:
                    if (sim.p[i].online) sim_drop(&sim.p[i], (int)(net_random() % 2));
                    break;
                default:
                    for (i = 0; i < 8; i++)
                        if (sim.p[i].online && ludport_turns_mine(&d[i].turns))
                            moves += play_move(i, net_random() % 6 ? legal() : illegal(), net_random() % 4 != 0) == LUDPORT_SESSION_OK;
            }
            if (corrections && leader() >= 0 && net_random() % 8 == 0) change(leader(), (int)(net_random() % CELLS), legal());
            if (leader() >= 0 && d[leader()].turns.at < 0) ludport_turns_begin(&d[leader()].turns, clock_of(leader()), 2000);
            run((int)(net_random() % 600));
        }
        for (i = 0; i < 8; i++)
            if (sim.p[i].held) sim_drop(&sim.p[i], 0);
        if (leader() >= 0) ludport_turns_stop(&d[leader()].turns);
        run(3000);
        agree();
        honest(0);
        if (failures) {
            printf("  in round %d\n", n);
            for (i = 0; i < 8; i++) if (sim.p[i].online) printf("D %d lead %d n %d at %d cur %d count %d status %d\n", i, ludport_room_i_lead(&d[i].room), d[i].turns.number, d[i].turns.at, current(i), d[i].turns.order_count, d[i].turns.move_status);
            printf("D %s\n", state_get(&sim.shared, "_turn"));
            return;
        }
    }
    printf("  %d games where anything happens, %d moves: every board was the same at the end\n", rounds, moves);
}

static void damaged(void) {
    static const char *const texts[] = {
        "{\"t\":\"state\",\"from\":\"p_" "000000000000000000000001\",\"shared\":{\"c1\":4,\"_order\":[\"p_" "000000000000000000000001\",\"p_" "000000000000000000000002\"],"
        "\"_turn\":{\"n\":9,\"at\":1,\"acc\":5,\"ms\":2000,\"end\":12345}}}",
        "{\"t\":\"msg\",\"from\":\"p_" "000000000000000000000002\",\"name\":\"_move\",\"data\":{\"n\":9,\"k\":1,\"done\":1,\"d\":{\"c1\":6}}}",
        "{\"t\":\"msg\",\"from\":\"p_" "000000000000000000000001\",\"name\":\"_no\",\"data\":{\"n\":9,\"k\":1}}",
        "{\"t\":\"left\",\"player\":\"p_" "000000000000000000000002\",\"host\":\"\"}",
        "{\"t\":\"joined\",\"player\":{\"id\":\"p_" "000000000000000000000002\",\"name\":\"Q\"},\"at\":1,\"host\":\"\"}"};
    int i, k, read = 0;
    begin(2, 20, 0, 0, 0);
    run(1500);
    ludport_turns_begin(&d[0].turns, clock_of(0), 2000);
    for (k = 0; k < 2; k++)
        for (i = 0; i < 150000; i++) {
            read += deliver_damaged(on_message, texts[net_random() % 5], &d[k]);
            CHECK(d[k].turns.at < LUDPORT_ROOM_PLAYERS && d[k].turns.order_count <= LUDPORT_ROOM_PLAYERS && d[k].turns.held_size <= LUDPORT_TURNS_MOVE);
            if (i % 8 == 0) ludport_turns_update(&d[k].turns, clock_of(k));
            if (i % 1000 == 0) sim_step(400);
        }
    printf("  300,000 damaged messages, %d of them readable\n", read);
}

/* After 65,535 turns the numbers go round. */
static void numbers_go_round(void) {
    begin(2, 20, 0, 0, 0);
    run(1500);
    d[0].turns.number = 65533;
    ludport_turns_begin(&d[0].turns, clock_of(0), 0);
    run(1000);
    {
        int k;
        for (k = 0; k < 6; k++) {
            int now = current(0);
            play_move(now, legal(), 1);
            run(400);
            CHECK(ludport_turns_move_state(&d[now].turns) == LUDPORT_MOVE_ACCEPTED);
            agree();
        }
        CHECK(d[1].turns.number < 10);
    }
    honest(2);
}

int main(void) {
    int more = getenv("LONG") ? 10 : 1;
    in_order(2, 20, 0, 0, 0);
    in_order(8, 60, 60, 0, 0);
    in_order(4, 60, 40, 5000, 900);
    own_mistakes();
    near_the_end(20, 0);
    near_the_end(100, 40);
    near_the_end(150, 80);
    near_the_end(300, 300);
    cheating();
    dropping_out();
    coming_and_going();
    new_player_same_place();
    by_hand();
    numbers_go_round();
    leader_leaves();
    anything_goes(200 * more, 1);
    anything_goes(200 * more, 0);
    damaged();
    printf("  turns %u bytes\n", (unsigned)sizeof(ludport_turns));
    printf(failures ? "test_turns FAILED\n" : "test_turns passed\n");
    return failures != 0;
}

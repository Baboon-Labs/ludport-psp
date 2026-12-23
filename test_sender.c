/* Host test for ludport_sender: eight players on a simulated server with the real limits (run with: make test). */
#include <math.h>

#include "ludport_sender.h"
#include "ludport_smooth.h"
#include "test_net.h"

#define VALUES 40

typedef struct {
    ludport_sender sender;
    ludport_send_value values[VALUES];
    state seen[NET_PLAYERS + 40]; /* what this player knows of the others, by the order they joined */
    state shared;
    char names[NET_PLAYERS + 40][32];
    int known, events, last_event, updates;
    ludport_ms last_from_0;
    int longest_gap; /* between two updates of player 0 */
} game;
static game games[NET_PLAYERS];

static state *state_of(game *g, const char *id) {
    int i;
    for (i = 0; i < g->known; i++)
        if (strcmp(g->names[i], id) == 0) return &g->seen[i];
    if (g->known == NET_PLAYERS + 40) return &g->seen[0];
    strcpy(g->names[g->known], id);
    return &g->seen[g->known++];
}

static void learn(state *s, ludport_value values) {
    static char text[20000];
    ludport_cursor at = {0};
    ludport_value v;
    char key[44];
    while (ludport_next(values, &at, key, sizeof(key), &v)) state_put(s, key, ludport_value_text(v, text, sizeof(text)));
}

static void on_message(const ludport_message *m, void *user) {
    game *g = (game *)user;
    ludport_player p = {0};
    ludport_sender_on_message(&g->sender, m, sim.now);
    while (ludport_next_player(m, &p)) {
        learn(state_of(g, p.id), p.state);
        if (strcmp(m->type, "state") == 0 && strcmp(p.id, sim.p[0].id) == 0) {
            int gap = (int)ludport_ms_until(g->last_from_0, sim.now);
            if (g->updates++ > 0 && gap > g->longest_gap) g->longest_gap = gap;
            g->last_from_0 = sim.now;
        }
    }
    learn(&g->shared, m->shared);
    if (strcmp(m->type, "msg") == 0) {
        long n;
        if (ludport_as_int(ludport_get(m->data, "n"), &n) == 0) {
            CHECK(n > g->last_event); /* in order, none twice */
            g->last_event = (int)n;
        }
        g->events++;
    }
}

static void set_up(int players, int delay, int uneven, int stall_every, int stall) {
    int i, j;
    for (i = 0; i < NET_PLAYERS; i++) {
        for (j = 0; j < NET_PLAYERS + 40; j++) state_clear(&games[i].seen[j]);
        state_clear(&games[i].shared);
        memset(&games[i], 0, sizeof(games[i]));
    }
    sim_start(delay, uneven, stall_every, stall);
    for (i = 0; i < players; i++) {
        ludport_sender_init(&games[i].sender, &sim.p[i].net, games[i].values, VALUES);
        sim.p[i].on_message = on_message;
        sim.p[i].user = &games[i];
    }
}

static int same(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }
/* What player `to` knows about a value of player `from`. */
static const char *seen(int to, int from, const char *key) { return state_get(state_of(&games[to], sim.p[from].id), key); }

static void what_it_writes(void) {
    static char name[2 * 16];
    ludport_sender *s = &games[0].sender;
    int x, y, a, hp, n, team, i;
    set_up(2, 0, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    y = ludport_sender_number(s, "y", 1, LUDPORT_SEND_NORMAL);
    a = ludport_sender_number(s, "a", 3, LUDPORT_SEND_NORMAL);
    hp = ludport_sender_number(s, "hp", 2, LUDPORT_SEND_FIRST);
    n = ludport_sender_text(s, "n", name, sizeof(name), LUDPORT_SEND_NORMAL);
    team = ludport_sender_number(s, "team", 0, LUDPORT_SEND_NORMAL);
    ludport_sender_shared(s, team);
    CHECK(ludport_sender_number(s, "", 0, LUDPORT_SEND_NORMAL) == -1);
    CHECK(ludport_sender_number(s, NULL, 0, LUDPORT_SEND_NORMAL) == -1);
    ludport_sender_update(s, sim.now);
    CHECK(sim.p[0].traffic.waiting_messages == 0); /* not joined, nothing set */
    CHECK(ludport_sender_event(s, "e", NULL) == LUDPORT_SESSION_NOT_ONLINE);
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    sim_step(16);
    ludport_sender_update(s, sim.now);
    CHECK(sim.p[0].traffic.waiting_messages == 0); /* values never set stay out */
    ludport_sender_set(s, x, -120.4f);
    ludport_sender_set(s, y, -0.04f);
    ludport_sender_set(s, a, 1.5704f);
    ludport_sender_set_int(s, hp, 7);
    CHECK(ludport_sender_set_text(s, n, "A\"\\\n\xC3\xA9") == 0);
    CHECK(ludport_sender_set_text(s, n, "sixteen characters") == -1);
    ludport_sender_set(s, team, 3.0f);
    ludport_sender_set(s, x, NAN);
    for (i = 0; i < 10; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(16);
    }
    CHECK(same(seen(1, 0, "x"), "-120") && same(seen(1, 0, "y"), "0") && same(seen(1, 0, "a"), "1.57"));
    CHECK(same(seen(1, 0, "hp"), "7") && same(seen(1, 0, "n"), "\"A\\\"\\\\\\u000a\xC3\xA9\""));
    CHECK(same(state_get(&games[1].shared, "team"), "3") && !seen(1, 0, "team"));
    CHECK(sim.p[0].traffic.sent_messages == 2); /* one for mine, one for shared, then nothing: nothing changed */
    ludport_sender_set(s, x, -119.6f);
    ludport_sender_set(s, a, -0.0625f);
    ludport_sender_set(s, hp, 1e30f);
    for (i = 0; i < 10; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(16);
    }
    CHECK(sim.p[0].traffic.sent_messages == 3 && same(seen(1, 0, "a"), "-0.063") && same(seen(1, 0, "hp"), "20000000"));
    ludport_sender_set_int(s, hp, INT32_MIN);
    ludport_sender_enable(s, x, 0);
    ludport_sender_set(s, x, 5.0f);
    for (i = 0; i < 10; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(16);
    }
    CHECK(same(seen(1, 0, "x"), "-120") && same(seen(1, 0, "hp"), "-20000000"));
    ludport_sender_enable(s, x, 1);
    for (i = 0; i < 10; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(16);
    }
    CHECK(same(seen(1, 0, "x"), "5"));
}

/* The chosen rate comes out right at any frame rate (with a ping a second, because nobody else sends), and never above nine tenths of the server's limit. */
static void rates(void) {
    static const struct { int rate, server, frame, low, high; } t[] = {
        {15, 30, 17, 145, 164}, {15, 30, 33, 143, 164}, {10, 30, 17, 97, 114}, {20, 30, 17, 190, 214}, {30, 30, 17, 255, 285},
        {60, 30, 17, 255, 285}, {60, 60, 17, 500, 575}, {30, 60, 17, 290, 317}, {1, 30, 17, 9, 12},  {99, 60, 17, 500, 575}};
    size_t i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        int x, ms;
        unsigned before;
        set_up(2, 20, 0, 0, 0);
        sim.max_messages = t[i].server;
        x = ludport_sender_number(&games[0].sender, "x", 0, LUDPORT_SEND_NORMAL);
        ludport_sender_rate(&games[0].sender, t[i].rate);
        sim_join(&sim.p[1], 0);
        sim_join(&sim.p[0], 0);
        for (ms = 0; ms < 3000; ms += t[i].frame) {
            ludport_sender_set_int(&games[0].sender, x, ms);
            ludport_sender_update(&games[0].sender, sim.now);
            sim_step(t[i].frame);
        }
        before = sim.p[0].traffic.sent_messages;
        for (ms = 0; ms < 10000; ms += t[i].frame) {
            ludport_sender_set_int(&games[0].sender, x, ms);
            ludport_sender_update(&games[0].sender, sim.now);
            sim_step(t[i].frame);
        }
        before = sim.p[0].traffic.sent_messages - before;
        printf("  asked %d, server allows %d, %d ms a frame: %.1f a second\n", t[i].rate, t[i].server, t[i].frame, before / 10.0);
        CHECK((int)before >= t[i].low && (int)before <= t[i].high && sim.p[0].refused == 0);
    }
}

typedef struct {
    int delay, uneven, stall_every, stall;
    int values, digits;       /* how much each player has to say */
    int own;                  /* the game's own messages a second, not through the sender */
    int own_bytes;
    int drops;                /* a random player drops out every so many ms */
} load;

/* Everybody moves for 20 seconds, then stops. Nobody may be refused, and all must end up with everybody's last values. */
static void everybody(const char *what, load l, int longest_gap) {
    static char keys[VALUES][16];
    int i, j, k, ms, id[NET_PLAYERS][VALUES], sent[NET_PLAYERS] = {0}, back_at[NET_PLAYERS] = {0};
    unsigned refused = 0, total_bytes = 0, total_messages = 0;
    set_up(NET_PLAYERS, l.delay, l.uneven, l.stall_every, l.stall);
    for (i = 0; i < NET_PLAYERS; i++) {
        for (j = 0; j < l.values; j++) {
            snprintf(keys[j], sizeof(keys[j]), "v%d", j);
            id[i][j] = ludport_sender_number(&games[i].sender, keys[j], j % 4,
                                             j == 0 ? LUDPORT_SEND_FIRST : j % 5 == 4 ? LUDPORT_SEND_LATER : LUDPORT_SEND_NORMAL);
        }
        sim_join(&sim.p[i], 0);
    }
    for (ms = 0; ms < 40000; ms += 17) {
        for (i = 0; i < NET_PLAYERS; i++) {
            ludport_sender *s = &games[i].sender;
            if (back_at[i] && ms >= back_at[i]) {
                back_at[i] = 0;
                sim_join(&sim.p[i], (net_random() & 1) != 0);
            }
            if (ms < 20000) {
                for (j = 1; j < l.values; j++) ludport_sender_set(s, id[i][j], (float)((ms * (j + 3) + i * 1000) % l.digits) * 0.37f);
                if (ms % 500 < 17) ludport_sender_set_int(s, id[i][0], ms);
                if (l.own && ms / (1000 / l.own) != (ms - 17) / (1000 / l.own) && ms > 0) {
                    static const char data[700];
                    ludport_net_event_bytes(&sim.p[i].net, "own", data, (size_t)l.own_bytes);
                }
                if (ms % 700 < 17) {
                    char data[40];
                    snprintf(data, sizeof(data), "{\"n\":%d}", i == 0 ? sent[0] + 1 : 0);
                    if (i == 0 && ludport_sender_event(s, "e", values_of(data)) == LUDPORT_SESSION_OK) sent[0]++;
                }
            }
            ludport_sender_update(s, sim.now);
        }
        if (l.drops && ms < 20000 && ms % l.drops < 17 && ms > 1000) {
            i = (int)(net_random() % NET_PLAYERS);
            if (sim.p[i].online) {
                sim_drop(&sim.p[i], 1);
                back_at[i] = ms + 300 + (int)(net_random() % 3000);
            }
        }
        sim_step(17);
    }
    for (i = 0; i < NET_PLAYERS; i++) {
        refused += sim.p[i].refused;
        total_bytes += sim.p[i].traffic.sent_bytes;
        total_messages += sim.p[i].traffic.sent_messages;
        CHECK(sim.p[i].largest <= LUDPORT_MAX_FRAME);
        for (k = 0; k < NET_PLAYERS; k++)
            for (j = 0; k != i && j < l.values; j++) {
                CHECK(same(seen(i, k, keys[j]), state_get(&sim.p[k].me, keys[j])));
                CHECK(seen(i, k, keys[j]) != NULL);
            }
    }
    /* And what the server has is what the game set last. */
    for (k = 0; k < NET_PLAYERS; k++)
        for (j = 0; j < l.values; j++) {
            static const double steps[] = {1, 10, 100, 1000};
            const char *text = state_get(&sim.p[k].me, keys[j]);
            CHECK(text && lround(strtod(text, NULL) * steps[j % 4]) == games[k].values[j].now);
        }
    if (!l.drops) CHECK(games[1].last_event == sent[0]);
    printf("  %s: %.1f KB/s and %.1f messages/s per player, longest gap %d ms, %u refused\n", what,
           total_bytes / 1024.0 / 20 / NET_PLAYERS, total_messages / 20.0 / NET_PLAYERS, games[1].longest_gap, refused);
    CHECK(refused == 0);
    if (longest_gap) CHECK(games[1].longest_gap <= longest_gap);
}

static void many_players(void) {
    load easy = {40, 0, 0, 0, 4, 1000, 0, 0, 0}, uneven = {80, 120, 0, 0, 4, 1000, 0, 0, 0};
    load stalls = {60, 40, 5000, 1500, 8, 100000, 0, 0, 0}, big = {60, 40, 0, 0, VALUES, 1000000, 0, 0, 0};
    load own = {60, 40, 0, 0, 8, 100000, 10, 500, 0};
    load drops = {60, 40, 0, 0, 8, 100000, 5, 100, 1000};
    everybody("good network", easy, 100);
    everybody("uneven delay up to 120 ms", uneven, 260);
    everybody("nothing for 1.5 s, every 5 s", stalls, 0);
    everybody("40 values that change all the time", big, 240);
    everybody("the game itself sends 5 KB/s more", own, 240);
    everybody("somebody drops out every second", drops, 0);
}

/* More than fits in one message: spread over several, and every value gets its turn while all of them keep changing. */
static void too_much_for_one_message(void) {
    static char buffer[12][2 * 400], keys[12][16], want[12][16];
    int i, j, id[12];
    ludport_sender *s = &games[0].sender;
    set_up(2, 30, 0, 0, 0);
    for (i = 0; i < 12; i++) {
        snprintf(keys[i], sizeof(keys[i]), "t%d", i);
        id[i] = ludport_sender_text(s, keys[i], buffer[i], sizeof(buffer[i]), LUDPORT_SEND_NORMAL);
    }
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (j = 0; j < 600; j++) {
        for (i = 0; i < 12 && j < 400; i++) {
            char text[400];
            memset(text, 'a' + (i + j) % 26, sizeof(text));
            snprintf(want[i], sizeof(want[i]), "%d", j);
            memcpy(text, want[i], strlen(want[i]));
            text[390] = '\0';
            CHECK(ludport_sender_set_text(s, id[i], text) == 0);
        }
        ludport_sender_update(s, sim.now);
        sim_step(17);
        if (j == 399)
            for (i = 0; i < 12; i++) CHECK(seen(1, 0, keys[i]) != NULL); /* nobody left behind while all change */
    }
    for (i = 0; i < 12; i++) CHECK(seen(1, 0, keys[i]) && strncmp(seen(1, 0, keys[i]) + 1, "399", 3) == 0);
    CHECK(sim.p[0].largest <= LUDPORT_MAX_FRAME && sim.p[0].refused == 0);
    printf("  12 texts of 390 characters: largest message %u bytes\n", sim.p[0].largest);
    /* A text that no message could hold is refused at once. */
    {
        static char big[2 * 2048];
        char text[2048];
        i = ludport_sender_text(s, "big", big, sizeof(big), LUDPORT_SEND_NORMAL);
        memset(text, 'a', sizeof(text));
        text[1968] = '\0';
        CHECK(ludport_sender_set_text(s, i, text) == 0);
        text[1968] = 'a';
        text[2040] = '\0';
        CHECK(ludport_sender_set_text(s, i, text) == -1);
        CHECK(ludport_sender_set_bytes(s, i, text, 10) == -1); /* it's a text */
        for (j = 0; j < 60; j++) {
            ludport_sender_update(s, sim.now);
            sim_step(17);
        }
        CHECK(seen(1, 0, "big") && strlen(seen(1, 0, "big")) == 1970 && sim.p[0].largest <= LUDPORT_MAX_FRAME);
    }
}

static void important_messages(void) {
    static const unsigned char raw[LUDPORT_SENDER_EVENTS];
    ludport_sender *s = &games[0].sender;
    char data[40], long_name[66];
    int i, n, longest = LUDPORT_SENDER_EVENTS - 5 - 3; /* no receiver, a name of one character, and what comes before raw bytes */
    set_up(3, 0, 0, 0, 0);
    for (i = 0; i < 3; i++) sim_join(&sim.p[i], 0);
    sim_step(17);
    CHECK(ludport_sender_event_bytes(s, "e", raw, (size_t)longest) == LUDPORT_SESSION_OK); /* exactly fits */
    CHECK(ludport_sender_event(s, "e", NULL) == LUDPORT_SESSION_QUEUE_FULL); /* try again next frame */
    CHECK(ludport_sender_event_bytes(s, "e", raw, (size_t)longest + 1) == LUDPORT_SESSION_TOO_BIG); /* never */
    ludport_sender_update(s, sim.now);
    CHECK(ludport_sender_event_bytes(s, "e", raw, (size_t)longest + 1) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_sender_event_bytes(s, "e", raw, sizeof(raw)) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_sender_event_to(s, sim.p[1].id, "e", NULL) == LUDPORT_SESSION_OK);
    ludport_sender_update(s, sim.now);
    sim_step(17);
    sim_step(17);
    CHECK(games[1].events == 2 && games[2].events == 1);
    /* An empty receiver, such as an unknown leader's id, isn't everybody; nor is one that can't be a receiver. */
    memset(long_name, 'p', 65);
    long_name[65] = '\0';
    CHECK(ludport_sender_event_to(s, "", "e", NULL) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_sender_event_to(s, long_name, "e", NULL) == LUDPORT_SESSION_TOO_BIG);
    ludport_sender_update(s, sim.now);
    sim_step(17);
    sim_step(17);
    CHECK(games[1].events == 2 && games[2].events == 1);
    CHECK(ludport_sender_event(s, "", NULL) == LUDPORT_SESSION_TOO_BIG && ludport_sender_event(s, NULL, NULL) != LUDPORT_SESSION_OK);
    /* More of them than the server takes: none refused, none lost, in order (checked in on_message). */
    for (i = 0, n = 0; i < 1000; i++) {
        snprintf(data, sizeof(data), "{\"n\":%d}", n + 1);
        if (ludport_sender_event(s, "e", values_of(data)) == LUDPORT_SESSION_OK) n++;
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    for (i = 0; i < 200; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    printf("  as many as possible: %.1f a second went out, %u refused\n", n / 17.0, sim.p[0].refused);
    CHECK(games[1].last_event == n && sim.p[0].refused == 0);
}

/* The network hangs for ten seconds while the game goes on, with important messages all the time. Once it works again the
 * others see the newest values at once, not after all the messages that waited. */
static void after_a_hang(void) {
    ludport_sender *s = &games[0].sender;
    char data[40];
    int x, ms, n = 0, right_at = -1, all_at = -1;
    set_up(2, 30, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (ms = 0; ms < 20000; ms += 17) {
        if (ms >= 3000 && ms < 3017) sim.p[0].up.last_at = sim.p[0].down.last_at = sim.now + 10000;
        if (ms < 13000) {
            ludport_sender_set_int(s, x, ms);
            if (ms % 200 < 17) {
                snprintf(data, sizeof(data), "{\"n\":%d}", n + 1);
                if (ludport_sender_event(s, "e", values_of(data)) == LUDPORT_SESSION_OK) n++;
            }
        }
        ludport_sender_update(s, sim.now);
        sim_step(17);
        if (ms > 13000 && right_at < 0 && seen(1, 0, "x") && atoi(seen(1, 0, "x")) > 12900) right_at = ms - 13000;
        if (ms > 13000 && all_at < 0 && games[1].last_event == n) all_at = ms - 13000;
    }
    printf("  the newest values after %d ms, all %d important messages after %d ms, %u refused\n", right_at, n, all_at, sim.p[0].refused);
    CHECK(right_at >= 0 && right_at < 400);
    CHECK(all_at >= 0 && all_at < 4000 && sim.p[0].refused == 0);
}

/* A game that sends important messages without end: its values still go out, at least twice a second. */
static void messages_without_end(int bytes) {
    static const unsigned char data[400];
    ludport_sender *s = &games[0].sender;
    int x, i;
    set_up(2, 30, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (i = 0; i < 1000; i++) {
        ludport_sender_set_int(s, x, i);
        while (ludport_sender_event_bytes(s, "e", data, (size_t)bytes) == LUDPORT_SESSION_OK) {}
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    printf("  messages of %d bytes without end: %d of them and %d updates in 17 s, longest gap %d ms, %u refused\n", bytes,
           games[1].events, games[1].updates, games[1].longest_gap, sim.p[0].refused);
    CHECK(games[1].updates > 30 && games[1].longest_gap < 700 && games[1].events > 300 && sim.p[0].refused == 0);
}

/* A dropout: the same seat keeps what was waiting; a new player starts clean and says everything again. */
static void dropouts(void) {
    ludport_sender *s = &games[0].sender;
    int x, i, before;
    set_up(2, 30, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (i = 0; i < 20; i++) {
        ludport_sender_set_int(s, x, 41);
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    CHECK(same(seen(1, 0, "x"), "41"));
    CHECK(ludport_sender_event(s, "e", values_of("{\"n\":1}")) == LUDPORT_SESSION_OK);
    sim_drop(&sim.p[0], 1);
    ludport_sender_set_int(s, x, 42);
    for (i = 0; i < 100; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    CHECK(games[1].events == 0);
    sim_join(&sim.p[0], 1);
    for (i = 0; i < 20; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    CHECK(games[1].events == 1 && same(seen(1, 0, "x"), "42"));
    CHECK(ludport_sender_event(s, "e", values_of("{\"n\":2}")) == LUDPORT_SESSION_OK);
    sim_drop(&sim.p[0], 0);
    before = games[1].events;
    for (i = 0; i < 20; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    sim_join(&sim.p[0], 0); /* the same place, somebody new */
    for (i = 0; i < 20; i++) {
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    CHECK(games[1].events == before && same(seen(1, 0, "x"), "42"));
}

/* The server lowers its limit without saying so: messages are refused, the sender slows down and everything arrives. */
static void refused_anyway(void) {
    ludport_sender *s = &games[0].sender;
    int x, i;
    set_up(2, 30, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    ludport_sender_rate(s, 30);
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (i = 0; i < 2000; i++) {
        if (i == 100) sim.max_messages = 10;
        if (i < 1500) ludport_sender_set_int(s, x, i);
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    printf("  allowed 10 a second while it believes 30: %u of %u refused\n", sim.p[0].refused, sim.p[0].traffic.sent_messages);
    CHECK(s->refused == sim.p[0].refused && sim.p[0].refused > 0 && sim.p[0].refused < 40);
    CHECK(same(seen(1, 0, "x"), "1499"));
    /* "limits" tells it, and then nothing is refused any more. */
    deliver_text(on_message, "{\"t\":\"limits\",\"limits\":{\"maxMessagesPerSecond\":10,\"maxBytesPerSecond\":4000}}", &games[0]);
    sim_step(3000);
    x = (int)sim.p[0].refused;
    for (i = 0; i < 1000; i++) {
        ludport_sender_set_int(s, 0, i);
        ludport_sender_update(s, sim.now);
        sim_step(17);
    }
    CHECK((int)sim.p[0].refused == x);
}

static void damaged(void) {
    static const char *const good[] = {
        "{\"t\":\"welcome\",\"you\":\"p_1\",\"players\":{\"p_1\":{\"name\":\"A\",\"state\":{\"x\":1}}},\"shared\":{},\"limits\":{\"maxMessagesPerSecond\":30,\"maxBytesPerSecond\":8192}}",
        "{\"t\":\"limits\",\"limits\":{\"maxMessagesPerSecond\":30,\"maxBytesPerSecond\":8192}}",
        "{\"t\":\"limits\",\"limits\":{\"maxMessagesPerSecond\":-1,\"maxBytesPerSecond\":4000000000}}",
        "{\"t\":\"limits\",\"limits\":[\"maxMessagesPerSecond\"]}", "{\"t\":\"error\",\"code\":\"RATE_LIMITED\"}",
        "{\"t\":\"error\",\"code\":7}", "{\"t\":\"welcome\",\"you\":null}"};
    ludport_sender *s = &games[0].sender;
    int i, x, read = 0;
    set_up(1, 0, 0, 0, 0);
    x = ludport_sender_number(s, "x", 0, LUDPORT_SEND_NORMAL);
    sim.p[0].online = 1;
    for (i = 0; i < 100000; i++) {
        read += deliver_damaged(on_message, good[net_random() % 7], &games[0]);
        ludport_sender_set_int(s, x, i);
        ludport_sender_update(s, sim.now);
        sim_step((int)(net_random() % 40));
        CHECK(s->max_messages >= 1 && s->max_messages <= 1000 && s->max_bytes >= 1 && s->gap_now >= 16 && s->gap_now <= 1000);
    }
    CHECK(read > 10000);
}

/* Sender and smoothing together, as in a game: player 0 drives, stops and drives on while the network gets busy and calm
 * again. Player 1 draws it. Nobody may see it stop, or move more than 15% too fast. */
static ludport_smooth drawn;
static void on_drive(const ludport_message *m, void *user) {
    ludport_player p = {0};
    float v[1];
    (void)user;
    if (strcmp(m->type, "state") != 0) return;
    while (ludport_next_player(m, &p))
        if (ludport_as_float(ludport_get(p.state, "x"), v) == 0) ludport_smooth_add_sent(&drawn, v, ludport_sent_at(p.state), sim.now);
}
static void drive_while_busy(int times) {
    ludport_sender *s = &games[0].sender;
    float x = 0.0f, before = 0.0f, shown[1] = {0.0f}, largest = 0.0f;
    int ms, still = 0, longest = 0, frames = 0, faster = 0, id, slowest = 0;
    static const char data[400];
    set_up(2, 40, 40, 0, 0);
    id = ludport_sender_number(s, "x", 1, LUDPORT_SEND_NORMAL);
    if (times) ludport_sender_times(s);
    ludport_smooth_init(&drawn, 1, 0);
    sim.p[1].on_message = on_drive;
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
    for (ms = 0; ms < 60000; ms += 17) {
        int moves = !(ms > 10000 && ms < 13000); /* it stands still for three seconds */
        if (moves) x += 0.2f * 17.0f;
        ludport_sender_set(s, id, x);
        /* From second 20 to 40 the game itself uses nearly everything. */
        if (ms > 20000 && ms < 40000 && ms / 60 != (ms - 17) / 60) ludport_net_event_bytes(&sim.p[0].net, "own", data, sizeof(data));
        ludport_sender_update(s, sim.now);
        if (s->gap_now > slowest) slowest = s->gap_now;
        sim_step(17);
        ludport_smooth_read(&drawn, sim.now, shown);
        if (ms > 5000) {
            float speed = (shown[0] - before) / (0.2f * 17.0f);
            if (speed > largest) largest = speed;
            faster += speed > 1.17f;
            frames++;
            still = speed < 0.01f && !(ms > 9000 && ms < 14500) ? still + 17 : 0;
            if (still > longest) longest = still;
        }
        before = shown[0];
    }
    printf("  %s: down to %.1f updates a second, fastest %.0f%% of the real speed, %.2f %% of frames over 117%%, stood still %d ms\n",
           times ? "with sending times" : "without", 1000.0 / slowest, 100.0 * (double)largest, 100.0 * faster / frames, longest);
    CHECK(slowest > 130 && sim.p[0].refused == 0);
    if (times) CHECK(faster == 0 && longest == 0);
}

int main(void) {
    puts("what it writes");
    what_it_writes();
    puts("rates");
    rates();
    puts("eight players, 20 seconds");
    many_players();
    puts("more than fits in one message");
    too_much_for_one_message();
    puts("important messages");
    important_messages();
    puts("after a hang");
    after_a_hang();
    messages_without_end(4);
    messages_without_end(400);
    puts("dropouts");
    dropouts();
    puts("refused anyway");
    refused_anyway();
    puts("driving while the network is busy");
    drive_while_busy(1);
    drive_while_busy(0);
    puts("damaged messages");
    damaged();
    sim_start(0, 0, 0, 0);
    puts(failures ? "test_sender FAILED" : "test_sender passed");
    return failures != 0;
}

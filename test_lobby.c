/* Host test for ludport_room and ludport_lobby: eight devices in one simulated room, with delay, stalls, dropouts, places
 * that change hands and damaged messages (run with: make test). */
#include "test_net.h"

#include "ludport_lobby.h"

#define FORMAT 3

typedef struct {
    ludport_room room;
    ludport_clock clock;
    ludport_lobby lobby;
    unsigned short visits[LUDPORT_ROOM_PLAYERS]; /* what a game keeps per place, to see that `fresh` tells it all */
    ludport_ms began;
} device;

static device d[NET_PLAYERS];

static ludport_ms clock_of(int i) { return sim_clock(&sim.p[i]); }

static void on_message(const ludport_message *m, void *user) {
    device *me = (device *)user;
    int i = (int)(me - d), k;
    ludport_room_on_message(&me->room, m);
    for (k = 0; k < LUDPORT_ROOM_PLAYERS; k++)
        if (me->room.fresh & 1u << k) me->visits[k] = me->room.players[k].visit;
    ludport_clock_on_message(&me->clock, m, clock_of(i));
    ludport_lobby_on_message(&me->lobby, m, clock_of(i));
}

static ludport_lobby_status status(int i) { return ludport_lobby_state(&d[i].lobby, clock_of(i)); }

static void begin(int delay, int uneven, int stall_every, int stall) {
    int i;
    sim_start(delay, uneven, stall_every, stall);
    for (i = 0; i < NET_PLAYERS; i++) {
        memset(&d[i], 0, sizeof(d[i]));
        sim.p[i].skew = net_random();
        sim.p[i].on_message = on_message;
        sim.p[i].user = &d[i];
        ludport_room_init(&d[i].room, FORMAT);
        ludport_clock_init(&d[i].clock, &sim.p[i].net);
        ludport_lobby_init(&d[i].lobby, &d[i].room, &d[i].clock, &sim.p[i].net);
    }
}

static void run(int ms) {
    int i;
    for (; ms > 0; ms -= 16) {
        sim_step(16);
        for (i = 0; i < NET_PLAYERS; i++) {
            ludport_clock_update(&d[i].clock, clock_of(i));
            ludport_lobby_update(&d[i].lobby, clock_of(i));
            if (status(i) != LUDPORT_LOBBY_PLAYING) d[i].began = 0;
            else if (!d[i].began) d[i].began = sim.now ? sim.now : 1;
        }
    }
}

static void enter(int i) {
    CHECK(ludport_lobby_quick(&d[i].lobby) == LUDPORT_SESSION_OK);
    CHECK(status(i) == LUDPORT_LOBBY_JOINING);
}
static void enter_all(int n) {
    int i;
    for (i = 0; i < n; i++) enter(i);
    run(2500);
    for (i = 0; i < n; i++) CHECK(status(i) == LUDPORT_LOBBY_WAITING);
}
static void ready(int from, int to, int on) {
    for (; from < to; from++) CHECK(ludport_lobby_ready(&d[from].lobby, on) == LUDPORT_SESSION_OK);
}

/* The device of the leader, and all devices in the room agree on everything. */
static int agree(void) {
    int i, k, first = -1;
    for (i = 0; i < NET_PLAYERS; i++) {
        const ludport_room *a, *b = &d[i].room;
        if (!sim.p[i].online) continue;
        CHECK(b->me >= 0 && strcmp(b->players[b->me].id, sim.p[i].id) == 0);
        CHECK(b->leader >= 0);
        if (first < 0) first = i;
        a = &d[first].room;
        CHECK(a->count == b->count);
        if (b->leader >= 0 && a->leader >= 0) CHECK(strcmp(a->players[a->leader].id, b->players[b->leader].id) == 0);
        CHECK(d[i].lobby.round == d[first].lobby.round && d[i].lobby.on == d[first].lobby.on);
        CHECK(d[i].lobby.min_players == d[first].lobby.min_players);
        for (k = 0; k < LUDPORT_ROOM_PLAYERS; k++) {
            int same;
            if (!b->players[k].used) continue;
            CHECK(d[i].visits[k] == b->players[k].visit);
            same = ludport_room_find(a, b->players[k].id);
            CHECK(same >= 0);
            if (same < 0) continue;
            CHECK(a->players[same].order == b->players[k].order && a->players[same].away == b->players[k].away);
            CHECK(ludport_lobby_is_ready(&d[i].lobby, k) == ludport_lobby_is_ready(&d[first].lobby, same));
            CHECK(ludport_lobby_plays(&d[i].lobby, k) == ludport_lobby_plays(&d[first].lobby, same));
        }
    }
    for (i = 0; i < NET_PLAYERS; i++)
        if (sim.p[i].online && ludport_room_i_lead(&d[i].room)) return i;
    return -1;
}

static void start(int leader, int min) {
    CHECK(ludport_lobby_start(&d[leader].lobby, clock_of(leader), 3000, min) == LUDPORT_SESSION_OK);
}

/* ---------- the tests ---------- */

static void whole_round(int delay, int uneven, int stall_every, int stall, int most_apart) {
    int i, leader;
    ludport_ms first = 0, last = 0;
    begin(delay, uneven, stall_every, stall);
    enter_all(8);
    leader = agree();
    CHECK(!ludport_lobby_all_ready(&d[leader].lobby, 2));
    CHECK(ludport_lobby_start(&d[(leader + 1) % 8].lobby, 0, 3000, 2) == LUDPORT_LOBBY_NOT_LEADER);
    ready(0, 7, 1);
    run(1500);
    CHECK(!ludport_lobby_all_ready(&d[leader].lobby, 2));
    ready(7, 8, 1);
    run(1500);
    for (i = 0; i < 8; i++) CHECK(ludport_lobby_all_ready(&d[i].lobby, 8) && !ludport_lobby_all_ready(&d[i].lobby, 9));
    start(leader, 2);
    run(1600 + stall);
    for (i = 0; i < 8; i++) CHECK(status(i) == LUDPORT_LOBBY_COUNTDOWN);
    run(3000);
    for (i = 0; i < 8; i++) {
        CHECK(status(i) == LUDPORT_LOBBY_PLAYING);
        if (i == 0 || ludport_ms_until(first, d[i].began) < 0) first = d[i].began;
        if (i == 0 || ludport_ms_until(last, d[i].began) > 0) last = d[i].began;
        CHECK(ludport_lobby_players(&d[i].lobby) == 0xff);
    }
    printf("  delay %d, uneven %d, stall %d: eight devices start within %d ms\n", delay, uneven, stall, (int)ludport_ms_until(first, last));
    CHECK(ludport_ms_until(first, last) <= most_apart);
    CHECK(ludport_lobby_finish(&d[leader].lobby) == LUDPORT_SESSION_OK);
    run(2000);
    for (i = 0; i < 8; i++) CHECK(status(i) == LUDPORT_LOBBY_WAITING && !ludport_lobby_is_ready(&d[i].lobby, 0));
    agree();
}

static void joining_late(void) {
    int leader;
    begin(60, 40, 0, 0);
    enter_all(4);
    leader = agree();
    ready(0, 4, 1);
    run(500);
    start(leader, 2);
    run(700);
    enter(4); /* during the countdown: plays, without having said "ready" */
    run(1000);
    CHECK(status(4) == LUDPORT_LOBBY_COUNTDOWN && status(0) == LUDPORT_LOBBY_COUNTDOWN);
    run(2000);
    CHECK(status(4) == LUDPORT_LOBBY_PLAYING && status(0) == LUDPORT_LOBBY_PLAYING);
    enter(5);
    run(1500);
    CHECK(status(5) == LUDPORT_LOBBY_WATCHING);
    agree();
    CHECK(ludport_lobby_players(&d[0].lobby) == 0x1f);
    ludport_lobby_finish(&d[leader].lobby);
    run(500);
    CHECK(status(5) == LUDPORT_LOBBY_WAITING);
    start(leader, 2);
    run(3500);
    CHECK(status(5) == LUDPORT_LOBBY_PLAYING);
}

/* A room that keeps its world was closed in the middle of a round, and opened again: nobody plays that round any more. */
static void kept_world(void) {
    int i, leader;
    begin(60, 40, 0, 0);
    enter_all(3);
    run(60000);
    leader = agree();
    ready(0, 3, 1);
    run(500);
    start(leader, 2);
    run(3500);
    for (i = 0; i < 3; i++) CHECK(status(i) == LUDPORT_LOBBY_PLAYING);
    for (i = 0; i < 3; i++) ludport_lobby_leave(&d[i].lobby);
    sim.opened = sim.now;
    enter(3);
    enter(4);
    run(8000);
    CHECK(status(3) == LUDPORT_LOBBY_WAITING && status(4) == LUDPORT_LOBBY_WAITING);
    leader = agree();
    ready(3, 5, 1);
    run(500);
    start(leader, 2);
    run(3500);
    CHECK(status(3) == LUDPORT_LOBBY_PLAYING && status(4) == LUDPORT_LOBBY_PLAYING);
}

static void stopping_the_countdown(void) {
    int leader, i;
    begin(60, 40, 0, 0);
    enter_all(4);
    leader = agree();
    ready(0, 4, 1);
    run(500);
    start(leader, 2);
    run(800);
    ready(3, 4, 0);
    run(800);
    for (i = 0; i < 4; i++) CHECK(status(i) == LUDPORT_LOBBY_WAITING);
    CHECK(ludport_lobby_is_ready(&d[3].lobby, d[3].room.me) == 0 && ludport_lobby_is_ready(&d[3].lobby, ludport_room_find(&d[3].room, sim.p[1].id)));
    run(3000);
    for (i = 0; i < 4; i++) CHECK(status(i) == LUDPORT_LOBBY_WAITING);
    ready(3, 4, 1);
    run(500);
    CHECK(ludport_lobby_all_ready(&d[leader].lobby, 4));
    start(leader, 2);
    run(500);
    ludport_lobby_cancel(&d[leader].lobby);
    run(500);
    for (i = 0; i < 4; i++) CHECK(status(i) == LUDPORT_LOBBY_WAITING && !ludport_lobby_all_ready(&d[i].lobby, 1));
    /* The leader takes "ready" back and is gone before stopping anything: the next leader does. */
    ready(0, 4, 1);
    run(500);
    start(leader, 2);
    run(500);
    sim.p[leader].net.set_me(&sim.p[leader], values_of("{\"_ready\":0}"));
    sim_step(16);
    ludport_lobby_leave(&d[leader].lobby);
    run(600);
    for (i = 0; i < 4; i++)
        if (i != leader) CHECK(status(i) == LUDPORT_LOBBY_COUNTDOWN || status(i) == LUDPORT_LOBBY_WAITING);
}

/* The leader leaves during the countdown. The next one uses the number of players the first one gave. */
static void leader_leaves_countdown(int players, int min, int goes_on, int drops) {
    int leader, next, i;
    begin(60, 40, 0, 0);
    enter_all(players);
    leader = agree();
    ready(0, players, 1);
    run(500);
    start(leader, min);
    run(1000);
    if (drops) sim_drop(&sim.p[leader], 1);
    else ludport_lobby_leave(&d[leader].lobby);
    run(700);
    next = agree();
    CHECK(next >= 0 && next != leader);
    for (i = 0; i < players; i++)
        if (i != leader) {
            CHECK(status(i) == (goes_on ? LUDPORT_LOBBY_COUNTDOWN : LUDPORT_LOBBY_WAITING));
            CHECK(!goes_on || d[i].lobby.min_players == min);
        }
    run(3000);
    for (i = 0; i < players; i++)
        if (i != leader) CHECK(status(i) == (goes_on ? LUDPORT_LOBBY_PLAYING : LUDPORT_LOBBY_WAITING));
}

static void leaving_a_round(void) {
    int leader, next, i;
    begin(60, 40, 0, 0);
    enter_all(4);
    leader = agree();
    ready(0, 4, 1);
    run(500);
    start(leader, 2);
    run(4000);
    enter(4);
    run(1500);
    CHECK(status(4) == LUDPORT_LOBBY_WATCHING);
    ludport_lobby_leave(&d[leader].lobby);
    run(500);
    next = agree();
    CHECK(next != leader && next >= 0);
    for (i = 0; i < 4; i++)
        if (i != leader) CHECK(status(i) == LUDPORT_LOBBY_PLAYING);
    /* One loses the connection and gets the same seat back. */
    i = (next + 1) % 4 == leader ? (next + 2) % 4 : (next + 1) % 4;
    sim_drop(&sim.p[i], 1);
    run(1000);
    CHECK(status(i) == LUDPORT_LOBBY_RETURNING);
    sim_join(&sim.p[i], 1);
    run(1500);
    CHECK(status(i) == LUDPORT_LOBBY_PLAYING);
    /* A new player gets the old leader's place: nothing of the old one is left. */
    enter(5);
    run(1500);
    CHECK(status(5) == LUDPORT_LOBBY_WATCHING);
    agree();
    /* Everybody who plays leaves. Who is left watches, leads, and the round ends by itself. */
    for (i = 0; i < 4; i++)
        if (i != leader) ludport_lobby_leave(&d[i].lobby);
    run(1000);
    CHECK(status(4) == LUDPORT_LOBBY_WAITING && status(5) == LUDPORT_LOBBY_WAITING);
    CHECK(agree() == 4);
    ready(4, 6, 1);
    run(500);
    CHECK(ludport_lobby_all_ready(&d[4].lobby, 2));
}

static void nobody_plays(void) { /* and with nobody but a new player from the start on */
    int leader;
    begin(60, 40, 0, 0);
    enter_all(2);
    leader = agree();
    start(leader, 1);
    run(3400);
    enter(2);
    ludport_lobby_leave(&d[0].lobby);
    ludport_lobby_leave(&d[1].lobby);
    run(1500);
    CHECK(status(2) == LUDPORT_LOBBY_WATCHING || status(2) == LUDPORT_LOBBY_WAITING);
    run(4000);
    CHECK(status(2) == LUDPORT_LOBBY_WAITING);
    CHECK(agree() == 2);
}

static void finding_rooms(void) {
    ludport_lobby *l = &d[0].lobby;
    int i;
    begin(30, 0, 0, 0);
    CHECK(ludport_lobby_list(l) == LUDPORT_SESSION_OK && l->list == LUDPORT_LIST_ASKING);
    run(300);
    CHECK(l->list == LUDPORT_LIST_FAILED && status(0) == LUDPORT_LOBBY_OUTSIDE);
    snprintf(sim.rooms, sizeof(sim.rooms),
             "{\"t\":\"rooms\",\"rooms\":{\"AAAAA\":{\"players\":3,\"maxPlayers\":4,\"region\":\"eu\",\"format\":3},"
             "\"BBBBB\":{\"players\":2,\"maxPlayers\":4,\"format\":2},\"CCCCC\":{\"players\":1,\"maxPlayers\":4},"
             "\"DDDDD\":{\"players\":1,\"maxPlayers\":4,\"format\":4},\"EEEEE\":{\"players\":1,\"maxPlayers\":8,\"format\":3}},\"full\":false,\"region\":\"us\",\"regions\":{\"eu\":\"Europe\"}}");
    l->list = LUDPORT_LIST_NONE; /* no need to wait two seconds of the real clock */
    CHECK(ludport_lobby_list(l) == LUDPORT_SESSION_OK);
    run(300);
    CHECK(l->list == LUDPORT_LIST_READY && l->room_count == 2 && l->older_rooms == 2 && l->newer_rooms == 1);
    CHECK(strcmp(l->rooms[0].code, "AAAAA") == 0 && l->rooms[0].players == 3 && l->rooms[0].seats == 4);
    CHECK(strcmp(l->rooms[0].region, "Europe") == 0 && strcmp(l->rooms[1].code, "EEEEE") == 0);
    CHECK(ludport_lobby_join_listed(l, 2) == LUDPORT_LOBBY_BAD_CODE);
    CHECK(ludport_lobby_join_listed(l, 0) == LUDPORT_SESSION_OK);
    CHECK(strcmp(sim.p[0].join.room, "AAAAA") == 0 && sim.p[0].join.another_if_full && sim.p[0].join.format == FORMAT);
    run(500);
    CHECK(status(0) == LUDPORT_LOBBY_WAITING && ludport_lobby_list(l) == LUDPORT_SESSION_RUNNING);
    ludport_lobby_leave(l);
    CHECK(status(0) == LUDPORT_LOBBY_OUTSIDE);
    CHECK(ludport_lobby_join(l, " ab c12 ") == LUDPORT_SESSION_OK && strcmp(sim.p[0].join.room, "ABC12") == 0);
    CHECK(!sim.p[0].join.another_if_full);
    CHECK(ludport_lobby_join(l, "a/b") == LUDPORT_LOBBY_BAD_CODE && ludport_lobby_join(l, "") == LUDPORT_LOBBY_BAD_CODE);
    CHECK(ludport_lobby_create(l, 1) == LUDPORT_SESSION_OK && sim.p[0].join.open_new && !sim.p[0].join.room);
    CHECK(ludport_lobby_create(l, 0) == LUDPORT_SESSION_OK && strlen(sim.p[0].join.room) == 6 && !sim.p[0].join.open_new);
    run(500);
    CHECK(status(0) == LUDPORT_LOBBY_WAITING);
    /* Somebody else has the code of a new private room already: another code. */
    {
        char first[40];
        CHECK(ludport_lobby_create(&d[1].lobby, 0) == LUDPORT_SESSION_OK);
        strcpy(first, sim.p[1].join.room);
        run(200);
        CHECK(strcmp(first, d[1].lobby.wanted) != 0);
        ludport_lobby_leave(&d[1].lobby);
    }
    /* Full, and a server that would mix versions. */
    for (i = 1; i < 8; i++) enter(i);
    sim.seats = 4;
    run(1000);
    CHECK(status(7) == LUDPORT_LOBBY_PROBLEM && strcmp(ludport_lobby_problem_code(&d[7].lobby), "ROOM_FULL") == 0);
    sim.seats = 8;
    enter(7);
    run(500);
    CHECK(status(7) == LUDPORT_LOBBY_WAITING && ludport_lobby_problem(&d[7].lobby)[0] == '\0');
    sim_drop(&sim.p[7], 0);
    sim.p[7].status = LUDPORT_SESSION_WAITING; /* the waiting line, before and after having been in a room */
    CHECK(status(7) == LUDPORT_LOBBY_IN_LINE);
    ludport_lobby_leave(&d[7].lobby);
    CHECK(status(7) == LUDPORT_LOBBY_OUTSIDE);
    enter(7);
    sim.p[7].status = LUDPORT_SESSION_WAITING;
    CHECK(status(7) == LUDPORT_LOBBY_IN_LINE);
    sim.p[7].status = LUDPORT_SESSION_YOUR_TURN;
    CHECK(status(7) == LUDPORT_LOBBY_YOUR_TURN);
    sim.p[7].status = LUDPORT_SESSION_CONNECTING;
    run(500);
    CHECK(status(7) == LUDPORT_LOBBY_WAITING);
    sim.old_server = 1;
    enter(6);
    run(500);
    CHECK(status(6) == LUDPORT_LOBBY_PROBLEM && strcmp(ludport_lobby_problem_code(&d[6].lobby), "SERVER_TOO_OLD") == 0);
    CHECK(ludport_lobby_problem(&d[6].lobby)[0] && ludport_lobby_fix(&d[6].lobby)[0] && !sim.p[6].online);
    CHECK(ludport_lobby_join(&d[6].lobby, "FRIEND") == LUDPORT_SESSION_OK);
    run(500);
    CHECK(status(6) == LUDPORT_LOBBY_WAITING);
}

/* Players come, go, drop and return at random while the leader starts and ends rounds. When it calms down, everybody
 * agrees on everything. */
static void anything_goes(int rounds, int corrections) {
    int n, i, played = 0;
    for (n = 0; n < rounds; n++) {
        int k;
        begin((int)(net_random() % 200), (int)(net_random() % 150), 0, 0);
        sim.no_corrections = !corrections;
        for (k = 0; k < 40; k++) {
            i = (int)(net_random() % 8);
            switch (net_random() % 7) {
                case 0:
                case 1:
                    if (sim.p[i].held) sim_join(&sim.p[i], net_random() % 2 ? 1 : (sim_drop(&sim.p[i], 0), 0));
                    else if (!sim.p[i].online && sim.p[i].status != LUDPORT_SESSION_CONNECTING) enter(i);
                    break;
                case 2:
                    if (sim.p[i].online || sim.p[i].held) ludport_lobby_leave(&d[i].lobby);
                    break;
                case 3:
                    if (sim.p[i].online) sim_drop(&sim.p[i], 1);
                    break;
                case 4:
                    if (sim.p[i].online) ludport_lobby_ready(&d[i].lobby, (int)(net_random() % 3) != 0);
                    break;
                default:
                    for (i = 0; i < 8; i++) {
                        if (!sim.p[i].online || !ludport_room_i_lead(&d[i].room)) continue;
                        if (status(i) == LUDPORT_LOBBY_WAITING) ludport_lobby_start(&d[i].lobby, clock_of(i), (int)(net_random() % 1500), 1 + (int)(net_random() % 3));
                        else if (net_random() % 2) ludport_lobby_finish(&d[i].lobby);
                    }
            }
            run((int)(net_random() % 400));
        }
        for (i = 0; i < 8; i++)
            if (sim.p[i].held) sim_drop(&sim.p[i], 0); /* 30 seconds are over */
        run(5500);
        agree();
        for (i = 0; i < 8; i++) {
            if (!sim.p[i].online) continue;
            CHECK(status(i) == LUDPORT_LOBBY_WAITING || status(i) == LUDPORT_LOBBY_PLAYING || status(i) == LUDPORT_LOBBY_WATCHING);
            played += status(i) == LUDPORT_LOBBY_PLAYING;
        }
        if (failures) {
            printf("  in round %d\n", n);
            return;
        }
    }
    printf("  %d rooms where anything happens: everybody agreed every time (%d were playing)\n", rounds, played);
    CHECK(played > rounds / 4);
}

static void damaged(void) {
    static const char *const texts[] = {
        "{\"t\":\"welcome\",\"you\":\"p_" "000000000000000000000001\",\"room\":\"TEST\",\"host\":\"\",\"players\":{\"p_" "000000000000000000000001\":{\"name\":\"P\","
        "\"state\":{\"_ready\":1}}},\"shared\":{\"_round\":{\"n\":1,\"on\":1,\"min\":2}},\"limits\":{\"maxPlayers\":8},\"format\":3}",
        "{\"t\":\"joined\",\"player\":{\"id\":\"p_" "000000000000000000000002\",\"name\":\"Q\"},\"at\":0,\"host\":\"\"}",
        "{\"t\":\"left\",\"player\":\"p_" "000000000000000000000002\",\"host\":\"p_" "000000000000000000000001\"}",
        "{\"t\":\"state\",\"from\":\"server\",\"shared\":{\"_round\":{\"n\":65535,\"on\":1,\"min\":2},\"_go\":{\"at\":5,\"in\":3000}}}",
        "{\"t\":\"rooms\",\"rooms\":{\"AAAAA\":{\"players\":3,\"maxPlayers\":4,\"region\":\"eu\",\"format\":3}},\"regions\":{\"eu\":\"Europe\"}}",
        "{\"t\":\"away\",\"player\":\"p_" "000000000000000000000002\"}"};
    int i, k, read = 0;
    begin(20, 0, 0, 0);
    enter_all(2);
    for (i = 0; i < 200000; i++) {
        read += deliver_damaged(on_message, texts[net_random() % 6], &d[0]);
        for (k = 0; k < LUDPORT_ROOM_PLAYERS; k++)
            if (d[0].room.players[k].used) CHECK(memchr(d[0].room.players[k].name, 0, 32) && d[0].room.players[k].order < 16);
        CHECK(d[0].room.leader < LUDPORT_ROOM_PLAYERS && d[0].room.me < LUDPORT_ROOM_PLAYERS && d[0].lobby.room_count <= LUDPORT_LOBBY_ROOMS);
        if (i % 16 == 0) ludport_lobby_update(&d[0].lobby, clock_of(0));
        if (i % 1000 == 0) sim_step(1000);
    }
    printf("  200,000 damaged messages, %d of them readable\n", read);
}

/* The 17th player, a name that is too long, and the order in a room that didn't fit the welcome. */
static void big_room(void) {
    static char text[4000];
    ludport_room *r = &d[0].room;
    int i, n;
    begin(20, 0, 0, 0);
    deliver_text(on_message, "{\"t\":\"welcome\",\"you\":\"p_" "000000000000000000000003\",\"room\":\"BIG\",\"host\":\"\",\"players\":{"
                             "\"p_" "000000000000000000000001\":{\"name\":\"P\",\"state\":{}},\"p_" "000000000000000000000003\":{\"name\":\"me\",\"state\":{}}},"
                             "\"shared\":{},\"limits\":{\"maxPlayers\":20}}", &d[0]);
    deliver_text(on_message, "{\"t\":\"joined\",\"player\":{\"id\":\"p_" "000000000000000000000002\",\"name\":\"late\"},\"at\":1,\"host\":\"\"}", &d[0]);
    CHECK(r->count == 3 && r->players[ludport_room_find(r, "p_" "000000000000000000000002")].order == 1);
    CHECK(r->players[r->me].order == 2 && r->players[r->leader].order == 0);
    for (i = 4; i <= 18; i++) {
        snprintf(text, sizeof(text), "{\"t\":\"joined\",\"player\":{\"id\":\"p_%024d\",\"name\":\"\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\303\244\"},\"host\":\"\"}", i);
        deliver_text(on_message, text, &d[0]);
    }
    CHECK(r->count == 18 && r->unlisted == 2 && r->seats == 20);
    n = (int)strlen(r->players[ludport_room_find(r, "p_" "000000000000000000000004")].name);
    CHECK(n == 30); /* whole characters only */
    deliver_text(on_message, "{\"t\":\"left\",\"player\":\"p_" "000000000000000000000018\",\"host\":\"\"}", &d[0]);
    CHECK(r->count == 17 && r->unlisted == 1);
    deliver_text(on_message, "{\"t\":\"left\",\"player\":\"p_" "000000000000000000000001\",\"host\":\"\"}", &d[0]);
    CHECK(r->count == 16 && strcmp(r->players[r->leader].id, "p_" "000000000000000000000002") == 0);
    deliver_text(on_message, "{\"t\":\"host\",\"host\":\"p_" "000000000000000000000005\"}", &d[0]);
    CHECK(strcmp(r->players[r->leader].id, "p_" "000000000000000000000005") == 0);
}

int main(void) {
    whole_round(20, 10, 0, 0, 60);
    whole_round(100, 100, 0, 0, 100);
    whole_round(60, 40, 6000, 800, 100);
    joining_late();
    kept_world();
    stopping_the_countdown();
    leader_leaves_countdown(4, 2, 1, 0);
    leader_leaves_countdown(4, 2, 1, 1);
    leader_leaves_countdown(4, 4, 0, 0);
    leader_leaves_countdown(4, 4, 0, 1);
    leaving_a_round();
    nobody_plays();
    finding_rooms();
    big_room();
    anything_goes(getenv("LONG") ? 5000 : 300, 1);
    anything_goes(getenv("LONG") ? 5000 : 300, 0);
    damaged();
    printf("  player list %u bytes, lobby %u bytes\n", (unsigned)sizeof(ludport_room), (unsigned)sizeof(ludport_lobby));
    printf(failures ? "test_lobby FAILED\n" : "test_lobby passed\n");
    return failures != 0;
}

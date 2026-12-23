/* Host test for ludport_clock: eight devices whose own clocks differ, with delay, uneven delay, stalls, dropouts, sleep,
 * an older server and damaged messages (run with: make test). It prints how far apart the devices are. */
#include "test_net.h"

#include "ludport_clock.h"

static ludport_clock clocks[NET_PLAYERS];
static ludport_ms shown[NET_PLAYERS]; /* the last time each device gave */
static int asleep[NET_PLAYERS];
static int apart; /* the most two devices differed */
static int gone; /* the room is another one than the devices still believe */

static void on_message(const ludport_message *m, void *user) {
    int i = (int)(size_t)user;
    ludport_clock_on_message(&clocks[i], m, sim_clock(&sim.p[i]));
}

static void begin(int delay, int uneven, int stall_every, int stall) {
    int i;
    sim_start(delay, uneven, stall_every, stall);
    for (i = 0; i < NET_PLAYERS; i++) {
        sim.p[i].skew = net_random();
        sim.p[i].drift = (int)(net_random() % 200) - 100; /* crystals are off by up to 100 millionths */
        sim.p[i].on_message = on_message;
        sim.p[i].user = (void *)(size_t)i;
        ludport_clock_init(&clocks[i], &sim.p[i].net);
        shown[i] = 0;
        asleep[i] = 0;
    }
}

static ludport_ms room_time(void) { return sim.now - sim.opened; }

/* One frame on every device. Returns how far the ready ones are apart from the room's real time, at most. */
static int frame(int *largest_step) {
    int i, worst = 0, low = 0, high = 0, ready = 0;
    sim_step(16 + (int)(sim.now & 1));
    for (i = 0; i < NET_PLAYERS; i++) {
        ludport_ms now = sim_clock(&sim.p[i]), t;
        if (asleep[i]) continue;
        ludport_clock_update(&clocks[i], now);
        t = ludport_clock_time(&clocks[i], now);
        CHECK(ludport_ms_until(shown[i], t) >= 0 || !clocks[i].known); /* never back */
        if (ludport_clock_ready(&clocks[i])) {
            int off = ludport_ms_until(room_time(), t);
            if (!ready || off < low) low = off;
            if (!ready++ || off > high) high = off;
            off = abs(off);
            if (off > worst) worst = off;
            if (!gone) CHECK(off <= ludport_clock_error(&clocks[i]) + 6); /* what it says about itself is true; 6: drift in 10 s */
            if (largest_step && shown[i] && ludport_ms_until(shown[i], t) > *largest_step)
                *largest_step = ludport_ms_until(shown[i], t);
        }
        shown[i] = t;
    }
    if (high - low > apart) apart = high - low;
    return worst;
}

static void networks(void) {
    static const struct { const char *name; int delay, uneven, every, stall, most; } n[] = {
        {"close by, 20 ms", 20, 5, 0, 0, 10},
        {"normal, 50 ms, uneven 30", 50, 30, 0, 0, 25},
        {"far, 150 ms, uneven 60", 150, 60, 0, 0, 40},
        {"bad Wi-Fi, 60 ms, uneven 120", 60, 120, 0, 0, 50},
        {"stalls of 400 ms every 3 s", 50, 30, 3000, 400, 50},
    };
    int k, i, f;
    for (k = 0; k < 5; k++) {
        int worst = 0, step = 0, ready_after = 0;
        apart = 0;
        begin(n[k].delay, n[k].uneven, n[k].every, n[k].stall);
        for (i = 0; i < NET_PLAYERS; i++) sim_join(&sim.p[i], 0);
        for (f = 0; f < 60 * 120; f++) {
            int off = frame(f > 120 ? &step : NULL), ready = 0;
            if (off > worst) worst = off;
            for (i = 0; i < NET_PLAYERS; i++) ready += ludport_clock_ready(&clocks[i]);
            if (ready < NET_PLAYERS) ready_after = (f + 1) * 33 / 2;
        }
        printf("  %-30s most off %2d ms, two devices most apart %2d ms, all ready after %4d ms, largest step %d ms\n", n[k].name, worst,
               apart, ready_after, step);
        CHECK(worst <= n[k].most);
        CHECK(ready_after < 2500);
        CHECK(step <= 20); /* frames are 16 and 17 ms */
        for (i = 0; i < NET_PLAYERS; i++) CHECK(sim.p[i].refused == 0);
    }
}

/* Everybody counts down to the same moment; so does a player who joins in the middle of it. */
static void start_together(int old_server) {
    int i, f, first = 0, last = 0;
    ludport_ms began[NET_PLAYERS] = {0};
    int32_t left;
    begin(50, 30, 0, 0);
    sim.old_server = old_server;
    for (i = 0; i < NET_PLAYERS - 1; i++) sim_join(&sim.p[i], 0);
    CHECK(ludport_clock_start_in(&clocks[0], sim_clock(&sim.p[0]), 3000) == LUDPORT_SESSION_NOT_ONLINE); /* no welcome yet */
    for (f = 0; f < 120; f++) frame(NULL);
    for (i = 0; i < NET_PLAYERS - 1; i++) {
        CHECK(ludport_clock_state(&clocks[i]) == (old_server ? LUDPORT_CLOCK_NO_SERVER_TIME : LUDPORT_CLOCK_READY));
        CHECK(!ludport_clock_start_left(&clocks[i], sim_clock(&sim.p[i]), &left));
    }
    CHECK(ludport_clock_start_in(&clocks[0], sim_clock(&sim.p[0]), 3000) == LUDPORT_SESSION_OK);
    for (f = 0; f < 300; f++) {
        if (f == 60) sim_join(&sim.p[NET_PLAYERS - 1], 0);
        frame(NULL);
        for (i = 0; i < NET_PLAYERS; i++)
            if (!began[i] && ludport_clock_start_left(&clocks[i], sim_clock(&sim.p[i]), &left) && left <= 0) began[i] = room_time();
    }
    for (i = 0; i < NET_PLAYERS; i++) {
        int off = ludport_ms_until(began[0], began[i]);
        if (old_server && i == NET_PLAYERS - 1) {
            CHECK(began[i] != 0); /* can't know how long ago: it has begun */
            continue;
        }
        CHECK(began[i] != 0);
        if (off < first) first = off;
        if (off > last) last = off;
    }
    printf("  start together%s: %d ms between the first and the last\n", old_server ? ", older server" : "", last - first);
    CHECK(last - first <= (old_server ? 200 : 50));
    CHECK(ludport_clock_start_clear(&clocks[0]) == LUDPORT_SESSION_OK);
    for (f = 0; f < 20; f++) frame(NULL);
    for (i = 0; i < NET_PLAYERS; i++) CHECK(!ludport_clock_start_left(&clocks[i], sim_clock(&sim.p[i]), &left));
}

/* A dropout with the same seat, then a PSP that slept: its clock stood still for a minute. */
static void dropout_and_sleep(void) {
    int i, f, worst = 0;
    int32_t left;
    begin(50, 30, 0, 0);
    for (i = 0; i < NET_PLAYERS; i++) sim_join(&sim.p[i], 0);
    for (f = 0; f < 120; f++) frame(NULL);
    CHECK(ludport_clock_start_in(&clocks[0], sim_clock(&sim.p[0]), 60000) == LUDPORT_SESSION_OK);
    for (f = 0; f < 30; f++) frame(NULL);
    sim_drop(&sim.p[1], 1);
    for (f = 0; f < 300; f++) frame(NULL);
    CHECK(ludport_clock_time(&clocks[1], sim_clock(&sim.p[1])) != 0); /* goes on meanwhile */
    sim_join(&sim.p[1], 1);
    for (f = 0; f < 10; f++) frame(NULL);
    CHECK(ludport_clock_state(&clocks[1]) == LUDPORT_CLOCK_MEASURING);
    for (f = 0; f < 60; f++) frame(NULL);
    CHECK(ludport_clock_ready(&clocks[1]));
    CHECK(ludport_clock_start_left(&clocks[1], sim_clock(&sim.p[1]), &left));
    CHECK(abs(ludport_ms_until(room_time(), clocks[1].start_at) - left) < 50); /* the start survived it */

    asleep[2] = 1;
    for (f = 0; f < 1800; f++) {
        ludport_ms before = sim_clock(&sim.p[2]);
        frame(NULL);
        sim.p[2].skew -= sim_clock(&sim.p[2]) - before; /* its clock stands still */
    }
    asleep[2] = 0;
    sim.p[2].skew += 1500; /* and it notices a little of the time */
    for (f = 0; f < 90; f++) frame(NULL);
    CHECK(ludport_clock_ready(&clocks[2]));
    for (f = 0; f < 300; f++) {
        int off = frame(NULL);
        if (off > worst) worst = off;
    }
    CHECK(worst <= 30);
}

/* The same code, but the room was closed and opened anew: its time starts over. And another room. */
static void new_room(void) {
    int f;
    char other[] = "{\"t\":\"welcome\",\"room\":\"OTHER\",\"shared\":{\"_go\":{\"at\":5,\"in\":3}}}";
    begin(50, 0, 0, 0);
    sim_join(&sim.p[0], 0);
    for (f = 0; f < 1200; f++) frame(NULL);
    CHECK(ludport_clock_time(&clocks[0], sim_clock(&sim.p[0])) > 15000);
    sim_drop(&sim.p[0], 0);
    sim.opened = sim.now;
    gone = 1;
    sim_join(&sim.p[0], 0);
    for (f = 0; f < 120; f++) {
        shown[0] = 0;
        frame(NULL);
        if (ludport_clock_state(&clocks[0]) == LUDPORT_CLOCK_MEASURING) gone = 0;
    }
    CHECK(!gone);
    CHECK(ludport_clock_ready(&clocks[0]) && ludport_clock_time(&clocks[0], sim_clock(&sim.p[0])) < 3000);
    deliver_text(on_message, other, (void *)0);
    CHECK(ludport_clock_time(&clocks[0], sim_clock(&sim.p[0])) == 0);
    sim_drop(&sim.p[0], 0);
    clocks[0].net = &sim.p[0].net;
}

/* A room that keeps its world was closed and opened again: its time starts over, but the last start is still in there. */
static void kept_world(void) {
    int f;
    int32_t left;
    begin(50, 30, 0, 0);
    sim_join(&sim.p[0], 0);
    for (f = 0; f < 1200; f++) frame(NULL);
    CHECK(ludport_clock_start_in(&clocks[0], sim_clock(&sim.p[0]), 3000) == LUDPORT_SESSION_OK);
    for (f = 0; f < 300; f++) frame(NULL);
    CHECK(ludport_clock_start_left(&clocks[0], sim_clock(&sim.p[0]), &left) && left <= 0);
    sim_drop(&sim.p[0], 0);
    asleep[0] = 1; /* out of it from here on */
    sim.opened = sim.now;
    ludport_clock_init(&clocks[1], &sim.p[1].net);
    sim_join(&sim.p[1], 0);
    for (f = 0; f < 120; f++) {
        shown[1] = 0;
        frame(NULL);
    }
    CHECK(ludport_clock_ready(&clocks[1]));
    for (f = 0; f < 1800; f++) { /* also when the new time gets to the old start */
        CHECK(ludport_clock_start_left(&clocks[1], sim_clock(&sim.p[1]), &left) && left <= 0);
        frame(NULL);
    }
    CHECK(ludport_clock_start_in(&clocks[1], sim_clock(&sim.p[1]), 3000) == LUDPORT_SESSION_OK);
    CHECK(ludport_clock_start_left(&clocks[1], sim_clock(&sim.p[1]), &left) && left > 2900 && left <= 3000);
}

/* Hostile or broken messages: no crash, never back, and the time stays right. */
static void damaged(void) {
    static const char *const bad[] = {
        "{\"t\":\"pong\"}", "{\"t\":\"pong\",\"n\":-1,\"time\":5,\"sent\":1,\"got\":2}",
        "{\"t\":\"pong\",\"n\":4000000000,\"time\":\"x\",\"sent\":null,\"got\":{}}", "{\"t\":\"pong\",\"n\":[1]}",
        "{\"t\":\"state\"}", "{\"t\":\"state\",\"shared\":null}", "{\"t\":\"state\",\"shared\":{\"_go\":[]}}",
        "{\"t\":\"state\",\"shared\":{\"_go\":{\"at\":4000000000,\"in\":-5}}}",
        "{\"t\":\"state\",\"shared\":{\"_go\":{\"in\":4000000000}}}", "{\"t\":\"state\",\"shared\":{\"_go\":\"soon\"}}",
        "{\"t\":\"state\",\"shared\":[1,2]}", "{\"t\":\"state\",\"shared\":{\"_go\":{\"at\":1500.5,\"in\":2}}}"};
    int f, i, worst = 0;
    int32_t left;
    begin(50, 30, 0, 0);
    for (i = 0; i < NET_PLAYERS; i++) sim_join(&sim.p[i], 0);
    for (f = 0; f < 60 * 60; f++) {
        char text[200];
        int off;
        i = (int)(net_random() % NET_PLAYERS);
        if (net_random() % 2) deliver_text(on_message, bad[net_random() % 12], (void *)(size_t)i);
        else deliver_damaged(on_message, bad[net_random() % 12], (void *)(size_t)i);
        /* The right number, sent and got at impossible times. */
        snprintf(text, sizeof(text), "{\"t\":\"pong\",\"n\":%lu,\"time\":%u,\"sent\":%u,\"got\":%u}", clocks[i].number, net_random(),
                 ((unsigned)sim_clock(&sim.p[i]) + 1000u + net_random() % 100000u) & 0x7fffffffu,
                 ((unsigned)sim_clock(&sim.p[i]) + 900u) & 0x7fffffffu);
        deliver_text(on_message, text, (void *)(size_t)i);
        ludport_clock_start_left(&clocks[i], sim_clock(&sim.p[i]), &left);
        off = frame(NULL);
        if (off > worst) worst = off;
    }
    CHECK(worst <= 30);
}

int main(void) {
    networks();
    start_together(0);
    start_together(1);
    dropout_and_sleep();
    new_room();
    kept_world();
    damaged();
    printf("  %u bytes\n", (unsigned)sizeof(ludport_clock));
    puts(failures ? "test_clock FAILED" : "test_clock passed");
    return failures ? 1 : 0;
}

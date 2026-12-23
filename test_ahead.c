/* Host test for ludport_ahead with the sender and the clock on a simulated network: how far from its real place a fast car
 * is drawn, next to ludport_smooth; stopping, teleports, angles, players without times, reopened rooms and damaged
 * messages (run with: make test). */
#include <math.h>

#include "ludport_ahead.h"
#include "ludport_smooth.h"
#include "test_net.h"

#define PI 3.14159265358979f

typedef struct {
    ludport_clock clock;
    ludport_sender sender;
    ludport_send_value values[4];
    ludport_ahead ahead;   /* the other player, both ways */
    ludport_smooth smooth;
    float raw[3], hp;
    int updates, rests; /* received; and those with nothing but a time */
} game;
static game games[2];

static ludport_ms here(int i) { return sim_clock(&sim.p[i]); }

static void on_message(const ludport_message *m, void *user) {
    int me = (int)(size_t)user;
    game *g = &games[me];
    ludport_player p = {0};
    ludport_clock_on_message(&g->clock, m, here(me));
    ludport_sender_on_message(&g->sender, m, here(me));
    while (ludport_next_player(m, &p)) {
        if (strcmp(p.id, sim.p[1 - me].id) != 0) continue;
        ludport_as_float(ludport_get(p.state, "x"), &g->raw[0]);
        ludport_as_float(ludport_get(p.state, "y"), &g->raw[1]);
        ludport_as_float(ludport_get(p.state, "a"), &g->raw[2]);
        ludport_as_float(ludport_get(p.state, "hp"), &g->hp);
        g->updates++;
        if (ludport_count(p.state) == 1 && ludport_get(p.state, LUDPORT_ROOM_TIME_KEY).p) g->rests++;
        ludport_ahead_add(&g->ahead, g->raw, p.state, here(me));
        ludport_smooth_add(&g->smooth, g->raw, here(me));
    }
}

static void set_up(int delay, int uneven, int stall_every, int stall, int times) {
    static const char *const keys[] = {"x", "y", "a", "hp"};
    int i, k;
    memset(games, 0, sizeof(games));
    sim_start(delay, uneven, stall_every, stall);
    sim.p[1].skew = 123456789u;
    sim.p[1].drift = 60;
    for (i = 0; i < 2; i++) {
        game *g = &games[i];
        ludport_clock_init(&g->clock, &sim.p[i].net);
        ludport_sender_init(&g->sender, &sim.p[i].net, g->values, 4);
        for (k = 0; k < 4; k++) ludport_sender_number(&g->sender, keys[k], 2, LUDPORT_SEND_NORMAL);
        if (times) ludport_ahead_send_times(&g->sender, &g->clock);
        ludport_ahead_init(&g->ahead, &g->clock, 3, 1u << 2);
        ludport_ahead_snap(&g->ahead, 40.0f);
        ludport_smooth_init(&g->smooth, 3, 1u << 2);
        ludport_smooth_ahead(&g->smooth, 100);
        sim.p[i].on_message = on_message;
        sim.p[i].user = (void *)(size_t)i;
        sim_join(&sim.p[i], 0);
    }
}

/* One frame of 16 or 17 ms with player 0's car at v; hp stays. */
static void frame(const float *v) {
    static int n;
    int i, k;
    sim_step(n++ % 3 ? 17 : 16);
    for (i = 0; i < 2; i++) {
        for (k = 0; k < 3; k++) ludport_sender_set(&games[i].sender, k, i == 0 ? v[k] : 5.0f);
        ludport_sender_set(&games[i].sender, 3, 100.0f);
        ludport_clock_update(&games[i].clock, here(i));
        ludport_sender_update(&games[i].sender, here(i));
    }
}

/* Metres on a lap: straights of 200 m, 26 to 55 m/s and back (200 km/h), and
 * half circles of 60 m radius at 26 m/s. */
static float lap_speed, lap_at;
static void lap(float seconds, float *v) {
    const float r = 60.0f, l = 200.0f, c = PI * 60.0f;
    float u = lap_at, th, q;
    if (u < l || (u >= l + c && u < 2 * l + c)) {
        q = u < l ? u : u - l - c;
        lap_speed = 26.0f + 29.0f * sinf(PI * q / l);
        v[0] = u < l ? q : l - q;
        v[1] = u < l ? 0.0f : 2 * r;
        v[2] = u < l ? 0.0f : PI;
    } else {
        lap_speed = 26.0f;
        th = (u < l + c ? u - l : u - 2 * l - c) / r;
        v[0] = u < l + c ? l + r * sinf(th) : -r * sinf(th);
        v[1] = u < l + c ? r - r * cosf(th) : r + r * cosf(th);
        v[2] = u < l + c ? th : th - PI;
    }
    lap_at += lap_speed * seconds;
    if (lap_at >= 2 * (l + c)) lap_at -= 2 * (l + c);
}

static float apart(const float *a, const float *b) { return hypotf(a[0] - b[0], a[1] - b[1]); }

static void cars(const char *name, int delay, int uneven, int stall_every, int stall, float most) {
    float real[3], now[3] = {0}, late[3] = {0}, sum = 0, sum_late = 0, worst = 0, turn = 0, jump = 0, before[3] = {0};
    int f, n = 0;
    set_up(delay, uneven, stall_every, stall, 1);
    lap_at = 0;
    for (f = 0; f < 60 * 60; f++) {
        lap(1.0f / 60.0f, real);
        frame(real);
        if (f < 180) continue;
        CHECK(ludport_ahead_read(&games[1].ahead, here(1), now) == 1);
        ludport_smooth_read(&games[1].smooth, here(1), late);
        CHECK(now[2] >= -PI && now[2] <= PI);
        if (n++ > 0 && apart(now, before) > jump) jump = apart(now, before);
        memcpy(before, now, sizeof(before));
        sum += apart(now, real);
        sum_late += apart(late, real);
        if (apart(now, real) > worst) worst = apart(now, real);
        if (fabsf(remainderf(now[2] - real[2], 2 * PI)) > turn) turn = fabsf(remainderf(now[2] - real[2], 2 * PI));
    }
    printf("  %-22s average %.2f m off (ludport_smooth %.2f), worst %.2f m, angle %.2f, largest step %.2f m\n", name, (double)(sum / (float)n),
           (double)(sum_late / (float)n), (double)worst, (double)turn, (double)jump);
    CHECK(sum / (float)n < most);
    CHECK(sum < sum_late / 5);
    CHECK(jump < 3.0f); /* 0.92 m is a frame at full speed */
    CHECK(sim.p[0].refused == 0);
}

static void stops(void) {
    float v[3] = {0, 0, 0}, out[3];
    int f, rests, updates;
    float furthest = 0;
    set_up(25, 10, 0, 0, 1);
    for (f = 0; f < 240; f++) {
        v[0] += 0.5f; /* 30 m/s */
        frame(v);
    }
    rests = games[1].rests;
    for (f = 0; f < 60; f++) {
        frame(v);
        ludport_ahead_read(&games[1].ahead, here(1), out);
        if (out[0] - v[0] > furthest) furthest = out[0] - v[0];
    }
    CHECK(furthest < 6.0f);
    CHECK(fabsf(out[0] - v[0]) < 0.02f); /* and it stands where it is */
    CHECK(games[1].rests == rests + 1); /* said once */
    updates = games[1].updates;
    for (f = 0; f < 300; f++) frame(v);
    CHECK(games[1].updates == updates); /* standing still sends nothing */
    /* Driving on after a rest starts at the right speed, without a jump. */
    for (f = 0; f < 60; f++) {
        v[0] += 0.5f;
        frame(v);
        ludport_ahead_read(&games[1].ahead, here(1), out);
        CHECK(out[0] <= v[0] + 1.0f);
    }
    CHECK(fabsf(out[0] - v[0]) < 0.6f);
}

/* What the leader sends for everybody goes on while their own car stands: the others still hear about the rest. */
static void stops_while_leading(void) {
    float v[3] = {0, 0, 0}, out[3];
    ludport_send_value values[5];
    int f, ball, look;
    set_up(25, 0, 0, 0, 1);
    memcpy(values, games[0].values, sizeof(games[0].values));
    games[0].sender.values = values;
    games[0].sender.capacity = 5;
    ball = ludport_sender_number(&games[0].sender, "ball", 0, LUDPORT_SEND_NORMAL);
    ludport_sender_shared(&games[0].sender, ball);
    look = 3;
    for (f = 0; f < 300; f++) {
        if (f < 240) v[0] += 0.5f;
        ludport_sender_set(&games[0].sender, ball, (float)f);
        ludport_sender_set(&games[0].sender, look, 100.0f);
        frame(v);
    }
    ludport_ahead_read(&games[1].ahead, here(1), out);
    CHECK(fabsf(out[0] - v[0]) < 0.02f);
}

static ludport_value state_of(const char *text) { return ludport_values_read(values_of(text)); }
static void add(ludport_ahead *a, float x, float y, float angle, const char *state, ludport_ms now) {
    float v[3];
    v[0] = x, v[1] = y, v[2] = angle;
    ludport_ahead_add(a, v, state_of(state), now);
}

static void by_hand(void) {
    static ludport_clock clock;
    ludport_ahead a;
    float out[3] = {7, 7, 7}, bad[3] = {0, 0, 0};
    memset(&clock, 0, sizeof(clock));
    clock.known = 1; /* room time is this device's */
    ludport_ahead_init(&a, &clock, 3, 1u << 2);
    ludport_ahead_snap(&a, 100.0f);
    CHECK(ludport_ahead_read(&a, 1000, out) == 0 && out[0] == 7.0f);
    add(&a, 0, 0, 3.1f, "{\"_rt\":1000}", 1040);
    CHECK(ludport_ahead_read(&a, 1050, out) == 1 && out[0] == 0.0f);
    /* 10 in 50 ms, and an angle that goes on past pi the short way. */
    add(&a, 10, 0, -3.1f, "{\"_rt\":1050}", 1090);
    ludport_ahead_read(&a, 1090, out);
    CHECK(fabsf(out[0] - 0.0f) < 0.01f); /* nothing jumps when an update comes */
    ludport_ahead_read(&a, 2050, out);
    CHECK(fabsf(out[0] - 60.0f) < 0.01f); /* 250 ms further at most, and no correction is left */
    CHECK(out[2] > -PI && out[2] < -2.5f && fabsf(out[2] - (-3.1f + 5 * 0.0832f)) < 0.01f);
    /* Something else changed, such as health the server keeps: the movement goes on. */
    a.at = 2000, a.off_at = 2000;
    add(&a, 10, 0, -3.1f, "{\"hp\":75}", 2050);
    CHECK(a.at == 2000 && a.speed[0] > 0.19f);
    /* The same time again changes nothing, and what isn't a number is left out. */
    add(&a, 12, 0, 0, "{\"_rt\":2000}", 2050);
    CHECK(a.value[0] == 10.0f);
    bad[1] = NAN;
    ludport_ahead_add(&a, bad, state_of("{\"_rt\":2050}"), 2050);
    bad[1] = INFINITY;
    ludport_ahead_add(&a, bad, state_of("{\"_rt\":2050}"), 2050);
    CHECK(a.at == 2000);
    /* A teleport is shown at once and gives no speed. */
    add(&a, 500, 0, 0, "{\"_rt\":2060}", 2100);
    ludport_ahead_read(&a, 2100, out);
    CHECK(out[0] == 500.0f && a.speed[0] == 0.0f);
    /* So is a short one when the game says so. */
    ludport_ahead_jump(&a);
    add(&a, 520, 0, 0, "{\"_rt\":2110}", 2150);
    ludport_ahead_read(&a, 2150, out);
    CHECK(out[0] == 520.0f);
    /* Without a time, such as a place from the server: glides there and isn't carried on. */
    add(&a, 540, 0, 0, "{\"x\":540}", 2200);
    ludport_ahead_read(&a, 2200, out);
    CHECK(fabsf(out[0] - 520.0f) < 0.01f);
    ludport_ahead_read(&a, 2300, out);
    CHECK(fabsf(out[0] - (540.0f - 20.0f * expf(-1.0f))) < 0.01f);
    ludport_ahead_read(&a, 5000, out);
    CHECK(out[0] == 540.0f);
    /* After a long rest the way in between says nothing about the speed. */
    add(&a, 541, 0, 0, "{\"_rt\":5000}", 5000);
    add(&a, 560, 0, 0, "{\"_rt\":6000}", 6000);
    CHECK(a.speed[0] == 0.0f);
    /* The room was opened anew: its time began again. */
    add(&a, 5, 0, 0, "{\"_rt\":300}", 6100);
    CHECK(a.at == 300 && a.speed[0] == 0.0f);
    /* Impossible times and values from another player's changed game. */
    add(&a, 6, 0, 0, "{\"_rt\":-5}", 6200);
    CHECK(a.at == -1);
    add(&a, 7, 0, 0, "{\"_rt\":1e300}", 6200);
    add(&a, 8, 0, 0, "{\"_rt\":\"now\"}", 6200);
    add(&a, 9, 0, 0, "{\"_rt\":2147483647}", 6200);
    ludport_ahead_read(&a, 6300, out);
    CHECK(isfinite(out[0]) && fabsf(out[0] - 9.0f) < 1.5f);
    ludport_ahead_reset(&a);
    CHECK(ludport_ahead_read(&a, 6300, out) == 0);
}

/* Before the clock is ready, and in a game that doesn't send times. */
static void without_times(void) {
    float v[3] = {0, 0, 0}, out[3], furthest = 0;
    int f;
    set_up(25, 10, 0, 0, 0);
    for (f = 0; f < 300; f++) {
        if (f < 240) v[0] += 0.5f;
        frame(v);
        if (f > 60 && ludport_ahead_read(&games[1].ahead, here(1), out) && out[0] > v[0] + furthest) furthest = out[0] - v[0];
    }
    CHECK(games[1].rests == 0);
    CHECK(furthest < 0.02f);
    CHECK(fabsf(out[0] - v[0]) < 0.02f);
}

/* A dropout in the middle: the same seat or a new one, everything goes on. */
static void dropout(int same_seat) {
    float real[3], out[3];
    int f;
    set_up(30, 20, 0, 0, 1);
    lap_at = 0;
    for (f = 0; f < 600; f++) {
        lap(1.0f / 60.0f, real);
        frame(real);
        if (f == 300) sim_drop(&sim.p[0], same_seat);
        if (f == 330) sim_join(&sim.p[0], same_seat);
    }
    CHECK(ludport_ahead_read(&games[1].ahead, here(1), out) && apart(out, real) < 1.5f);
}

static void damaged(void) {
    static const char *const messages[] = {
        "{\"t\":\"state\",\"from\":\"p_1\",\"players\":{\"%s\":{\"x\":5,\"y\":3,\"a\":1,\"_rt\":1200}}}",
        "{\"t\":\"state\",\"from\":\"p_1\",\"players\":{\"%s\":{\"x\":1e300,\"y\":null,\"a\":9000000,\"_rt\":1201}}}",
        "{\"t\":\"state\",\"from\":\"p_1\",\"players\":{\"%s\":{\"_rt\":{\"a\":[]}}}}"};
    float out[3], v[3] = {1, 2, 3};
    char text[300];
    int i;
    set_up(25, 0, 0, 0, 1);
    for (i = 0; i < 60; i++) frame(v);
    for (i = 0; i < 20000; i++) {
        snprintf(text, sizeof(text), messages[net_random() % 3], sim.p[0].id);
        deliver_damaged(on_message, text, (void *)(size_t)1);
        if (ludport_ahead_read(&games[1].ahead, here(1) + net_random() % 2000u, out)) CHECK(isfinite(out[0]) && isfinite(out[1]) && isfinite(out[2]));
    }
}

int main(void) {
    cars("home connection", 15, 5, 0, 0, 0.5f);
    cars("uneven Wi-Fi", 30, 40, 1500, 120, 1.5f);
    cars("far away", 50, 20, 0, 0, 1.5f);
    stops();
    stops_while_leading();
    by_hand();
    without_times();
    dropout(0);
    dropout(1);
    damaged();
    printf("  %u bytes\n", (unsigned)sizeof(ludport_ahead));
    puts(failures ? "test_ahead FAILED" : "test_ahead passed");
    return failures ? 1 : 0;
}

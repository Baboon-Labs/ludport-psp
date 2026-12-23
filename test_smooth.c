/* Host test for ludport_smooth: uneven arrival, slow updates, teleports, angles, stalls, reused places and damaged
 * values (run with: make test). It prints the largest step per frame at each update rate. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_smooth.h"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            if (++failures > 20) exit(1);                                     \
        }                                                                     \
    } while (0)

#define PI 3.14159265358979f

static unsigned seed = 1;
static unsigned rnd(void) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) ^ (seed << 16); }

/* A car on a circle, 200 units a second and always turning: x, y and the way it faces. */
#define SPEED 200.0f
#define RADIUS 400.0f
static void car(double ms, float *v) {
    double a = ms * (double)(SPEED / RADIUS) / 1000.0;
    v[0] = (float)(cos(a) * (double)RADIUS);
    v[1] = (float)(sin(a) * (double)RADIUS);
    v[2] = (float)remainder(a, 2.0 * 3.14159265358979);
}

static float apart(const float *a, const float *b) { return hypotf(a[0] - b[0], a[1] - b[1]); }
static float turn(float a, float b) { return fabsf(remainderf(a - b, 2.0f * PI)); }

typedef struct {
    int from, rate; /* from this ms on, updates a second */
    int at_once;    /* changes to it at once, not in steps */
} pace;

typedef struct {
    float largest, smallest; /* step per frame, in units; a steady car makes 3.33 */
    float turn;              /* largest, radians */
    float off;               /* largest distance to the real path (not the real moment) */
    float behind;            /* average ms */
    int still;               /* the longest time it stood still, ms */
    int frames, faster, much; /* frames measured; with a step over 1.15 times and over 1.5 times the real one */
    float speed;             /* the largest speed, compared with the real one */
} result;

/* Frames of 16 and 17 ms. Everything arrives in order, as with TCP. Measured from `measure` ms on. */
static int with_times; /* hand over the sender's times */
static result drive(ludport_smooth *s, const pace *p, int paces, int uneven, int stall_every, int stall, int until, int measure) {
    static struct { int at, sent; float v[3]; } way[512];
    int last_t = 0, gap = 0;
    int first = 0, last = 0, next_send = 0, last_at = 0, t, frame = 0, now_pace = 0, still = 0, frames = 0;
    float shown[3] = {0}, before[3] = {0};
    result r = {0.0f, 1e9f, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0.0f};
    ludport_ms start = 0xfffff000u; /* the clock wraps on the way */
    for (t = 0; t < until; t += frame++ % 3 ? 17 : 16) {
        while (now_pace + 1 < paces && t >= p[now_pace + 1].from) now_pace++;
        if (t >= next_send) {
            int at = t + 60 + (uneven ? (int)(rnd() % (unsigned)(uneven + 1)) : 0);
            if (stall_every && at % stall_every < stall) at += stall - at % stall_every;
            if (at < last_at) at = last_at;
            last_at = at;
            car(t, way[last % 512].v);
            way[last % 512].sent = t % LUDPORT_SENT_ROUND;
            way[last++ % 512].at = at;
            /* As ludport_sender does: a longer gap comes in steps of 15%, a shorter one too. */
            if (gap == 0 || p[now_pace].at_once) gap = 1000 / p[now_pace].rate;
            else if (gap < 1000 / p[now_pace].rate) gap = gap * 115 / 100 < 1000 / p[now_pace].rate ? gap * 115 / 100 : 1000 / p[now_pace].rate;
            else gap = gap * 85 / 100 > 1000 / p[now_pace].rate ? gap * 85 / 100 : 1000 / p[now_pace].rate;
            next_send += gap;
            if (next_send < t) next_send = t;
        }
        for (; first < last && way[first % 512].at <= t; first++)
            ludport_smooth_add_sent(s, way[first % 512].v, with_times ? way[first % 512].sent : -1, start + (ludport_ms)t);
        if (ludport_smooth_read(s, start + (ludport_ms)t, shown) == LUDPORT_SMOOTH_EMPTY) continue;
        if (t >= measure) {
            float step = apart(shown, before), facing = turn(shown[2], before[2]);
            double real = (double)t * (double)(SPEED / RADIUS) / 1000.0, at = atan2((double)shown[1], (double)shown[0]);
            float speed = step / (SPEED * (float)(t - last_t) / 1000.0f);
            if (speed > r.speed) r.speed = speed;
            r.faster += speed > 1.155f;
            r.much += speed > 1.5f;
            if (step > r.largest) r.largest = step;
            if (step < r.smallest) r.smallest = step;
            if (facing > r.turn) r.turn = facing;
            if (fabsf(hypotf(shown[0], shown[1]) - RADIUS) > r.off) r.off = fabsf(hypotf(shown[0], shown[1]) - RADIUS);
            r.behind += (float)(remainder(real - at, 2.0 * 3.14159265358979) * 1000.0 * (double)(RADIUS / SPEED));
            still = step < 0.01f ? still + 17 : 0;
            if (still > r.still) r.still = still;
            frames++;
        }
        memcpy(before, shown, sizeof(before));
        last_t = t;
    }
    r.frames = frames;
    r.behind /= (float)(frames ? frames : 1);
    return r;
}

static void start_car(ludport_smooth *s) {
    ludport_smooth_init(s, 3, 1u << 2);
    ludport_smooth_snap(s, 250.0f);
}

static double percent(int part, int all) { return 100.0 * part / (all ? all : 1); }

/* 15, 5 and 2 updates a second, and some between. */
static void steady(void) {
    static const int rates[] = {30, 15, 10, 5, 4, 2};
    static const int unevens[] = {0, 30, 60, 120};
    int i, j;
    ludport_smooth s;
    printf("  %s\n", with_times ? "with sending times" : "without sending times");
    puts("  a steady car moves 3.20 units in a 16 ms frame and 3.40 in a 17 ms one");
    puts("  updates/s  uneven ms  largest step  over 115% speed  over 150%  behind ms  stood still ms");
    for (i = 0; i < 6; i++)
        for (j = 0; j < 4; j++) {
            pace p = {0, rates[i], 0};
            result r;
            start_car(&s);
            r = drive(&s, &p, 1, unevens[j], 0, 0, 600000, 8000);
            printf("  %9d  %9d  %12.2f  %13.2f %%  %7.2f %%  %9.0f  %14d\n", rates[i], unevens[j], (double)r.largest,
                   percent(r.faster, r.frames), percent(r.much, r.frames), (double)r.behind, r.still);
            CHECK(r.off < 13.0f); /* corners are cut by straight lines: 12.4 at 2 a second */
            if (with_times) {
                CHECK(r.turn < 0.011f);
                CHECK(r.faster == 0 && r.largest < 3.95f); /* never more than 15% faster than real */
                CHECK(r.still <= 100);
            } else {
                CHECK(r.largest < 3.4f * 3.5f && percent(r.much, r.frames) < 2.0);
                CHECK(r.still <= 120);
            }
        }
}

/* The sender slows down when the network is busy, and speeds up again. */
static void changing(int at_once) {
    static const int slow[] = {5, 2};
    int i;
    ludport_smooth s;
    for (i = 0; i < 2; i++) {
        pace p[3] = {{0, 15, 0}, {20000, 2, 0}, {40000, 15, 0}};
        result r;
        p[1].rate = slow[i];
        p[1].at_once = p[2].at_once = at_once;
        start_car(&s);
        r = drive(&s, p, 3, 30, 0, 0, 70000, 8000);
        printf("  15 -> %d -> 15 updates/s %s: largest step %.2f, %.2f %% of frames over 115%% speed, longest standstill %d ms\n",
               slow[i], at_once ? "at once" : "in steps", (double)r.largest, percent(r.faster, r.frames), r.still);
        CHECK(r.off < 13.0f);
        if (with_times) CHECK(r.faster == 0);
        else CHECK(r.largest < 3.4f * 4.0f);
        CHECK(r.still < (at_once ? 500 : with_times ? 1 : 400));
    }
}

/* Nothing arrives for a while, then everything at once. */
static void stalls(void) {
    static const int length[] = {300, 1000, 2000};
    int i;
    for (i = 0; i < 3; i++) {
        pace p = {0, 15, 0};
        ludport_smooth s;
        result r;
        start_car(&s);
        r = drive(&s, &p, 1, 30, 10000, length[i], 120000, 8000);
        printf("  %d ms stall every 10 s: largest step %.2f, %.2f %% of frames over 115%% speed, longest standstill %d ms\n",
               length[i], (double)r.largest, percent(r.faster, r.frames), r.still);
        CHECK(r.off < 13.0f);
        if (with_times) CHECK(r.largest < 3.4f * (length[i] > 600 ? 2.1f : 1.16f)); /* twice the speed after a long one */
        CHECK(r.still <= length[i] + 100);
    }
}

static void teleports(void) {
    ludport_smooth s;
    float v[3] = {0.0f, 0.0f, 0.0f}, out[3];
    ludport_ms t = 1000;
    int i;
    start_car(&s);
    CHECK(ludport_smooth_read(&s, t, out) == LUDPORT_SMOOTH_EMPTY);
    for (i = 0; i < 20; i++, t += 66) {
        v[0] += 10.0f;
        ludport_smooth_add(&s, v, t);
        ludport_smooth_read(&s, t, out);
    }
    v[0] = 2000.0f; /* further than the snap distance */
    ludport_smooth_add(&s, v, t);
    ludport_smooth_read(&s, t, out);
    CHECK(out[0] == 2000.0f);
    v[0] = 2010.0f; /* a small step, but the game says it's a jump */
    t += 66;
    ludport_smooth_jump(&s);
    ludport_smooth_add(&s, v, t);
    ludport_smooth_read(&s, t, out);
    CHECK(out[0] == 2010.0f);
    v[0] = 2020.0f; /* and only that one */
    t += 66;
    ludport_smooth_add(&s, v, t);
    ludport_smooth_read(&s, t, out);
    CHECK(out[0] < 2020.0f);
}

/* An angle over the edge at pi goes the short way, and always comes out between -pi and pi. */
static void angles(void) {
    ludport_smooth s;
    float v[1], out[1], before = 0.0f;
    ludport_ms t = 0;
    int i, frame;
    ludport_smooth_init(&s, 1, 1u);
    for (i = 0; i < 400; i++) {
        v[0] = (float)i * 0.3f; /* grows without end, as many games let it */
        ludport_smooth_add(&s, v, t);
        for (frame = 0; frame < 4; frame++, t += 16) {
            CHECK(ludport_smooth_read(&s, t, out) != LUDPORT_SMOOTH_EMPTY);
            CHECK(out[0] >= -PI && out[0] <= PI);
            if (i > 20) CHECK(turn(out[0], before) < 0.15f);
            before = out[0];
        }
    }
}

/* Something that stops ends exactly where it stopped, without sliding on; it starts again from there. */
static void stop_and_go(int ahead) {
    ludport_smooth s;
    float v[1] = {0.0f}, out[1], before;
    ludport_ms t = 0;
    int i, frame;
    ludport_smooth_init(&s, 1, 0);
    ludport_smooth_ahead(&s, ahead);
    for (i = 0; i < 30; i++) {
        v[0] += 10.0f;
        ludport_smooth_add(&s, v, t);
        for (frame = 0; frame < 4; frame++, t += 16) {
            ludport_smooth_read(&s, t, out);
            if (!ahead) CHECK(out[0] <= v[0]);
        }
    }
    for (frame = 0; frame < 300; frame++, t += 16) ludport_smooth_read(&s, t, out);
    CHECK(ludport_smooth_read(&s, t, out) == LUDPORT_SMOOTH_RESTING);
    CHECK(out[0] == v[0]);
    before = out[0];
    for (i = 0; i < 10; i++) {
        v[0] += 10.0f;
        ludport_smooth_add(&s, v, t);
        for (frame = 0; frame < 4; frame++, t += 16) {
            ludport_smooth_read(&s, t, out);
            CHECK(out[0] >= before - 0.001f || ahead);
            CHECK(fabsf(out[0] - before) < 10.0f); /* not all at once */
            before = out[0];
        }
    }
}

/* A new player in the place of one who left: nothing of the old one is left, the settings are. */
static void reused_place(void) {
    ludport_smooth s;
    float v[3] = {500.0f, 500.0f, 1.0f}, out[3] = {-1.0f, -1.0f, -1.0f};
    ludport_ms t = 0;
    int i;
    start_car(&s);
    ludport_smooth_ahead(&s, 80);
    for (i = 0; i < 20; i++, t += 66) {
        v[0] += 5.0f;
        ludport_smooth_add(&s, v, t);
        ludport_smooth_read(&s, t, out);
    }
    ludport_smooth_reset(&s);
    out[0] = -1.0f;
    CHECK(ludport_smooth_read(&s, t, out) == LUDPORT_SMOOTH_EMPTY && out[0] == -1.0f);
    v[0] = 490.0f; /* close to the old one: it must not glide there */
    ludport_smooth_add(&s, v, t);
    ludport_smooth_read(&s, t, out);
    CHECK(out[0] == 490.0f);
    CHECK(s.ahead == 80 && s.snap == 250.0f && s.values == 3 && s.angles == 4);
}

/* Any bytes as values, at any time: never a number that isn't one, and it finds its way back. */
static void damaged(void) {
    ludport_smooth s;
    float v[4], out[4];
    ludport_ms t = 0;
    int i, k;
    for (i = 0; i < 200000; i++) {
        if (i % 500 == 0) {
            ludport_smooth_init(&s, (int)(rnd() % 9) - 2, rnd());
            ludport_smooth_snap(&s, rnd() % 2 ? 100.0f : -1.0f);
            ludport_smooth_ahead(&s, (int)(rnd() % 600) - 100);
            ludport_smooth_most(&s, (int)(rnd() % 1200) - 100);
        }
        if (rnd() % 3 == 0) {
            for (k = 0; k < 4; k++) {
                unsigned bits = rnd();
                if (rnd() % 4) v[k] = (float)(int)(bits % 2000u) - 1000.0f;
                else memcpy(&v[k], &bits, sizeof(bits));
            }
            if (rnd() % 2) ludport_smooth_add_sent(&s, v, (int32_t)(rnd() % 1000000u), t);
            else ludport_smooth_add(&s, v, t);
        }
        if (rnd() % 50 == 0) ludport_smooth_jump(&s);
        t += rnd() % 40 == 0 ? rnd() : rnd() % 200; /* a PSP that slept: a clock that jumps, also backwards */
        for (k = 0; k < 4; k++) out[k] = 0.0f;
        ludport_smooth_read(&s, t, out);
        for (k = 0; k < 4; k++) CHECK(isfinite(out[k]));
        CHECK(s.count <= LUDPORT_SMOOTH_SAMPLES);
        CHECK(s.delay >= 0.0f && s.delay <= 3000.0f);
    }
    /* Good values again: within two seconds it's there. */
    ludport_smooth_reset(&s);
    for (k = 0; k < 4; k++) v[k] = 1.0f; /* also right for an angle */
    ludport_smooth_add(&s, v, t);
    ludport_smooth_read(&s, t + 2000, out);
    CHECK(out[0] == 1.0f);
}

int main(void) {
    for (with_times = 1; with_times >= 0; with_times--) {
        steady();
        changing(0);
        changing(1);
        stalls();
    }
    teleports();
    angles();
    stop_and_go(0);
    stop_and_go(100);
    reused_place();
    damaged();
    printf("  %u bytes for each moving thing\n", (unsigned)sizeof(ludport_smooth));
    puts(failures ? "test_smooth FAILED" : "test_smooth passed");
    return failures ? 1 : 0;
}

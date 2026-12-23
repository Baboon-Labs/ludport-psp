#include "ludport_ahead.h"

#include <string.h>

/* The same numbers as in the browser, Swift, Android and Godot libraries. */
#define MOST_AHEAD 250 /* ms a movement goes on without news */
#define FADE 100.0f    /* ms after which a third of a correction is left */
#define FADED 1000     /* ms after which nothing is */
#define STILL_GAP 400  /* updates further apart say nothing about the speed now: it stood still, or came back */
#define PI 3.14159265358979f
#define LARGEST 1e30f

/* ---------- sending ---------- */

static ludport_ms time_to_send(void *clock, ludport_ms now) {
    ludport_clock *c = (ludport_clock *)clock;
    return ludport_clock_ready(c) ? ludport_clock_time(c, now) : 0;
}

void ludport_ahead_send_times(ludport_sender *s, ludport_clock *c) {
    s->room_time = time_to_send;
    s->room_clock = c;
}

/* ---------- drawing ---------- */

void ludport_ahead_init(ludport_ahead *a, ludport_clock *c, int values, unsigned angles) {
    memset(a, 0, sizeof(*a));
    a->clock = c;
    a->values = (unsigned char)(values < 1 ? 1 : values > LUDPORT_AHEAD_VALUES ? LUDPORT_AHEAD_VALUES : values);
    a->angles = (unsigned char)(angles & ((1u << LUDPORT_AHEAD_VALUES) - 1u));
}

void ludport_ahead_snap(ludport_ahead *a, float distance) { a->snap = distance > 0.0f ? distance : 0.0f; }
void ludport_ahead_jump(ludport_ahead *a) { a->jump = 1; }
void ludport_ahead_reset(ludport_ahead *a) { a->some = a->jump = 0; }

/* The same angle between -pi and pi. */
static float turned(float a) {
    if (a >= -PI && a <= PI) return a;
    if (!(a > -1e6f && a < 1e6f)) return 0.0f;
    a -= 2.0f * PI * (float)(int32_t)(a / (2.0f * PI));
    return a > PI ? a - 2.0f * PI : a < -PI ? a + 2.0f * PI : a;
}

static int is_angle(const ludport_ahead *a, int k) { return a->angles >> k & 1; }

/* to - from for every value. Returns 1 when that is a teleport. */
static int steps(const ludport_ahead *a, const float *from, const float *to, float *out) {
    int k, far = 0;
    for (k = 0; k < a->values; k++) {
        out[k] = to[k] - from[k];
        if (is_angle(a, k)) out[k] = turned(out[k]);
        else if (a->snap > 0.0f && (out[k] > a->snap || out[k] < -a->snap)) far = 1;
    }
    return far;
}

/* Without corrections: the newest values, carried on from their time to now. */
static void moved(const ludport_ahead *a, ludport_ms now, float *out) {
    int32_t on = 0;
    int k;
    if (a->at >= 0 && a->clock->known) {
        on = ludport_ms_until((ludport_ms)a->at, ludport_clock_time(a->clock, now));
        on = on < 0 ? 0 : on > MOST_AHEAD ? MOST_AHEAD : on;
    }
    for (k = 0; k < a->values; k++) out[k] = a->value[k] + a->speed[k] * (float)on;
}

/* e to the power of -x, close enough for a fade, so that no game needs libm for it. */
static float fade(float x) {
    x /= 8.0f;
    x = 1.0f / (1.0f + x * (1.0f + x * (0.5f + x * (0.16667f + x * 0.041667f))));
    x *= x;
    x *= x;
    return x * x;
}

int ludport_ahead_read(const ludport_ahead *a, ludport_ms now, float *out) {
    int32_t since = ludport_ms_until(a->off_at, now);
    float left;
    int k;
    if (!a->some) return 0;
    moved(a, now, out);
    left = since >= FADED ? 0.0f : since <= 0 ? 1.0f : fade((float)since / FADE);
    for (k = 0; k < a->values; k++) {
        out[k] += a->off[k] * left;
        if (is_angle(a, k)) out[k] = turned(out[k]);
    }
    return 1;
}

void ludport_ahead_add(ludport_ahead *a, const float *values, ludport_value state, ludport_ms now) {
    float before[LUDPORT_AHEAD_VALUES], after[LUDPORT_AHEAD_VALUES], step[LUDPORT_AHEAD_VALUES];
    int k, had = a->some && !a->jump, far, news = !a->some || a->jump;
    long sent = -1;
    for (k = 0; k < a->values; k++) {
        if (!(values[k] > -LARGEST && values[k] < LARGEST)) return;
        if (a->some && values[k] != a->value[k]) news = 1;
    }
    if (ludport_as_int(ludport_get(state, LUDPORT_ROOM_TIME_KEY), &sent) != 0 || sent < 0 || sent > 0x7fffffffL) sent = -1;
    if (sent < 0 && !news) return; /* something else changed, such as health our server keeps */
    if (sent >= 0 && a->some && a->at >= 0) {
        if (sent == a->at) return;
        if (sent < a->at) had = 0; /* the room was opened anew */
    }
    if (had) ludport_ahead_read(a, now, before);
    far = steps(a, a->value, values, step);
    for (k = 0; k < a->values; k++) {
        int32_t passed = had && !far && sent >= 0 && a->at >= 0 ? (int32_t)sent - a->at : 0;
        a->speed[k] = passed > 0 && passed <= STILL_GAP ? step[k] / (float)passed : 0.0f;
        a->value[k] = values[k];
        a->off[k] = 0.0f;
    }
    a->at = (int32_t)sent;
    a->off_at = now;
    a->some = 1;
    a->jump = 0;
    if (!had) return;
    moved(a, now, after);
    if (!steps(a, after, before, step))
        for (k = 0; k < a->values; k++) a->off[k] = step[k];
}

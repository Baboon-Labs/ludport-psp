#include "ludport_smooth.h"

#include <string.h>

#define PI 3.14159265358979f
#define START_DELAY 100.0f
#define MOST_DELAY 750
#define STILL_MS 1000   /* without sending times: after a longer gap it had stood still */
#define LOST_MS 3000    /* further off than this, the sender's clock has jumped: a PSP that slept, or another player */
#define JUMPED_MS 500  /* the same, when it stood still and nobody sees a new start */
#define WAYS 32         /* updates after which a way that has become longer counts as the normal one */
#define FASTER 0.15f    /* catching up: movement is drawn at most this much faster */
#define SLOWER 0.15f    /* falling back: at most this much slower */
#define LARGEST 1e30f

void ludport_smooth_init(ludport_smooth *s, int values, unsigned angles) {
    memset(s, 0, sizeof(*s));
    s->values = (unsigned char)(values < 1 ? 1 : values > LUDPORT_SMOOTH_VALUES ? LUDPORT_SMOOTH_VALUES : values);
    s->angles = (unsigned char)(angles & ((1u << LUDPORT_SMOOTH_VALUES) - 1u));
    s->most = MOST_DELAY;
    s->delay = s->target = START_DELAY;
}

void ludport_smooth_snap(ludport_smooth *s, float distance) { s->snap = distance > 0.0f ? distance : 0.0f; }
void ludport_smooth_ahead(ludport_smooth *s, int ms) { s->ahead = (unsigned short)(ms < 0 ? 0 : ms > 250 ? 250 : ms); }
void ludport_smooth_most(ludport_smooth *s, int ms) {
    s->most = (unsigned short)(ms < 50 ? 50 : ms > MOST_DELAY ? MOST_DELAY : ms);
    if (s->target > (float)s->most) s->target = (float)s->most;
}
void ludport_smooth_jump(ludport_smooth *s) { s->jump = 1; }

static float start_delay(const ludport_smooth *s) { return START_DELAY < (float)s->most ? START_DELAY : (float)s->most; }

void ludport_smooth_reset(ludport_smooth *s) {
    s->count = s->gaps = s->next_gap = s->jump = s->ways = 0;
    s->owed = 0;
    s->delay = s->target = start_delay(s);
}

/* The same angle between -pi and pi. */
static float turned(float a) {
    if (a >= -PI && a <= PI) return a;
    if (!(a > -1e6f && a < 1e6f)) return 0.0f;
    a -= 2.0f * PI * (float)(int32_t)(a / (2.0f * PI));
    return a > PI ? a - 2.0f * PI : a < -PI ? a + 2.0f * PI : a;
}

static void copy_values(const ludport_smooth *s, float *to, const float *from) {
    int i;
    for (i = 0; i < s->values; i++) to[i] = from[i];
}

/* Where it is `delay` ms before now. */
static ludport_smooth_status values_at(const ludport_smooth *s, ludport_ms now, float delay, float *out) {
    int newest = s->count - 1, i = newest, k;
    float age, span, part;
    ludport_smooth_status status = LUDPORT_SMOOTH_MOVING;
    while (i > 0 && (float)ludport_ms_until(s->at[i - 1], now) < delay) i--;
    /* Between i - 1 and i, or past the newest, or before the oldest. */
    age = (float)ludport_ms_until(s->at[i], now) - delay; /* how long ago i was reached; negative: still coming */
    span = i > 0 ? (float)ludport_ms_until(s->at[i - 1], s->at[i]) : 0.0f;
    if (age >= 0.0f || span <= 0.0f) {
        float on = 0.0f, ahead = (float)s->ahead;
        if (ahead > span * 0.5f) ahead = span * 0.5f;
        if (i == newest && age > 0.0f && age < 2.0f * ahead) on = age <= ahead ? age : 2.0f * ahead - age;
        if (on <= 0.0f) {
            copy_values(s, out, s->value[i]);
            return LUDPORT_SMOOTH_RESTING;
        }
        part = 1.0f + on / span;
        status = LUDPORT_SMOOTH_AHEAD;
    } else {
        part = 1.0f + age / span;
    }
    for (k = 0; k < s->values; k++) {
        float from = s->value[i - 1][k], step = s->value[i][k] - from;
        if (s->angles & (1u << k)) out[k] = turned(from + turned(step) * part);
        else out[k] = from + step * part;
    }
    return status;
}

static void drop_first(ludport_smooth *s, int n) {
    s->count = (unsigned char)(s->count - n);
    memmove(s->at, s->at + n, s->count * sizeof(s->at[0]));
    memmove(s->value, s->value + n, s->count * sizeof(s->value[0]));
}

/* Room for one more: leaves out the one that is closest to its neighbours, but not where it is drawn now. */
static void make_room(ludport_smooth *s) {
    int i, best = s->count - 1;
    int32_t closest = INT32_MAX;
    for (i = 2; i < s->count - 1; i++) {
        int32_t around = ludport_ms_until(s->at[i - 1], s->at[i + 1]);
        if (around < closest) {
            closest = around;
            best = i;
        }
    }
    s->count--;
    memmove(s->at + best, s->at + best + 1, (size_t)(s->count - best) * sizeof(s->at[0]));
    memmove(s->value + best, s->value + best + 1, (size_t)(s->count - best) * sizeof(s->value[0]));
}

/* One more sample, never at or before the last one's time. */
static void put(ludport_smooth *s, const float *values, ludport_ms at) {
    if (s->count > 0 && ludport_ms_until(s->at[s->count - 1], at) <= 0) at = s->at[s->count - 1] + 1;
    if (s->count == LUDPORT_SMOOTH_SAMPLES) make_room(s);
    s->at[s->count] = at;
    copy_values(s, s->value[s->count], values);
    s->count++;
}

/* The value that all but `above` of them don't exceed. */
static int usual(const unsigned short *list, int n, int above) {
    unsigned short sorted[LUDPORT_SMOOTH_GAPS];
    int i, j;
    for (i = 0; i < n; i++) {
        unsigned short v = list[i];
        for (j = i; j > 0 && sorted[j - 1] > v; j--) sorted[j] = sorted[j - 1];
        sorted[j] = v;
    }
    return sorted[n > above ? n - 1 - above : 0];
}

static unsigned short in_range(int32_t ms) { return (unsigned short)(ms < 0 ? 0 : ms > 2 * MOST_DELAY ? 2 * MOST_DELAY : ms); }

/* How far in the past it has to draw, from how long updates were apart and on their way. */
static void learn(ludport_smooth *s, int32_t gap, int32_t way) {
    unsigned short need[LUDPORT_SMOOTH_GAPS];
    float target, next;
    int i;
    s->gap[s->next_gap] = in_range(gap);
    s->way[s->next_gap] = in_range(way);
    s->next_gap = (unsigned char)((s->next_gap + 1) % LUDPORT_SMOOTH_GAPS);
    if (s->gaps < LUDPORT_SMOOTH_GAPS) s->gaps++;
    for (i = 0; i < s->gaps; i++) need[i] = (unsigned short)(s->gap[i] + s->way[i]);
    target = (float)usual(need, s->gaps, 1); /* one bad one in twelve doesn't count */
    /* A sender that slows down makes each gap at most 15% longer than the last: be ready for the next one. */
    next = (float)in_range(gap) * 1.15f + (float)usual(s->way, s->gaps, 1);
    if (next > target) target = next;
    target += 20.0f; /* frames, and timers that aren't exact */
    s->target = target > (float)s->most ? (float)s->most : target;
}

/* Times are kept so that the fastest update took no time at all. This one was faster, or the way has become longer. */
static void shift(ludport_smooth *s, int32_t ms) {
    int i;
    for (i = 0; i < s->count; i++) s->at[i] += (ludport_ms)ms;
    s->delay -= (float)ms;
    if (s->delay < 0.0f) s->delay = 0.0f;
}

static void start_over(ludport_smooth *s, const float *values, ludport_ms now) {
    s->count = s->ways = 0;
    s->owed = 0;
    s->delay = s->target;
    put(s, values, now);
}

/* When the sender was there, guessed from the arrivals: senders keep a steady pace, the network doesn't. It may come out
 * a little in the future; `add` then moves the whole path, so the pace stays even. *steady becomes 0 when this gap says
 * nothing about the pace. */
static ludport_ms guess(ludport_smooth *s, int32_t gap, ludport_ms now, int *steady) {
    int32_t space = gap, late;
    int i;
    ludport_ms at;
    *steady = 1;
    if (s->gaps) {
        /* The average is right even when some are held up a little and then come together. */
        for (space = 0, i = 0; i < s->gaps; i++) space += s->gap[i];
        space /= s->gaps;
        if (s->owed > 0 && gap <= space) {
            /* After a stall: what was held up comes now, all together. */
            *steady = 0;
            s->owed = in_range(s->owed - (space - gap));
        } else if (gap > 100 && gap > 3 * space && s->owed == 0) {
            *steady = 0;
            s->owed = in_range(gap - space);
            space = gap / 2; /* a stall or a slower sender: half way serves both */
        } else {
            if (s->owed > 0) space = gap; /* nothing was held up: a slower sender */
            else if (s->gaps > 3) {
                /* This one and the three before it all longer, or all shorter: the pace is changing. */
                int32_t shortest = gap, longest = gap;
                for (i = 1; i < 4; i++) {
                    int32_t g = s->gap[(s->next_gap + LUDPORT_SMOOTH_GAPS - i) % LUDPORT_SMOOTH_GAPS];
                    if (g < shortest) shortest = g;
                    if (g > longest) longest = g;
                }
                if (shortest > space * 9 / 8) space = shortest;
                else if (longest < space * 7 / 8) space = longest;
            }
            s->owed = 0;
        }
    }
    at = s->at[s->count - 1] + (ludport_ms)space;
    late = ludport_ms_until(at, now);
    return at + (ludport_ms)(late / 12); /* and slowly to what the arrivals say */
}

/* Its clock isn't what it was: start again, from what is shown now to the new values. */
static void go_on_from_here(ludport_smooth *s, ludport_ms now) {
    float shown[LUDPORT_SMOOTH_VALUES];
    values_at(s, now, s->delay, shown);
    start_over(s, shown, now - (ludport_ms)s->target);
}

/* at: when it was there. held: it stood still until this many ms before that; -1: it was moving. arrived: ms after
 * the update before it, when `at` is a guess; -1: it isn't; -2: it is, but there is nothing to learn from it. */
static void add(ludport_smooth *s, const float *v, ludport_ms at, int32_t held, int32_t arrived, ludport_ms now) {
    int newest = s->count - 1;
    int32_t way = ludport_ms_until(at, now), need;
    int resting = (float)ludport_ms_until(s->at[newest], now) >= s->delay;
    need = ludport_ms_until(s->at[newest], now);
    if (way > LOST_MS || need - (way < 0 ? way : 0) > LOST_MS || need < -LOST_MS || (held >= 0 && resting && way > JUMPED_MS)) {
        go_on_from_here(s, now);
        newest = 0;
        at = now;
        way = 0;
    }
    if (way < 0) {
        shift(s, way);
        at = now;
        way = 0;
    }
    if (s->ways == 0 || way < s->least) s->least = in_range(way);
    if (++s->ways >= WAYS) {
        s->ways = 0;
        shift(s, s->least);
        at += s->least;
        way -= s->least;
    }
    need = ludport_ms_until(s->at[newest], now);
    if (held >= 0) {
        /* Where it stood is where it was until just before. */
        ludport_ms before = at - (ludport_ms)(held < 1 ? 1 : held);
        if (ludport_ms_until(s->at[newest], before) > 0) {
            float stood[LUDPORT_SMOOTH_VALUES];
            copy_values(s, stood, s->value[newest]);
            if (resting) {
                /* It stands still in the picture too: a good moment to get the delay right. */
                float later = (float)ludport_ms_until(before, now);
                s->delay = s->target > later ? s->target : later;
            }
            put(s, stood, before);
        }
    } else {
        if (arrived == -1) learn(s, ludport_ms_until(s->at[newest], at), way);
        else if (arrived >= 0) learn(s, arrived, need - arrived); /* guesses don't learn from guesses */
        if ((float)need > s->delay) {
            /* It came too late, and the picture stands at the newest values. Go on from there, later than before;
             * ludport_smooth_read works that off again. */
            float ahead = (float)need - s->delay, most = (float)ludport_ms_until(s->at[newest], at) * 0.4f;
            if (s->ahead) {
                /* It went on moving: the path starts at what is shown. */
                float shown[LUDPORT_SMOOTH_VALUES];
                values_at(s, now, s->delay, shown);
                if (ahead > most) ahead = most;
                if (ahead < 0.0f) ahead = 0.0f;
                s->count = 0;
                put(s, shown, s->at[newest] + (ludport_ms)ahead);
                s->delay = (float)ludport_ms_until(s->at[0], now);
            } else {
                s->delay = (float)need;
            }
        }
    }
    if (s->delay > LOST_MS) {
        go_on_from_here(s, now);
        at = now;
    }
    put(s, v, at);
}

/* Checks and copies. Returns 0 when the update is to be left out, 1 for the first one or a teleport, 2 for a normal one
 * and 3 when nothing changed. */
static int look(ludport_smooth *s, const float *values, float *v) {
    int i, far = s->jump, same = 1;
    for (i = 0; i < s->values; i++) {
        if (!(values[i] > -LARGEST && values[i] < LARGEST)) return 0;
        v[i] = s->angles & (1u << i) ? turned(values[i]) : values[i];
        if (s->count > 0) {
            float step = v[i] - s->value[s->count - 1][i];
            if (step != 0.0f) same = 0;
            if (s->snap > 0.0f && !(s->angles & (1u << i)) && (step > s->snap || step < -s->snap)) far = 1;
        }
    }
    s->jump = 0;
    return s->count == 0 || far ? 1 : same ? 3 : 2;
}

void ludport_smooth_add_sent(ludport_smooth *s, const float *values, int32_t sent, ludport_ms now) {
    float v[LUDPORT_SMOOTH_VALUES];
    int what;
    int32_t held, gap, sent_gap;
    if (sent < 0) {
        ludport_smooth_add(s, values, now);
        return;
    }
    what = look(s, values, v);
    if (what == 0) return;
    held = sent / LUDPORT_SENT_ROUND * 10;
    sent %= LUDPORT_SENT_ROUND;
    gap = ludport_ms_until(s->last_arrival, now);
    sent_gap = sent - s->last_sent;
    s->last_arrival = now;
    s->last_sent = sent;
    if (what == 1) {
        start_over(s, v, now);
        return;
    }
    /* Only the time within a round comes along. The rest is about as long as it took to arrive. */
    if (gap < 0) gap = 0;
    sent_gap += (gap - sent_gap + LUDPORT_SENT_ROUND / 2) / LUDPORT_SENT_ROUND * LUDPORT_SENT_ROUND;
    if (sent_gap < 1) sent_gap += LUDPORT_SENT_ROUND;
    add(s, v, s->at[s->count - 1] + (ludport_ms)sent_gap, held ? held : -1, -1, now);
}

void ludport_smooth_add(ludport_smooth *s, const float *values, ludport_ms now) {
    float v[LUDPORT_SMOOTH_VALUES];
    int what = look(s, values, v), steady;
    int32_t gap;
    if (what == 0 || what == 3) return; /* it stands still; the sender normally says nothing then */
    gap = ludport_ms_until(s->last_arrival, now);
    s->last_arrival = now;
    if (what == 1) {
        start_over(s, v, now);
    } else if (gap > STILL_MS || gap < 0) {
        add(s, v, now, s->gaps ? usual(s->gap, s->gaps, s->gaps / 2) : 50, -2, now);
    } else {
        ludport_ms at = guess(s, gap, now, &steady);
        add(s, v, at, -1, steady ? gap : -2, now);
    }
}

ludport_smooth_status ludport_smooth_read(ludport_smooth *s, ludport_ms now, float *out) {
    int32_t passed;
    int past = 0;
    if (s->count == 0) return LUDPORT_SMOOTH_EMPTY;
    passed = ludport_ms_until(s->last_read, now);
    s->last_read = now;
    if (passed > 100) passed = 100;
    /* The delay follows its target while things move: a little faster or slower than real, never backwards. */
    if (passed > 0 && s->delay != s->target && (float)ludport_ms_until(s->at[s->count - 1], now) < s->delay) {
        float step = s->target - s->delay, most = (float)passed * (step > 0.0f ? SLOWER : FASTER);
        if (s->delay > (float)s->most) most = (float)passed; /* after a long stall: twice as fast */
        s->delay += step > most ? most : step < -most ? -most : step;
    }
    while (past + 1 < s->count && (float)ludport_ms_until(s->at[past + 1], now) >= s->delay) past++;
    if (past > 1) drop_first(s, past - 1); /* two behind stay, for the direction it moved in */
    return values_at(s, now, s->delay, out);
}

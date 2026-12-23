#include "ludport_helpers.h"

#include <time.h>

#ifdef __PSP__
#include <pspthreadman.h>
#endif

ludport_ms ludport_now(void) {
#ifdef __PSP__
    return (ludport_ms)(sceKernelGetSystemTimeWide() / 1000);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ludport_ms)((uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L));
#endif
}

/* ---------- the session as the helpers' connection ---------- */

static const ludport_session_options *session_options;

static int session_set_me(void *user, const ludport_values *patch) { (void)user; return ludport_session_set_me(patch); }
static int session_set_shared(void *user, const ludport_values *patch) { (void)user; return ludport_session_set_shared(patch); }
static int session_set_shared_now(void *user, const ludport_values *patch) { (void)user; return ludport_session_set_shared_now(patch); }
static int session_send_event(void *user, const char *to, const char *name, const ludport_values *data) {
    (void)user;
    return to ? ludport_session_send_to(to, name, data) : ludport_session_send_event(name, data);
}
static int session_send_event_bytes(void *user, const char *name, const void *bytes, size_t n) {
    (void)user;
    return ludport_session_send_event_bytes(name, bytes, n);
}
static int session_send_map(void *user, const void *frame, size_t n) { (void)user; return ludport_session_send_map(frame, n); }
static int session_ping(void *user, unsigned long number) { (void)user; return ludport_session_ping(number); }
static void session_traffic(void *user, ludport_session_traffic *out) { (void)user; ludport_session_get_traffic(out); }
static void session_stop(void *user) { (void)user; ludport_session_stop(); }
static int session_state(void *user) { (void)user; return (int)ludport_session_state(); }
static const char *session_problem_code(void *user) { (void)user; return ludport_session_problem_code(); }
static const char *session_problem(void *user) { (void)user; return ludport_session_problem(); }
static const char *session_fix(void *user) { (void)user; return ludport_session_fix(); }
static int session_start(void *user, const ludport_net_join *join) {
    ludport_session_options o;
    (void)user;
    if (!session_options) return LUDPORT_SESSION_BAD_OPTIONS;
    o = *session_options;
    o.room = join->room;
    o.format = join->format;
    o.another_if_full = join->another_if_full;
    o.open_new = join->open_new;
    o.list_only = join->list_only;
    return ludport_session_start(&o);
}

void ludport_net_session_options(const ludport_session_options *o) { session_options = o; }

const ludport_net *ludport_net_session(void) {
    static const ludport_net net = {.set_me = session_set_me,
                                    .set_shared = session_set_shared,
                                    .set_shared_now = session_set_shared_now,
                                    .send_event = session_send_event,
                                    .send_event_bytes = session_send_event_bytes,
                                    .ping = session_ping,
                                    .traffic = session_traffic,
                                    .start = session_start,
                                    .stop = session_stop,
                                    .state = session_state,
                                    .problem_code = session_problem_code,
                                    .problem = session_problem,
                                    .fix = session_fix,
                                    .send_map = session_send_map};
    return &net;
}

int32_t ludport_sent_at(ludport_value state) {
    long sent;
    if (ludport_as_int(ludport_get(state, LUDPORT_SENT_KEY), &sent) != 0) return -1;
    return sent >= 0 && sent < 100L * LUDPORT_SENT_ROUND ? (int32_t)sent : -1;
}

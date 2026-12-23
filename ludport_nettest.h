/*
 * Ludport C client (see LICENSE): testing on a bad network, and a meter. Only in builds of your game with LUDPORT_NETTEST
 * defined; the library stays the same. Without it everything here turns into nothing: no code, no memory, no time.
 *
 *   #define NET ludport_nettest_net(ludport_net_session())      // give NET to every helper
 *   ludport_nettest_conditions bad = {80, 60, 20, 1500, 0};      // delay, uneven, a stall every 20 s, for 1.5 s
 *   ludport_nettest_set(&bad);                                   // any time, also while playing; NULL: a good network
 *   once per frame: ludport_nettest_update(on_message, NULL, now);    // in place of ludport_session_update
 *   ludport_meter m;
 *   if (ludport_nettest_meter(&m)) draw_text(m.sent_kbs, m.received_kbs, m.messages_out, m.messages_in, m.ping_ms);
 *
 * Ludport uses TCP, which never loses or swaps messages. So a bad network shows as delay, uneven delay, stalls where
 * nothing arrives and then everything at once, and dropped connections. Those are what this makes, on this device only.
 * The delay is added in both directions, half each. The same conditions give the same delays every time.
 *
 * A dropped connection is a real one: the session loses it and comes back in the same seat by itself, and what was on its
 * way is lost. Messages sent with the ludport_session calls instead of NET aren't delayed. Memory: about 66 KB, for the
 * messages that are held back; when more are waiting, the oldest arrive early.
 */
#ifndef LUDPORT_NETTEST_H
#define LUDPORT_NETTEST_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int delay_ms;       /* extra time there and back */
    int uneven_ms;      /* up to this much more, different for every message */
    int stall_every_s;  /* 0: never */
    int stall_ms;
    int drop_every_s;   /* loses the connection this often; the session then reconnects. 0: never */
} ludport_nettest_conditions;

typedef struct {
    float sent_kbs, received_kbs; /* KB a second (1,024 bytes), over the last 2 seconds, as counted for the limits */
    float messages_out, messages_in; /* a second */
    int ping_ms;                  /* there and back, the made-up delay included; -1: not known yet */
    int limit_kbs, waiting_bytes; /* what the server allows (0: not known yet), and what hasn't left yet */
} ludport_meter;

#ifndef LUDPORT_NETTEST_BYTES
#define LUDPORT_NETTEST_BYTES 32768 /* messages held back in each direction; the library is built with it */
#endif

#ifdef LUDPORT_NETTEST
const ludport_net *ludport_nettest_net(const ludport_net *real);
void ludport_nettest_set(const ludport_nettest_conditions *c);
/* Returns how many messages reached the callback, like ludport_session_update. */
int ludport_nettest_update(ludport_on_message cb, void *user, ludport_ms now);
void ludport_nettest_drop_now(void); /* loses the connection once */
/* Fills in out and returns 1. In a release build: 0, and out stays as it is. It asks the server for a ping every 2
 * seconds when nothing else does. */
int ludport_nettest_meter(ludport_meter *out);
#else
#define ludport_nettest_net(real) (real)
#define ludport_nettest_set(conditions) ((void)(conditions))
#define ludport_nettest_update(cb, user, now) ((void)(now), ludport_session_update((cb), (user)))
#define ludport_nettest_drop_now() ((void)0)
#define ludport_nettest_meter(out) ((void)(out), 0)
#endif

#ifdef __cplusplus
}
#endif

#endif

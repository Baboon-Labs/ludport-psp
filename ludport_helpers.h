/*
 * Ludport C client (see LICENSE): what the optional game helpers share. A game uses only the helpers it needs:
 *
 *   ludport_sender.h   sends changed values at a steady rate, important messages first
 *   ludport_pack.h     many small values in a few raw bytes
 *   ludport_smooth.h   other players move smoothly
 *   ludport_clock.h    the same time on every device, and "start together"
 *   ludport_ahead.h    fast cars where they are now (needs the sender and the clock)
 *   ludport_room.h     who is in the room, and who leads it (lobby and turns need it)
 *   ludport_lobby.h    list, create, join by code, ready, start, back to the lobby
 *   ludport_turns.h    whose turn it is, with a timer
 *   ludport_map.h      a big world players build, of which you have the part around you
 *   ludport_nettest.h  a bad network on purpose, and a meter; gone from release builds
 *
 * Every helper is a struct you own, usually static. None allocates memory, starts a thread, draws, or waits. They all
 * work the same way:
 *
 *   static void on_message(const ludport_message *m, void *user) {
 *       ludport_room_on_message(&room, m);                // each helper you use, the room first
 *       ludport_sender_on_message(&sender, m, now);
 *       ... your own messages ...
 *   }
 *   once per frame:
 *       now = ludport_now();
 *       ludport_session_update(on_message, NULL);
 *       ludport_sender_update(&sender, now);              // each helper you use that has an update
 *
 * Call them from the thread that calls ludport_session_update. Per-frame code uses integers and floats only, because the
 * PSP calculates doubles in software.
 *
 * Names on the wire: helpers use keys and event types that start with "_". Don't start yours with one.
 */
#ifndef LUDPORT_HELPERS_H
#define LUDPORT_HELPERS_H

#include <stddef.h>
#include <stdint.h>

#include "ludport_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Milliseconds. Wraps after 49 days, so compare with ludport_ms_until, never with "<". */
typedef uint32_t ludport_ms;

/* This device's steady clock. Read it once per frame and hand the same value to every helper. */
ludport_ms ludport_now(void);
/* From `from` to `to`: negative when `to` has passed. */
static inline int32_t ludport_ms_until(ludport_ms from, ludport_ms to) { return (int32_t)(to - from); }

/* Which server a helper needs. Ludport's own servers are updated before a library release that needs it.
 *   any server:  sender, pack, smooth, room, turns, nettest
 *   map:         one that knows maps. On an older one, and when the game's `map` setting is off, map.on stays 0.
 *   lobby:       quick, and rooms kept apart by format version, need a server that knows formats: its welcome has
 *                "format". On an older one ludport_lobby_quick ends in the problem SERVER_TOO_OLD instead of mixing
 *                versions; joining by code works. ludport_lobby_create with open 1 needs one that knows open_new: an
 *                older one may put the player in a room that is already open.
 *   ahead:       needs the clock's time. Without it players glide to each new place.
 *   clock:       needs the time in the server's "pong". On an older server ludport_clock_state says so, and "start
 *                together" counts from when the message arrives: off by the difference in delay, often 50 to 150 ms.
 *                So the lobby can always start a round, and turn timers keep working. */

/* Which room to join. */
typedef struct {
    const char *room;    /* a code; NULL or "": the server picks the fullest open room with my format, or opens one */
    int format;          /* my message format version; 0: none */
    int another_if_full; /* when `room` has just filled up: go on as without a code */
    int open_new;        /* without `room`: always a new room, in the list for everybody */
    int list_only;       /* join nothing, only ask for the list: "rooms" reaches the callback, and the state is OFF again */
} ludport_net_join;

/* The connection as the helpers see it. Games pass ludport_net_session(). ludport_nettest.h and the tests on a computer
 * put their own in its place. Calls return LUDPORT_SESSION_OK or one of the session's errors, and never wait.
 *
 * Everything that is sent counts, whoever sends it: ludport_sender.h reads the session's own totals (`traffic`), so it
 * makes room for the lobby, the clock, turns and your own messages. Send
 * your own messages with ludport_net_set_me, _set_shared, _event and _event_to below, not with the ludport_session calls:
 * both are counted, but only these go through ludport_nettest.h. */
typedef struct ludport_net {
    void *user; /* handed to every function below */
    int (*set_me)(void *user, const ludport_values *patch);
    int (*set_shared)(void *user, const ludport_values *patch);
    int (*set_shared_now)(void *user, const ludport_values *patch); /* see ludport_session_set_shared_now */
    /* to: NULL for everyone else, a player id, or LUDPORT_TO_HOST. data may be NULL. */
    int (*send_event)(void *user, const char *to, const char *name, const ludport_values *data);
    int (*send_event_bytes)(void *user, const char *name, const void *bytes, size_t n); /* to everyone else */
    int (*ping)(void *user, unsigned long number); /* the answer: "pong", see ludport_session_ping */
    void (*traffic)(void *user, ludport_session_traffic *out); /* totals, and what waits to be sent */
    int (*start)(void *user, const ludport_net_join *join); /* join a room, with the options the game gave */
    void (*stop)(void *user);
    int (*state)(void *user);                /* ludport_session_status */
    const char *(*problem_code)(void *user); /* "" when there is none; so are the next two */
    const char *(*problem)(void *user);
    const char *(*fix)(void *user);
    int (*send_map)(void *user, const void *frame, size_t n); /* for ludport_map.h; NULL: no map */
} ludport_net;

/* Your own messages, for a game that uses helpers. */
static inline int ludport_net_set_me(const ludport_net *net, const ludport_values *patch) {
    return net->set_me(net->user, patch);
}
static inline int ludport_net_set_shared(const ludport_net *net, const ludport_values *patch) {
    return net->set_shared(net->user, patch);
}
static inline int ludport_net_set_shared_now(const ludport_net *net, const ludport_values *patch) {
    return net->set_shared_now(net->user, patch);
}
static inline int ludport_net_event(const ludport_net *net, const char *name, const ludport_values *data) {
    return net->send_event(net->user, NULL, name, data);
}
static inline int ludport_net_event_to(const ludport_net *net, const char *to, const char *name, const ludport_values *data) {
    return net->send_event(net->user, to, name, data);
}
static inline int ludport_net_event_bytes(const ludport_net *net, const char *name, const void *bytes, size_t n) {
    return net->send_event_bytes(net->user, name, bytes, n);
}

/* The one for games: over ludport_session.h. A game with the lobby hands over its session options here, because the lobby
 * starts the session; o and its texts must stay valid. Other games call ludport_session_start as usual. */
const ludport_net *ludport_net_session(void);
void ludport_net_session_options(const ludport_session_options *o);

/* When a player sent this, for ludport_smooth_add_sent: the "_t" in their state, which ludport_sender_times puts there.
 * -1 when there is none. state: p.state from ludport_next_player, or m->shared. */
int32_t ludport_sent_at(ludport_value state);
/* What is in it: the sender's clock in ms, within a round of 8192 (so it goes on evenly when the clock wraps), plus
 * LUDPORT_SENT_ROUND for every 10 ms that passed since the values last stood still, when nothing was sent in between. */
#define LUDPORT_SENT_ROUND 8192
#define LUDPORT_SENT_KEY "_t"
/* The room time at which a player's values were true, for ludport_ahead.h. The same key in every Ludport library. */
#define LUDPORT_ROOM_TIME_KEY "_rt"

#ifdef __cplusplus
}
#endif

#endif

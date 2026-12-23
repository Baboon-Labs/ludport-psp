/*
 * Ludport C client (see LICENSE): the shared clock. Room time in milliseconds since the room opened, the same on every device,
 * for races, timers and "start together".
 *
 *   static ludport_clock game_clock;
 *   ludport_clock_init(&game_clock, ludport_net_session());
 *   once per frame: ludport_clock_update(&game_clock, now);
 *   in on_message:  ludport_clock_on_message(&game_clock, m, now);
 *
 *   The leader:     ludport_clock_start_in(&game_clock, now, 3000);          // everybody starts 3 seconds from now
 *   Everybody:      if (ludport_clock_start_left(&game_clock, now, &ms)) {   // a start is set
 *                       if (ms > 0) show_countdown(ms); else race();          // negative: started this long ago
 *                   }
 *
 * It asks the server for the time with a few pings after joining and then one every 10 seconds, and combines the
 * last answers. Its error is at most half the time the quickest ping took (ludport_clock_error), usually far less:
 * about 10 ms on a normal connection. On a bad one, with 40 to 300 ms of delay and stalls, a device was at most 51 ms
 * off in the tests, and two devices at most 58 ms apart. It never jumps back while you are in the room. When it was
 * ahead it runs slower for a moment. It starts anew in another room.
 *
 * After every "welcome" it measures again at once, also when you got the same seat back, and after a frame that took
 * longer than a second: a PSP's own clock may stand still while it sleeps. Until the new measurement is there (well
 * under a second) ludport_clock_state says MEASURING and the time goes on from the old one. Then it may jump forward,
 * never back.
 *
 * On a server that doesn't tell the time (see ludport_helpers.h) the state is NO_SERVER_TIME. ludport_clock_start_in and
 * _start_left still work, counted from when the message arrives. ludport_clock_time then is only this device's own.
 */
#ifndef LUDPORT_CLOCK_H
#define LUDPORT_CLOCK_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_CLOCK_SAMPLES 6

typedef struct {
    const ludport_net *net;
    char room[33];
    unsigned char state, answers, count, next, known, start_set;
    unsigned short trips[LUDPORT_CLOCK_SAMPLES]; /* of the last answers: there and back, ms */
    unsigned short trip;                         /* the newest */
    unsigned short off;                          /* the most `target` can be off, ms */
    uint32_t offsets[LUDPORT_CLOCK_SAMPLES];     /* room time minus device time, by the last answers */
    ludport_ms measured_at[LUDPORT_CLOCK_SAMPLES];
    uint32_t offset, target; /* in use, and by the best answer */
    unsigned long number;    /* of the last ping */
    ludport_ms next_ping, last_update, last_time;
    ludport_ms start_at, start_here; /* the start in room time, and as counted on this device */
    int32_t start_in;                /* how far away it was when it was set */
} ludport_clock;

void ludport_clock_init(ludport_clock *c, const ludport_net *net);
void ludport_clock_update(ludport_clock *c, ludport_ms now);
void ludport_clock_on_message(ludport_clock *c, const ludport_message *m, ludport_ms now);

typedef enum {
    LUDPORT_CLOCK_OFF = 0,       /* not in a room */
    LUDPORT_CLOCK_MEASURING,     /* just joined, came back, or woke up */
    LUDPORT_CLOCK_READY,         /* normally half a second after joining */
    LUDPORT_CLOCK_NO_SERVER_TIME /* this server doesn't tell the time */
} ludport_clock_status;
ludport_clock_status ludport_clock_state(const ludport_clock *c);
static inline int ludport_clock_ready(const ludport_clock *c) { return ludport_clock_state(c) == LUDPORT_CLOCK_READY; }
/* Room time. 0 until it was measured once. */
ludport_ms ludport_clock_time(ludport_clock *c, ludport_ms now);
/* The most this clock can be off, in ms. -1 while not ready. */
int ludport_clock_error(const ludport_clock *c);
/* The newest ping, there and back, in ms. -1: none yet. */
int ludport_clock_ping(const ludport_clock *c);

/* Everybody in the room starts at the same moment, ms from now. Only one player should call it: the leader. Players who
 * join later see it too. Returns LUDPORT_SESSION_OK or the session's error; LUDPORT_SESSION_NOT_ONLINE also while it is
 * MEASURING for the first time. */
int ludport_clock_start_in(ludport_clock *c, ludport_ms now, int ms);
int ludport_clock_start_clear(ludport_clock *c);
/* 1 when a start is set; *left is then the time until it, negative once it has passed. */
int ludport_clock_start_left(ludport_clock *c, ludport_ms now, int32_t *left);

#ifdef __cplusplus
}
#endif

#endif

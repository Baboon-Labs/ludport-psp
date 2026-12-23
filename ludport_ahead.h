/*
 * Ludport C client (see LICENSE): fast things where they are now. For cars, ships and planes, which don't stop or turn around at
 * once. ludport_smooth.h draws others a little in the past; at 200 km/h that is many metres. This carries their
 * movement on to the present, so two cars side by side are side by side on both screens.
 *
 *   static ludport_clock game_clock;                     // see ludport_clock.h; both halves need it
 *   static ludport_ahead car[LUDPORT_ROOM_PLAYERS];
 *
 *   sending:  ludport_ahead_send_times(&sender, &game_clock);        // once, after ludport_sender_init
 *   drawing:  ludport_ahead_init(&car[i], &game_clock, 3, 1 << 2);   // x, y and an angle: value number 2 is an angle
 *             ludport_ahead_snap(&car[i], 600.0f);                   // further than this in one update is a teleport
 *     when a player's state arrives:                                 // all values, also the unchanged ones
 *             ludport_ahead_add(&car[i], xya, p.state, now);
 *     every frame:
 *             if (ludport_ahead_read(&car[i], now, xya)) draw_car(i, xya);
 *
 * How it works: each update says in room time when it was true ("_rt", about 10 bytes). The same key is used by the
 * browser, Swift, Android and Godot libraries (sendTimes there), so all of them draw a PSP car where it is, and a PSP
 * draws theirs. Movement goes on at the speed between the last two updates, for at most a quarter of a second without
 * news. What an update corrects fades in within a few frames, so nothing jumps. When a player stops, the sender says so
 * once more. A car that hits a wall overshoots on other screens for a moment.
 *
 * With rules run by Ludport's server, gates and the finish line count from that same time, so a slow connection costs
 * its player nothing (up to 0.3 seconds).
 *
 * People on foot stop and turn at once: ludport_smooth.h suits them better. A player whose updates carry no time, such
 * as a browser copy without sendTimes, isn't guessed ahead: they glide to each new place.
 *
 * Draw your own player from your own values, never through this.
 */
#ifndef LUDPORT_AHEAD_H
#define LUDPORT_AHEAD_H

#include "ludport_clock.h"
#include "ludport_sender.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_AHEAD_VALUES 4 /* values moving together; use two structs for more */

typedef struct {
    ludport_clock *clock;
    float value[LUDPORT_AHEAD_VALUES]; /* the newest, */
    float speed[LUDPORT_AHEAD_VALUES]; /* how much they change in a ms, */
    float off[LUDPORT_AHEAD_VALUES];   /* and how far off the picture was when they came: this fades */
    float snap;
    int32_t at;        /* the room time of the newest; -1: it came without one */
    ludport_ms off_at; /* on this device's clock */
    unsigned char values, angles, some, jump;
} ludport_ahead;

/* Every message with your own values says when it was true, as soon as the clock is ready: about half a second after
 * joining. Use it instead of ludport_sender_times, not with it. */
void ludport_ahead_send_times(ludport_sender *s, ludport_clock *c);

/* values: 1 to LUDPORT_AHEAD_VALUES. angles: one bit per value that is an angle in radians; those turn the short way. */
void ludport_ahead_init(ludport_ahead *a, ludport_clock *c, int values, unsigned angles);
/* A step larger than this in any value that isn't an angle is shown at once. 0 (default): never. Take more than your
 * fastest car drives in half a second. */
void ludport_ahead_snap(ludport_ahead *a, float distance);
/* state: p.state from ludport_next_player, for the time in it. values: what you know of this player now, all of it.
 * An update with anything in it that isn't a number (infinity, NaN) is left out as a whole. */
void ludport_ahead_add(ludport_ahead *a, const float *values, ludport_value state, ludport_ms now);
/* The next add is a teleport, whatever the distance: a respawn. */
void ludport_ahead_jump(ludport_ahead *a);
/* Forget everything: a new player in this place (ludport_room `fresh`). The settings stay. */
void ludport_ahead_reset(ludport_ahead *a);
/* Once a frame: where it is now. Angles come out between -pi and pi. Returns 0, and leaves out alone, while nothing has
 * arrived yet. */
int ludport_ahead_read(const ludport_ahead *a, ludport_ms now, float *out);

#ifdef __cplusplus
}
#endif

#endif

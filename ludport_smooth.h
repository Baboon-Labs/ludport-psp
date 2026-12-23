/*
 * Ludport C client (see LICENSE): smoothing. Other players' values arrive 10 or 15 times a second and not evenly; this gives a
 * smooth value for every frame. One struct per moving thing.
 *
 *   static ludport_smooth car[LUDPORT_ROOM_PLAYERS];
 *   ludport_smooth_init(&car[i], 3, 1 << 2);            // x, y and an angle: value number 2 is an angle
 *   ludport_smooth_snap(&car[i], 100.0f);               // further than this in one update is a teleport
 *   when a player's state arrives:                      // all values, also the unchanged ones
 *       ludport_smooth_add_sent(&car[i], xya, ludport_sent_at(state), now);
 *   every frame:         ludport_smooth_read(&car[i], now, xya);
 *
 * It draws a little in the past, so the next update is nearly always there. How far is learned from how often and how
 * unevenly updates arrive: about a quarter of a second at 15 updates a second on uneven Wi-Fi, more when updates come
 * less often. So when the network gets busy and the sender slows down, movement gets later, not jerky. When an update
 * comes too late, the thing stands still until it is there, and goes on from that spot: the picture never jumps.
 * Afterwards it catches up, at most 15% faster than real. Only a teleport is shown at once.
 *
 * Let the sender add sending times (ludport_sender_times): 10 bytes in each message. Without them it has to guess from
 * the arrival when a player was where, and an uneven connection makes the speed uneven too. ludport_smooth_add is that
 * way, for values that come without a time.
 *
 * For fast cars, where a quarter of a second is many metres, use ludport_ahead.h instead.
 *
 * Draw your own player from your own values, never through this.
 */
#ifndef LUDPORT_SMOOTH_H
#define LUDPORT_SMOOTH_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_SMOOTH_VALUES 4 /* values moving together; use two structs for more */
#define LUDPORT_SMOOTH_SAMPLES 12
#define LUDPORT_SMOOTH_GAPS 12 /* updates it learns from */

typedef struct {
    ludport_ms at[LUDPORT_SMOOTH_SAMPLES]; /* when it was there, on this device's clock; oldest first */
    float value[LUDPORT_SMOOTH_SAMPLES][LUDPORT_SMOOTH_VALUES];
    unsigned short gap[LUDPORT_SMOOTH_GAPS], way[LUDPORT_SMOOTH_GAPS]; /* of the last updates: between two, and on the way; ms */
    float delay, target; /* how far in the past it draws: now, and where that is going; ms */
    float snap;
    ludport_ms last_arrival, last_read;
    int32_t last_sent;
    unsigned short most, ahead, least; /* least: the shortest way lately; ways are counted from the shortest known */
    unsigned short owed;               /* without sending times: held up in a stall and still to come, ms */
    unsigned char values, angles, count, gaps, next_gap, jump, ways;
} ludport_smooth;

/* values: 1 to LUDPORT_SMOOTH_VALUES. angles: one bit per value that is an angle in radians; those turn the short way. */
void ludport_smooth_init(ludport_smooth *s, int values, unsigned angles);
/* A step larger than this in any value that isn't an angle is shown at once. 0 (default): never. */
void ludport_smooth_snap(ludport_smooth *s, float distance);
/* How long movement goes on when an update is late: ms, 0 to 250. Default 0, because something that stops would slide a
 * little too far and come back. About 100 suits cars, ships and balls, which don't stop at once. */
void ludport_smooth_ahead(ludport_smooth *s, int ms);
/* How far in the past it may stay: ms, 50 to 750. Default 750. After a longer stall it catches up at twice the speed
 * until it is back within this. Lower it when late is worse than jerky. */
void ludport_smooth_most(ludport_smooth *s, int ms);

/* sent: ludport_sent_at(the player's state), or of the shared state for things the leader moves. Without a time in there
 * it is -1, and this does the same as ludport_smooth_add.
 * An update with anything in it that isn't a number (infinity, NaN) is left out as a whole. */
void ludport_smooth_add_sent(ludport_smooth *s, const float *values, int32_t sent, ludport_ms now);
void ludport_smooth_add(ludport_smooth *s, const float *values, ludport_ms now);
/* The next add is a teleport, whatever the distance: a respawn. */
void ludport_smooth_jump(ludport_smooth *s);
/* Forget everything: a new player in this place (ludport_room `fresh`). The settings stay. */
void ludport_smooth_reset(ludport_smooth *s);

typedef enum {
    LUDPORT_SMOOTH_EMPTY = 0,  /* nothing arrived yet; out is untouched */
    LUDPORT_SMOOTH_MOVING = 1, /* between two updates */
    LUDPORT_SMOOTH_AHEAD = 2,  /* the next update is late: guessing for a moment (ludport_smooth_ahead) */
    LUDPORT_SMOOTH_RESTING = 3 /* standing at the newest values */
} ludport_smooth_status;
/* Once a frame. Angles come out between -pi and pi. */
ludport_smooth_status ludport_smooth_read(ludport_smooth *s, ludport_ms now, float *out);

#ifdef __cplusplus
}
#endif

#endif

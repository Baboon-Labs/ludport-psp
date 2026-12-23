/*
 * Ludport C client (see LICENSE): turns. Whose turn it is, a timer, moves, and what happens when somebody leaves or drops out.
 *
 *   static ludport_turns turns;
 *   ludport_turns_init(&turns, &room, &game_clock, ludport_net_session());
 *   ludport_turns_rules(&turns, allowed, apply, NULL);
 *   if (ludport_room_i_lead(&room)) ludport_turns_begin(&turns, now, 30000);   // 30 seconds a turn; 0: no timer
 *
 *   if (ludport_turns_mine(&turns) && player_picked_c4) {
 *       unsigned char buf[32];
 *       ludport_values move;
 *       ludport_values_start(&move, buf, sizeof(buf));
 *       ludport_put_int(&move, "c4", 1);
 *       ludport_turns_move(&turns, now, &move, 1);
 *   }
 *
 *   static int allowed(void *user, int slot, ludport_value move) { return is_free(move); }
 *   static void apply(void *user, ludport_value changes) {
 *       if (!changes.p) { clear the board; return; }
 *       ... read the squares that are in it ...
 *   }
 *
 * A move is a change of the room's shared state. It goes to the leader with the number of the turn it was made in. The
 * leader checks that it is still that player's turn, asks `allowed`, and then stores the move and the next turn in one
 * message. So either everybody gets both or nobody does, and a move that comes too late is never applied, on any device.
 *
 * Every device, the leader's and the mover's too, gets accepted moves through `apply`, in the same order. After joining or
 * coming back it starts over: first a call without a value (changes.p is NULL), where you clear the board, and then the whole
 * shared state in one or more calls. So your board is always what `apply` said.
 *
 * With a timer: your own device takes no move once the time is up (ludport_turns_left is 0). A move sent just before that
 * needs time to arrive, so the leader waits LUDPORT_TURNS_GRACE_MS longer before it moves the turn on. That covers 400 ms from
 * one player to the other; on a slower connection a move in the last moment can still be late, and the player is told.
 *
 * Don't write the board with ludport_net_set_shared: the server doesn't send your own change back, so your `apply` would
 * not hear of it. The leader uses ludport_turns_change for whatever isn't a move.
 *
 * Shared state: only the leader writes it. So this works with the game's sharedWrite setting on "anyone", and also on
 * "host" as long as the room has a host. A room of plaintext guests without "full play" has none: there it must be
 * "anyone".
 *
 * Order: as the players were in the room at the beginning. Who joins later goes to the end (ludport_turns_newcomers; with the
 * lobby switch that off, because newcomers watch). Who leaves is skipped. When nobody in the order is left, it stops.
 *
 * When the player whose turn it is drops out, the turn ends at whichever comes first: the end of their time, or the
 * patience (ludport_turns_patience, default 15 seconds) counted from when the server noticed. With 25 seconds left and 15
 * of patience that is 15 seconds; with 5 left it is 5. They keep their place in the order and play when it comes round.
 * The server holds a seat for 30 seconds and then says the player left, so more patience than that does nothing. Coming
 * back as the same player needs the secure connection, or "full play for plaintext players". Otherwise they are a new
 * player.
 *
 * When the leader changes, the new one waits a moment (LUDPORT_TURNS_SETTLE_MS) before it decides anything, so that what the
 * last leader said has arrived. A move made meanwhile isn't lost.
 */
#ifndef LUDPORT_TURNS_H
#define LUDPORT_TURNS_H

#include "ludport_clock.h"
#include "ludport_room.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_TURNS_GRACE_MS 400
#define LUDPORT_TURNS_SETTLE_MS 700
#ifndef LUDPORT_TURNS_MOVE
#define LUDPORT_TURNS_MOVE 192 /* bytes: the longest move, as ludport_values_size counts it. 1,024 at most */
#endif

/* Only the leader's device asks: may the player in this place do that now? 0 refuses. NULL: every move is fine. */
typedef int (*ludport_turns_allowed)(void *user, int slot, ludport_value move);
/* Every device: shared state that changed, or no value at all (p is NULL): clear your board, everything follows. A deleted
 * key is null. Ignore keys that aren't yours; the helpers' start with "_". */
typedef void (*ludport_turns_apply)(void *user, ludport_value changes);

typedef enum {
    LUDPORT_MOVE_NONE = 0,
    LUDPORT_MOVE_SENT,     /* on its way to the leader. It is sent again after a dropout or when the leader changes */
    LUDPORT_MOVE_ACCEPTED,
    LUDPORT_MOVE_LATE,     /* the turn was over when it arrived */
    LUDPORT_MOVE_REFUSED   /* `allowed` said no; it is still my turn */
} ludport_move_status;

enum { LUDPORT_TURNS_NOT_LEADER = -64, LUDPORT_TURNS_NOT_NOW = -65, LUDPORT_TURNS_BAD_KEY = -66 };

typedef struct {
    ludport_room *room;
    ludport_clock *clock;
    const ludport_net *net;
    ludport_turns_allowed allowed;
    ludport_turns_apply apply;
    void *user;
    uint32_t players;                     /* ludport_turns_players */
    char order[LUDPORT_ROOM_PLAYERS][28]; /* player ids */
    int order_count, at;                  /* at: who in the order, -1 while stopped */
    unsigned short number;                /* goes up with every accepted move and every new turn */
    unsigned accepted;                    /* bit 0: the turn number before this one ended with an accepted move, bit 1: ... */
    uint32_t turn_ms, patience_ms;
    ludport_ms ends_at, ends_here; /* in room time, when has_end; and as counted on this device */
    unsigned char has_end, newcomers;
    /* my move */
    unsigned char move[LUDPORT_TURNS_MOVE];
    unsigned short move_size, move_number; /* the turn it was made in */
    unsigned char move_done, move_status, move_unsent, move_try; /* move_try: which of my moves in this turn */
    int leader_seen;
    ludport_ms move_at;
    /* the last move somebody made in this turn. Every device keeps it: whoever leads decides */
    unsigned char held[LUDPORT_TURNS_MOVE];
    unsigned short held_size;
    unsigned char held_done, held_try, holding, refusing;
    ludport_ms held_at;
    /* leading */
    unsigned char led, said, say_again, order_ok; /* order_ok: checked against the room as of room_seen */
    unsigned short room_seen;
    ludport_ms leads_since, said_at, now; /* now: of the last call */
    ludport_ms away_since[LUDPORT_ROOM_PLAYERS];
    uint32_t away;
} ludport_turns;

void ludport_turns_init(ludport_turns *t, ludport_room *r, ludport_clock *c, const ludport_net *net);
void ludport_turns_rules(ludport_turns *t, ludport_turns_allowed allowed, ludport_turns_apply apply, void *user);
/* Every frame, and with every message; after ludport_room and ludport_clock. */
void ludport_turns_update(ludport_turns *t, ludport_ms now);
void ludport_turns_on_message(ludport_turns *t, const ludport_message *m, ludport_ms now);

/* The leader: who gets turns, one bit per place, for the next ludport_turns_begin. With the lobby:
 * ludport_turns_players(&turns, ludport_lobby_players(&lobby)). 0, the default: everybody in the room. */
void ludport_turns_players(ludport_turns *t, uint32_t places);
/* The leader: starts with the first player. turn_ms 0: no timer. LUDPORT_TURNS_NOT_LEADER, or an error of the session: then
 * nothing changed, so call it again next frame. */
int ludport_turns_begin(ludport_turns *t, ludport_ms now, uint32_t turn_ms);
int ludport_turns_stop(ludport_turns *t);
/* The leader: changes the board outside a move, such as clearing it for a new round (each key null) or dealing cards. Every
 * device gets it through `apply`, this one before the call returns. Keys starting with "_": LUDPORT_TURNS_BAD_KEY. */
int ludport_turns_change(ludport_turns *t, const ludport_values *changes);
/* The same on every device: how long to wait for a dropped player, and whether who joins later gets turns (default 1). */
void ludport_turns_patience(ludport_turns *t, uint32_t ms);
void ludport_turns_newcomers(ludport_turns *t, int on);

/* My move: shared values to change; keys starting with "_" are refused (LUDPORT_TURNS_BAD_KEY). done 1: my turn ends with it.
 * 0: I go on, for games with several moves in a turn; the timer keeps running. Returns LUDPORT_SESSION_OK when it is
 * on its way: ludport_turns_mine is 0 until the answer, and the board changes when `apply` is called.
 * LUDPORT_TURNS_NOT_NOW: not my turn, the time is up, or the last move has no answer yet. LUDPORT_SESSION_TOO_BIG: longer
 * than LUDPORT_TURNS_MOVE. */
int ludport_turns_move(ludport_turns *t, ludport_ms now, const ludport_values *move, int done);
ludport_move_status ludport_turns_move_state(const ludport_turns *t);
/* End my turn without a move: pass. */
int ludport_turns_end(ludport_turns *t, ludport_ms now);

/* The place of the player whose turn it is; -1: nobody's (not started, or that player just left). */
int ludport_turns_whose(const ludport_turns *t);
int ludport_turns_mine(const ludport_turns *t);
/* The place of the player after this one; -1 when there is none. */
int ludport_turns_next(const ludport_turns *t);
/* Time left in this turn, never below 0. -1: no timer. */
int32_t ludport_turns_left(const ludport_turns *t, ludport_ms now);
/* The leader: give the turn to a certain player, for skipping somebody by hand or rules such as "play again". */
int ludport_turns_give(ludport_turns *t, ludport_ms now, int slot);

#ifdef __cplusplus
}
#endif

#endif

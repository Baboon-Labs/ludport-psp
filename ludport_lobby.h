/*
 * Ludport C client (see LICENSE): the lobby. Finds or makes a room, waits until everybody is ready, starts the round for all at
 * the same moment, and brings everybody back afterwards. It draws nothing: read its fields and draw your own screen.
 *
 *   static ludport_lobby lobby;
 *   ludport_net_session_options(&options);              // your public key and servers, as for ludport_session_start
 *   ludport_lobby_init(&lobby, &room, &game_clock, ludport_net_session());
 *   once per frame: ludport_lobby_update(&lobby, now);
 *   in on_message:  ludport_lobby_on_message(&lobby, m, now);          // after the room and the clock
 *   ludport_lobby_quick(&lobby);                       // or: create(&lobby, 1), join(&lobby, "3KQXP")
 *   ludport_lobby_ready(&lobby, 1);
 *   if (ludport_room_i_lead(&room) && ludport_lobby_all_ready(&lobby, 2)) ludport_lobby_start(&lobby, now, 3000, 2);
 *   if (ludport_lobby_state(&lobby, now) == LUDPORT_LOBBY_PLAYING) play();
 *   ludport_lobby_finish(&lobby);                      // the leader, when the round is over: everybody back
 *
 * It starts and stops the session itself, so don't call ludport_session_start in a game that uses the lobby: give your
 * options to ludport_net_session_options.
 *
 * The server does the matching. ludport_lobby_quick sends your format version and gets the fullest open room with the same
 * one, or a new one, in one step, so two players who press it at the same moment always meet. A room picked from the
 * list that fills up before you get there is replaced the same way. Rooms of another version are never joined.
 *
 * During the countdown:
 * - who joins then plays too. Who joins after the start is WATCHING and plays from the next round.
 * - who takes back "ready" stops it: everybody is WAITING again, and the others are still ready.
 * - when somebody leaves or drops, it goes on as long as min_players are left, and stops otherwise. The number is stored in
 *   the room together with the start, so the next leader uses the same one.
 * - when the leader leaves, it goes on: the start is stored in the room too, and the next leader takes over.
 *
 * During a round: who drops out and gets the same seat back goes on PLAYING. When nobody who plays is left, the round ends
 * by itself, so a player who is WATCHING never leads a round that can't end. Each player's own state says which round
 * they play, so all devices agree on that.
 *
 * In the room's shared state it uses "_round" and the clock's start, and in each player's state "_ready" and "_plays". Only the
 * leader writes shared state, so sharedWrite "host" works as long as the room has a host (see ludport_turns.h).
 */
#ifndef LUDPORT_LOBBY_H
#define LUDPORT_LOBBY_H

#include "ludport_clock.h"
#include "ludport_room.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_LOBBY_ROOMS 16 /* rooms kept from the list; those with most players and a free seat first */

typedef enum {
    LUDPORT_LOBBY_OUTSIDE = 0, /* in no room */
    LUDPORT_LOBBY_JOINING,     /* on the way; the session's state says how far */
    LUDPORT_LOBBY_WAITING,     /* in the room, before a round */
    LUDPORT_LOBBY_COUNTDOWN,   /* a start is set; ludport_clock_start_left counts down */
    LUDPORT_LOBBY_PLAYING,
    LUDPORT_LOBBY_WATCHING,    /* a round is on without me */
    LUDPORT_LOBBY_RETURNING,   /* the connection was lost, trying to get back */
    LUDPORT_LOBBY_PROBLEM,     /* it didn't work: see ludport_lobby_problem. Try again with any of the calls below */
    /* Only with wait_in_line in the session's options, for a game with the waiting line switched on: */
    LUDPORT_LOBBY_IN_LINE,     /* the game is full. ludport_session_line_place() is the place; ludport_lobby_leave gives it up */
    LUDPORT_LOBBY_YOUR_TURN    /* with confirm_turn: a seat is held, take it with ludport_session_take_seat() */
} ludport_lobby_status;

typedef enum {
    LUDPORT_LIST_NONE = 0,
    LUDPORT_LIST_ASKING,
    LUDPORT_LIST_READY,
    LUDPORT_LIST_FAILED /* the server doesn't offer the list, or didn't answer; joining by code still works */
} ludport_list_status;

typedef struct {
    char code[33];
    char region[24];
    unsigned short players, seats;
} ludport_lobby_room;

typedef struct {
    ludport_room *room;
    ludport_clock *clock;
    const ludport_net *net;
    ludport_lobby_room rooms[LUDPORT_LOBBY_ROOMS];
    int room_count;
    ludport_list_status list;
    int older_rooms, newer_rooms; /* left out of the list because they have another format version */
    /* the round, as the leader announced it, and what each player says about it */
    unsigned short round, ready_for[LUDPORT_ROOM_PLAYERS], plays[LUDPORT_ROOM_PLAYERS];
    unsigned short stop_round;   /* somebody took "ready" back during this round's countdown */
    unsigned short min_players, wanted_ready;
    unsigned char on, found_on, seen, decided, unsent, step, asked, too_old, list_due;
    unsigned char said, say_again; /* the leader: I said something about the round just now, and must say it again */
    int joins_seen;
    unsigned random;
    char wanted[33];
    ludport_ms listed_at, said_at;
} ludport_lobby;

void ludport_lobby_init(ludport_lobby *l, ludport_room *r, ludport_clock *c, const ludport_net *net);
void ludport_lobby_update(ludport_lobby *l, ludport_ms now);
void ludport_lobby_on_message(ludport_lobby *l, const ludport_message *m, ludport_ms now);

/* The fullest open room of my format version, or a new open one. The server decides. */
int ludport_lobby_quick(ludport_lobby *l);
/* Asks for the open rooms of my format version: lobby.rooms[0 .. lobby.room_count - 1]. At most once in 2 seconds however
 * often you call it. Only outside: LUDPORT_SESSION_RUNNING while you are in a room or on the way to one. */
int ludport_lobby_list(ludport_lobby *l);
/* Joins a room from the list. When it filled up meanwhile: the fullest other one, or a new one. */
int ludport_lobby_join_listed(ludport_lobby *l, int index);
/* Joins exactly this room, by the code a friend gave. Small letters and spaces are fine. The answer can be a problem:
 * ROOM_FULL, or FORMAT_MISMATCH when the friend has another version of the game. */
int ludport_lobby_join(ludport_lobby *l, const char *code);
/* Opens a new room. open 1: in the list for everybody, and quick finds it; 0: only for who gets the code (room->code). */
int ludport_lobby_create(ludport_lobby *l, int open);
void ludport_lobby_leave(ludport_lobby *l);
enum { LUDPORT_LOBBY_NOT_LEADER = -62, LUDPORT_LOBBY_BAD_CODE = -63 };

/* Ready for the next round. It counts for one round, so everybody starts "not ready" when they come back. */
int ludport_lobby_ready(ludport_lobby *l, int ready);
int ludport_lobby_is_ready(const ludport_lobby *l, int slot);
/* 1 when there are at least min_players and everybody who isn't away is ready. */
int ludport_lobby_all_ready(const ludport_lobby *l, int min_players);
/* 1 when the player in this place plays the round that is on. */
int ludport_lobby_plays(const ludport_lobby *l, int slot);
/* The same for all places at once, one bit each: for ludport_turns_players. */
uint32_t ludport_lobby_players(const ludport_lobby *l);

/* The leader only; LUDPORT_LOBBY_NOT_LEADER otherwise. start: everybody plays in ms from now, if min_players are still
 * there. cancel: during the countdown; everybody has to say "ready" again. finish: the round is over, everybody back to the
 * lobby. When one returns an error of the session (its queue is full), nothing changed: call it again next frame. */
int ludport_lobby_start(ludport_lobby *l, ludport_ms now, int ms, int min_players);
int ludport_lobby_cancel(ludport_lobby *l);
int ludport_lobby_finish(ludport_lobby *l);

ludport_lobby_status ludport_lobby_state(const ludport_lobby *l, ludport_ms now);
/* Plain words for the player, "" when there is nothing to say. Never NULL. */
const char *ludport_lobby_problem(const ludport_lobby *l);
const char *ludport_lobby_fix(const ludport_lobby *l);
/* The code, such as "ROOM_FULL", "FORMAT_MISMATCH" or "SERVER_TOO_OLD". */
const char *ludport_lobby_problem_code(const ludport_lobby *l);

#ifdef __cplusplus
}
#endif

#endif

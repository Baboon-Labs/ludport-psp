/*
 * Ludport C client (see LICENSE): who is in the room. Gives every player a fixed place in an array, so your game can keep its own
 * data per player in an array too, and says who leads.
 *
 *   static ludport_room room;
 *   ludport_room_init(&room, MY_GAME_FORMAT);
 *   in on_message, before anything else:
 *       if (ludport_room_on_message(&room, m))
 *           for (i = 0; i < LUDPORT_ROOM_PLAYERS; i++)
 *               if (room.fresh & 1u << i) reset_car(&car[i]);     // somebody new sits here now
 *       ludport_player p = {0};
 *       while (ludport_next_player(m, &p)) {                      // "welcome" and "state"
 *           i = ludport_room_find(&room, p.id);
 *           if (i >= 0 && i != room.me) read_car(&car[i], p.state);
 *       }
 *
 * Message format version: MY_GAME_FORMAT is a number from 1 to 65535 that you raise whenever a new version of your game
 * sends something an old version can't read. Put it in ludport_session_options.format too (the lobby does that by itself).
 * The server then never puts two versions together, also in a game without a lobby, and refuses a typed room code of
 * another version with FORMAT_MISMATCH. ludport_room_same_format says whether it did.
 *
 * Leader: exactly one player decides things such as starting a round. All devices agree on who, because the order comes
 * from the server, never from a device:
 * - the room's host, when it has one. The server names it in the welcome and with every change.
 * - otherwise (rooms of plaintext guests without "full play") the first player in the server's own list who isn't away. The
 *   welcome lists players in the order they joined, and "joined" and "left" reach everybody in the same order.
 * When the leader leaves or drops, the next one leads at once. While that news travels two devices can differ for a
 * moment. Then the change that reaches the server last counts, for everybody.
 *
 * Places: when somebody leaves, a new player can get their place, and your arrays still hold the old player's data. That
 * is what `fresh` is for, in the example above.
 */
#ifndef LUDPORT_ROOM_H
#define LUDPORT_ROOM_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Places, 32 at most. Give your compiler a larger number when your game allows bigger rooms than this: players for whom
 * there is no place are only counted, in `unlisted`, and then devices could disagree on who leads. */
#ifndef LUDPORT_ROOM_PLAYERS
#define LUDPORT_ROOM_PLAYERS 16
#endif

typedef struct {
    char id[28];          /* the server's ids are "p_" and 24 characters. Anything longer is never cut: it is unlisted */
    char name[32];        /* cut to fit, never inside a character */
    unsigned char used;   /* 0: this place is free */
    unsigned char away;   /* connection lost, the server holds the seat */
    unsigned char order;  /* 0 for who has been here longest, in the server's order */
    unsigned short visit; /* goes up each time a new player gets this place. Keep it next to your own data to notice */
} ludport_room_player;

typedef struct {
    ludport_room_player players[LUDPORT_ROOM_PLAYERS];
    int me;         /* my place, -1 before the first welcome */
    /* What the last message changed, one bit per place. A place taken over in one go is in both. */
    uint32_t left;  /* the player who sat here is gone */
    uint32_t fresh; /* a new player sits here: forget what you kept for this place */
    int leader;     /* the leader's place, -1 while nobody can lead */
    int count;      /* players in the room, me included */
    int unlisted;
    int seats;      /* the most the room takes */
    unsigned short changes; /* goes up each time ludport_room_on_message returns 1 */
    int joins;      /* goes up with every welcome: compare it to notice that you joined anew */
    int same_seat;  /* the last welcome gave me my earlier seat back: same id, name and state */
    char code[33];
    int format, room_format; /* mine, and the room's as the server says; 0: none */
    char host[28];
} ludport_room;

/* format: 0 for none. */
void ludport_room_init(ludport_room *r, int format);
/* Returns 1 when the list or the leader changed; `left` and `fresh` then say where. A player who comes back in the same
 * seat keeps their place and isn't fresh. After a new welcome, players who were here before keep their places too. */
int ludport_room_on_message(ludport_room *r, const ludport_message *m);
/* The place of a player id: p.id from ludport_next_player, or m->from of a "msg". -1: unknown. */
int ludport_room_find(const ludport_room *r, const char *id);
static inline int ludport_room_i_lead(const ludport_room *r) { return r->me >= 0 && r->leader == r->me; }

/* 1: the server keeps this room for my format version. 0: it doesn't, because it is an older server, or because the
 * room was opened by a player who gave no version, such as a browser copy that doesn't set `format`. */
int ludport_room_same_format(const ludport_room *r);

#ifdef __cplusplus
}
#endif

#endif

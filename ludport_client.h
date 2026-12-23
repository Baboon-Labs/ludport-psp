/*
 * Ludport C client (see LICENSE). Portable C99 over BSD sockets.
 * Targets PSP homebrew (pspsdk/newlib) and POSIX hosts. Speaks protocol v2 over plaintext TCP (the compatibility
 * port for devices without modern TLS): each message is a 4-byte big-endian length followed by its packed values. There is
 * no JSON anywhere: you write and read values with ludport_values.h.
 *
 * The functions here are plaintext guest-only. They never negotiate TLS, never store or send a player secret or
 * durable identity proof, and never hold a reusable join token. For an encrypted connection with a lasting player
 * identity use ludport_secure_connect (ludport_secure.h), which then drives the same set/send/poll functions. There
 * is no automatic fallback between the two: a game picks one, and a failed secure connection never retries in plaintext.
 *
 * Typical use (on PSP, bring up Wi-Fi first with ludport_psp_wifi_connect from ludport_psp.h):
 *   ludport_client c;
 *   ludport_connect(&c, "play.example.com", 8789);
 *   ludport_wait_challenge(&c, 3000);
 *   ludport_register(&c, "pk_...", "PSP Player", NULL);   // ephemeral guest join on plaintext TCP
 *   while (running) {
 *     if (moved) {                                    // only when it changed
 *       ludport_values_start(&v, buf, sizeof(buf));   // ludport_values v; unsigned char buf[64];
 *       ludport_put_float(&v, "x", x, 1);
 *       ludport_set_me(&c, &v);
 *     }
 *     if (ludport_poll(&c, on_message, user_data, 0) < 0) break;  // also keeps the connection alive
 *   }
 *   ludport_close(&c);
 */
#ifndef LUDPORT_CLIENT_H
#define LUDPORT_CLIENT_H

#include <stddef.h>

#include "ludport_values.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_CLIENT_VERSION "0.13.0" /* this library's version (semver) */
#define LUDPORT_MAX_FRAME 2048 /* plaintext TCP limit announced by the server */
#define LUDPORT_MAX_PLAYERS 128 /* highest player number; as many seats as a room can have */
#define LUDPORT_PROTOCOL_VERSION 2
/* The server closes TCP connections that are silent for 60 seconds. After ludport_register, ludport_poll sends a
 * ping whenever nothing was sent for this long, so a player who stands still stays connected. */
#ifndef LUDPORT_KEEPALIVE_MS
#define LUDPORT_KEEPALIVE_MS 20000
#endif
/* With a held seat (ludport_hold_seat) both sides must notice a lost network fast: ludport_poll pings after
 * LUDPORT_HOLD_PING_MS without sending or without receiving, and returns -1 when nothing arrives for
 * LUDPORT_HOLD_DEAD_MS after a ping. The server gives up on a silent client after 15 seconds. */
#ifndef LUDPORT_HOLD_PING_MS
#define LUDPORT_HOLD_PING_MS 5000
#endif
#ifndef LUDPORT_HOLD_DEAD_MS
#define LUDPORT_HOLD_DEAD_MS 8000
#endif
/* The server holds a seat for 30 seconds and may need 15 to notice: after this long ludport_reconnect stops trying. */
#ifndef LUDPORT_HOLD_GIVE_UP_MS
#define LUDPORT_HOLD_GIVE_UP_MS 50000
#endif
#define LUDPORT_TO_HOST "host" /* ludport_send_to: whoever is host when the message reaches the server */
#define LUDPORT_NO_SEAT -2     /* ludport_reconnect: there is no held seat, join with ludport_register */

struct ludport_transport; /* set only by ludport_secure_connect; see ludport_transport.h */

/* Player ids by the short numbers that stand for them in messages. */
typedef struct {
    unsigned char ids[LUDPORT_MAX_PLAYERS + 1][12]; /* all zero: nobody has this number */
} ludport_players;

/* Totals since the connection opened, as the server's limits count them: without the 4 length bytes of each message. */
typedef struct {
    unsigned long sent_messages, sent_bytes, received_messages, received_bytes;
} ludport_traffic;

typedef struct {
    int fd;
    unsigned char buf[LUDPORT_MAX_FRAME + 4]; /* length prefix and frame */
    size_t len;
    char nonce[65]; /* from the server's challenge; public randomness, not a credential */
    int hello_sent;               /* set by ludport_register: keepalive pings start */
    unsigned long last_send_ms;   /* monotonic time of the last frame sent */
    struct ludport_transport *transport; /* NULL: plaintext guest connection */
    int stay_here;             /* set by ludport_stay_here */
    int format;                /* set by ludport_set_format */
    int open_new;              /* set by ludport_open_new_room */
    int another_if_full;       /* set by ludport_another_if_full */
    int hold_seat;             /* set by ludport_hold_seat and ludport_rejoin */
    int lost;                  /* the connection failed: ludport_close keeps the seat */
    unsigned long lost_ms;     /* monotonic time it first failed since the last welcome; 0: it didn't */
    unsigned long last_recv_ms; /* monotonic time of the last data received */
    unsigned long ping_ms;     /* when a ping of a held seat went out that nothing has followed yet; 0: none */
    char you[40];              /* this player's id */
    char host_id[40];          /* the room's host; "" while there is none */
    char rejoin[65];           /* opens this player's held seat once; never print or log it */
    char server[128];          /* where ludport_connect went, for ludport_reconnect */
    unsigned short server_port;
    ludport_players players;
    int raw_numbers;           /* set by the session: its callback gets "numbers" messages too */
    ludport_traffic traffic;
    int wait_in_line;          /* set by ludport_wait_in_line */
    int place;                 /* this player's place in line; 0: not in line */
    int my_turn;               /* the server holds a seat until ludport_take_seat */
    char ticket[65];           /* this player's place in line, for a new connection */
    unsigned opened;           /* the library's own: tells this connection from the one before it */
} ludport_client;

/* ---------- what you receive ----------
 * Your callback gets each message like this. Everything in it is valid until the callback returns.
 *
 *   static void on_message(const ludport_message *m, void *user) {
 *       ludport_player p = {0};
 *       if (strcmp(m->type, "welcome") == 0 || strcmp(m->type, "state") == 0) {
 *           while (ludport_next_player(m, &p)) {
 *               float x;
 *               if (ludport_as_float(ludport_get(p.state, "x"), &x) == 0) dots[p.number].x = x;
 *           }
 *       } else if (strcmp(m->type, "msg") == 0 && strcmp(m->name, "shot") == 0) {
 *           long power;
 *           if (ludport_as_int(ludport_get(m->data, "power"), &power) == 0) shot_by(m->from, power);
 *       }
 *   }
 */
typedef struct {
    /* "welcome", "joined", "left", "host", "state", "msg", "error", ... Ignore the ones you don't know. */
    char type[16];
    char from[32];        /* state and msg: the player it comes from, or "server"; else "" */
    int from_number;      /* that player's number, 0 for the server */
    char name[65];        /* msg: the event's name; else "" */
    ludport_value data;   /* msg: what was sent with the event. welcome, joined, left, host, error: all of it, e.g.
                           * ludport_get(m->data, "room") */
    ludport_value shared; /* welcome and state: the room's shared state, or what changed in it */
    /* The library's own. */
    const unsigned char *frame, *states, *end;
    size_t size;
    int form;
    const ludport_players *players;
} ludport_message;

typedef struct {
    char id[32];
    /* 1 to LUDPORT_MAX_PLAYERS: the same for as long as the player is in the room and you stay connected, then free for
     * someone else. Handy as an index into your own array. */
    int number;
    ludport_value name;  /* welcome only */
    ludport_value state; /* welcome: all of the player's state. state: what changed, with null for a deleted key */
    ludport_cursor at;   /* the library's own */
} ludport_player;

/* The players in a "welcome" or "state" message, one per call. Start with an empty player (= {0}). Returns 0 at the end. */
int ludport_next_player(const ludport_message *m, ludport_player *p);
/* The number of a player's id, for "joined", "left", "away" and "back", or 0. The number of a player who left stays known
 * until someone else gets it. */
int ludport_player_number(const ludport_message *m, ludport_value id);
/* For your logs: the whole message as readable text, cut when it doesn't fit. Returns out. Never use it to read values. */
const char *ludport_message_text(const ludport_message *m, char *out, size_t size);

/* It may close the connection, and also open a new one in the same ludport_client (ludport_connect, ludport_reconnect,
 * ludport_secure_connect). m and everything in it are gone after that, so copy what you need first. */
typedef void (*ludport_on_message)(const ludport_message *m, void *user);

int ludport_connect(ludport_client *c, const char *host, unsigned short port);
/* Waits for the server's challenge nonce (sent on connect). Returns 0 when received. */
int ludport_wait_challenge(ludport_client *c, int timeout_ms);
/* Join this plaintext connection as a fresh ephemeral guest. No player secret is issued, received or stored; the
 * guest can be room host and send to one player only in games with "Give these players the full game"
 * (plaintextFullPlayers) switched on. An incompatible protocol version is answered with a fatal UNSUPPORTED_VERSION
 * error and the connection closes. */
int ludport_register(ludport_client *c, const char *public_key, const char *name, const char *room);
/* Optional, between ludport_connect and ludport_register: your game chose this server itself (it measured the delay,
 * or the player picked a region), so don't send the player to a closer one. Without it, a join with no room code may
 * be answered with ROOM_ON_OTHER_SERVER: follow it once with ludport_error_route. A server that can't take the player
 * at all still answers with an error. Servers that don't know this setting ignore it. */
void ludport_stay_here(ludport_client *c);
/* Optional, the same place: the version of your game's own messages, 1 to 65535. Raise it when a new version of the game
 * sends something an old one can't read. Without a room code the server then only puts players with the same number
 * together, in the fullest open room or a new one. The code of a room with another number answers FORMAT_MISMATCH. */
void ludport_set_format(ludport_client *c, int format);
/* Before ludport_register without a room code: always a new room, also when another one has a free seat. Everybody finds it:
 * it is in the list, and other players who join without a code can get into it. An older server ignores this. */
void ludport_open_new_room(ludport_client *c);
/* Optional, the same place: when the room whose code is given is full, join another open one instead of ROOM_FULL. For a
 * room picked from a list, not for a friend's code. */
void ludport_another_if_full(ludport_client *c);

/* ---------- keeping the seat after a dropout (games with plaintextFullPlayers) ----------
 * Optional. When the connection drops, the server holds this player's seat for 30 seconds:
 *
 *   ludport_connect(&c, host, port);
 *   ludport_wait_challenge(&c, 3000);
 *   ludport_hold_seat(&c);
 *   ludport_register(&c, "pk_...", "PSP Player", NULL);
 *   ...
 *   if (ludport_poll(&c, on_message, NULL, 0) < 0) {
 *       int r = ludport_reconnect(&c);          // 0: a new "welcome" follows, same player, name and state
 *       if (r == LUDPORT_NO_SEAT) join_again(); // ludport_connect and ludport_register: a new player
 *       else if (r < 0) try_again_in_a_moment();
 *   }
 *
 * After ludport_reconnect the server may still answer with the error REJOIN_FAILED and close, when the 30 seconds are
 * over; the next ludport_reconnect then returns LUDPORT_NO_SEAT. The seat only opens on the same server and opens
 * nothing else: no saved data, scores or account. */

/* Between ludport_connect and ludport_register: asks for a held seat. Without it, or when the game or the server
 * doesn't offer it, a dropped connection leaves the room at once. */
void ludport_hold_seat(ludport_client *c);
/* Takes the held seat back after ludport_poll or a send returned -1. Connects to the same server and waits up to 3
 * seconds for its first message. Returns 0 when the request is on its way, -1 when the server couldn't be reached (the
 * seat may still be held: try again), LUDPORT_NO_SEAT when there is none (any more). */
int ludport_reconnect(ludport_client *c);
/* The two halves of ludport_reconnect, for a game that connects by itself: the token from the last welcome ("" when
 * no seat is held; copy it before ludport_connect clears the struct), and the hello that uses it on a new connection,
 * in place of ludport_register. A token works once: every welcome brings a new one. Never print or log it. */
const char *ludport_rejoin_token(const ludport_client *c);
int ludport_rejoin(ludport_client *c, const char *token);

/* ---------- waiting in line for a full game (games with waitingLine) ----------
 * Optional. When the game is full, the player waits in line instead of getting an error:
 *
 *   ludport_connect(&c, host, port);
 *   ludport_wait_challenge(&c, 3000);
 *   ludport_wait_in_line(&c, NULL);
 *   ludport_register(&c, "pk_...", "PSP Player", NULL);
 *   ...
 *   // on_message gets "waiting" when the place changes: show ludport_line_place(&c), "You're number 3 in line"
 *   // and "turn" when a seat is free: it is held for "seconds" (15) seconds
 *   if (ludport_is_my_turn(&c)) ludport_take_seat(&c);   // at once, or after the player pressed a button
 *   // then "welcome", as in any join
 *
 * Keep calling ludport_poll while waiting: it keeps the place. With a free seat "welcome" comes right away, and so does
 * the usual error when the game has no waiting line. A player who doesn't take the seat in time gets the error
 * TURN_MISSED. When the connection drops, or ROOM_ON_OTHER_SERVER sends the player to another server, the place is
 * kept for 30 seconds: copy ludport_line_ticket, connect again and pass it to ludport_wait_in_line. */

/* Between ludport_connect and ludport_register: wait when the game is full. ticket: NULL, or the one from before. */
void ludport_wait_in_line(ludport_client *c, const char *ticket);
/* This player's place, 1 for the next one; 0 when not waiting. Kept up to date by ludport_poll. */
int ludport_line_place(const ludport_client *c);
/* 1 from "turn" until ludport_take_seat. */
int ludport_is_my_turn(const ludport_client *c);
/* Takes the seat that is held for this player: "welcome" follows. Returns 0 when sent, -1 when it isn't their turn or
 * the connection failed. */
int ludport_take_seat(ludport_client *c);
/* Finds this place again on a new connection; "" when not in line. Copy it before ludport_connect clears the struct. */
const char *ludport_line_ticket(const ludport_client *c);

/* Leaves the room, or the line, for good and closes the connection: the others see "left" at once and no seat is held. */
void ludport_leave(ludport_client *c);
/* Merges values into this player's state (see ludport_values.h): the keys in it change, null deletes one, the rest stays.
 * This and the calls below return 0 when it was sent, -1 when it doesn't fit or the connection failed. */
int ludport_set_me(ludport_client *c, const ludport_values *patch);
/* The same for the state the room shares. A kept world arrives in the "welcome" message's shared state. The game's
 * sharedWrite setting decides who may write (SHARED_WRITE_DENIED otherwise). */
int ludport_set_shared(ludport_client *c, const ludport_values *patch);
/* Sends a game event to everyone else. data may be NULL. */
int ludport_send_event(ludport_client *c, const char *name, const ludport_values *data);
/* The same with raw bytes as its data, straight from your memory: read them with ludport_as_bytes(m->data, ...). About
 * 2,000 fit in one message. */
int ludport_send_event_bytes(ludport_client *c, const char *name, const void *bytes, size_t n);
/* The same to one player only: a player id, or LUDPORT_TO_HOST. The server answers UNKNOWN_PLAYER when that player isn't
 * in the room, PLAYER_AWAY while their connection is lost, and GUEST_NOT_ALLOWED when the game doesn't have
 * plaintextFullPlayers and one of the two is a plaintext guest. */
int ludport_send_to(ludport_client *c, const char *to, const char *name, const ludport_values *data);
/* 1 while this player is the room's host. Kept up to date by ludport_poll. */
int ludport_is_host(const ludport_client *c);
/* Asks for the lobbies: the open rooms of a game that lists them. Between ludport_wait_challenge and ludport_register, on
 * the same connection. The answer reaches your callback as "rooms". Walk ludport_get(m->data, "rooms") with ludport_next:
 * each pair is a room's code and an object with its players, maxPlayers and region. */
int ludport_ask_rooms(ludport_client *c, const char *public_key);
/* Asks the server for a sign of life. ludport_poll already does this when needed; the server answers with "pong". */
int ludport_ping(ludport_client *c);
/* Waits up to timeout_ms for data (0: just check) and dispatches complete messages to cb, which may be NULL.
 * Sends a keepalive ping first if nothing was sent for LUDPORT_KEEPALIVE_MS since ludport_register.
 * Returns 1 if data arrived, 0 if none, <0 when the connection closed or failed. Call it every frame. */
int ludport_poll(ludport_client *c, ludport_on_message cb, void *user, int timeout_ms);
/* Closes the connection. With a held seat: leaves the room like ludport_leave when the connection works, and keeps the
 * seat for ludport_reconnect when it was lost. */
void ludport_close(ludport_client *c);

/* Reads the route of a ROOM_ON_OTHER_SERVER or REGION_NOT_ALLOWED error: the server to connect to instead. Returns 0 when
 * there is one. region may be NULL. Follow a route at most once per join. */
int ludport_error_route(const ludport_message *m, char *host, size_t host_len, unsigned short *plaintext_port,
                        char *region, size_t region_len);
/* The same for a secure connection (ludport_secure_connect): gives the route's TLS port, never a plaintext one. */
int ludport_error_route_tls(const ludport_message *m, char *host, size_t host_len, unsigned short *tls_port,
                            char *region, size_t region_len);

#ifdef __cplusplus
}
#endif

#endif

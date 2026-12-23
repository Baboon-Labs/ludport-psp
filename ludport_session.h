/*
 * Ludport C client (see LICENSE): the session, the recommended way to play online. No call here ever waits for the network,
 * so you can use it straight from the game's main loop. Joining Wi-Fi, connecting, sending and reconnecting happen on
 * one thread inside the library, and the game never needs a lock.
 *
 *   static void on_message(const ludport_message *m, void *user) { ... }   // on YOUR thread
 *
 *   ludport_session_options o;
 *   ludport_session_options_init(&o);
 *   o.public_key = "pk_...";
 *   o.name = "PSP Player";
 *   o.servers[0].host = "your-server.ludport.com";
 *   o.servers[0].port = 8789;
 *   ludport_session_start(&o);                               // returns at once
 *   while (running) {                                        // once per frame
 *       ludport_session_update(on_message, NULL);            // delivers what arrived
 *       if (ludport_session_state() == LUDPORT_SESSION_ONLINE) {
 *           if (moved) {                                     // only when it changed
 *               ludport_values_start(&v, buf, sizeof(buf));  // ludport_values v; unsigned char buf[64];
 *               ludport_put_float(&v, "x", x, 1);
 *               ludport_session_set_me(&v);
 *           }
 *       } else show(ludport_session_problem(), ludport_session_fix());
 *       draw();
 *   }
 *   ludport_session_shutdown();                              // when quitting: about half a second at most
 *
 * There is one session per game. Call everything from one thread, normally the main loop, except stop() and
 * shutdown(), which any thread may call.
 *
 * Every "welcome" your callback gets means "you just joined": the first time and after every reconnect. Replace your
 * list of players with the one in the message and send your own state again. Its "you" is a new id, unless the player got
 * their old place back: the secure connection always keeps the player (without player_file until the game quits), and a
 * plaintext player keeps their seat for about 30 seconds in a game with plaintextFullPlayers. The session asks for that by
 * itself.
 *
 * What it costs: one thread (16 KB of stack, or 32 KB with the secure connection; priority 0x28, below a game's main
 * thread at 0x20) and about 27 KB of fixed memory. No allocation per message. The secure connection also uses the heap
 * listed in ludport_secure.h.
 */
#ifndef LUDPORT_SESSION_H
#define LUDPORT_SESSION_H

#include "ludport_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Memory for messages waiting to be sent, and for received messages waiting for update(). Each must be a multiple of
 * 8. A received message that is larger than the second (a big welcome on the secure connection) is still delivered,
 * without a copy. To change a size, compile the library with it. */
#ifndef LUDPORT_SESSION_OUT_BYTES
#define LUDPORT_SESSION_OUT_BYTES 8192
#endif
#ifndef LUDPORT_SESSION_IN_BYTES
#define LUDPORT_SESSION_IN_BYTES 8192
#endif

#define LUDPORT_SESSION_SERVERS 4

typedef enum {
    LUDPORT_SESSION_OFF = 0,      /* not started, or stopped */
    LUDPORT_SESSION_JOINING_WIFI, /* PSP only */
    LUDPORT_SESSION_CONNECTING,   /* reaching the game server */
    LUDPORT_SESSION_JOINING_ROOM, /* connected, waiting for a place in a room (part of CONNECTING when secure) */
    LUDPORT_SESSION_ONLINE,       /* in a room: set_me, set_shared and send_event work */
    LUDPORT_SESSION_RECONNECTING, /* the connection was lost; it is trying again by itself */
    LUDPORT_SESSION_FULL,         /* the room or the game is full. Nothing more happens until start() */
    LUDPORT_SESSION_FAILED,       /* it gave up; see problem() and fix(). Nothing more happens until start() */
    LUDPORT_SESSION_WAITING,      /* wait_in_line: the game is full and the player is in line, see line_place() */
    LUDPORT_SESSION_YOUR_TURN     /* wait_in_line with confirm_turn: a place is held until take_seat() */
} ludport_session_status;

/* What the calls below return. */
enum {
    LUDPORT_SESSION_OK = 0,
    LUDPORT_SESSION_QUEUE_FULL = -40,  /* not queued: too much is waiting to be sent. Try again next frame */
    LUDPORT_SESSION_NOT_ONLINE = -41,  /* not queued: not in a room right now */
    LUDPORT_SESSION_TOO_BIG = -42,     /* not queued: larger than one message may be (2,048 bytes in all) */
    LUDPORT_SESSION_BAD_OPTIONS = -43, /* start: public key or server missing, a text too long, or a bigger stack */
    LUDPORT_SESSION_RUNNING = -44,     /* start: already running, call stop() first */
    LUDPORT_SESSION_NO_THREAD = -45,   /* start: the system could not start the thread */
    LUDPORT_SESSION_BUSY = -46,        /* run: a job is already waiting or running */
    LUDPORT_SESSION_NOT_YOUR_TURN = -47 /* take_seat: no place is held for this player right now */
};

typedef struct {
    const char *host;    /* a name or an IPv4 address */
    unsigned short port; /* 8789 for plaintext, 8790 for the secure connection */
} ludport_session_server;

struct ludport_session_secure; /* from ludport_secure.h */

/* start() copies every text here, so it may be on the stack. Only ca_pem must stay valid while running. */
typedef struct {
    const char *public_key; /* the game's public key, pk_... */
    const char *name;       /* shown to other players; NULL: "Player" */
    const char *room;       /* a room code; NULL or "": any open room */
    /* Tried in this order: the next one when one can't be reached. The first empty host ends the list. If a server
     * says the player belongs on another one, the session goes there, at most once per attempt. */
    ludport_session_server servers[LUDPORT_SESSION_SERVERS];
    int max_tries;          /* tries to get back after a lost connection before FAILED; 0: 8, about two minutes. Without
                             * Wi-Fi it goes on for 15 seconds times this number */

    /* 1: when the game is full, wait in line instead of ending in FULL (games with the waitingLine setting; without it
     * FULL comes as usual). The state is then WAITING and problem() says "You are number 3 in line.". The player joins by
     * themselves when it is their turn. The session keeps the place over a short dropout. */
    int wait_in_line;
    int confirm_turn;       /* 1: with wait_in_line, first ask the player: YOUR_TURN, and take_seat() within 15 s */

    int stay_here;          /* 1: your game chose the server itself, so never move the player to a closer one */
    int format;             /* the version of your game's own messages, 1 to 65535; 0: none. Raise it when a new version
                             * sends something an old one can't read: the server then never puts the two together, and
                             * the code of a room with another version gives FAILED with FORMAT_MISMATCH */
    int another_if_full;    /* 1: when `room` is full, any open room will do. For a room picked from a list */
    int open_new;           /* 1, without `room`: always a new room, in the list for everybody */
    int list_only;          /* 1: join nothing, only ask for the list of open rooms. The callback gets "rooms" (see
                             * ludport_ask_rooms), and the session is OFF again. FAILED when there is no list to get */

    /* The encrypted connection with a lasting player: secure = ludport_session_use_secure() from ludport_secure.h.
     * NULL: a plaintext guest. One never falls back to the other. */
    const struct ludport_session_secure *secure;
    const char *player_file; /* secure only: keeps the player between launches. NULL: the next launch is a new player */
    const char *ca_pem;      /* secure only, see ludport_secure_options */

    int thread_priority; /* PSP: 0 for 0x28. Keep it a larger number than your main thread's */
    int thread_stack;    /* bytes; 0 for 16 KB, or 32 KB with secure. Jobs (see run) use this stack too. The thread
                          * stays between runs, so before a start() that needs a bigger stack, call shutdown() */
} ludport_session_options;

void ludport_session_options_init(ludport_session_options *o);

/* Starts connecting and returns at once. Also right after stop(), and after FULL or FAILED to try again. */
int ludport_session_start(const ludport_session_options *o);

/* Call once per frame. Calls cb on this thread for each message that arrived: welcome, joined, left, state, msg,
 * error and the rest, as ludport_poll does, except the connection's own challenge and pong. A message and everything in
 * it is valid until cb returns. cb may be NULL.
 * Returns how many messages it delivered. You may call every function here from inside cb. */
int ludport_session_update(ludport_on_message cb, void *user);

ludport_session_status ludport_session_state(void);

/* What is wrong and what the player can do, in plain words; "" when there is nothing to say. Never NULL. Valid until
 * the next call to update(), state(), is_host(), take_seat() or start(). */
const char *ludport_session_problem(void);
const char *ludport_session_fix(void);
/* The error's code, such as "ROOM_FULL" or "WIFI_OFF", for your own decisions and logs. "" when there is none. */
const char *ludport_session_problem_code(void);

/* The player's place in line while WAITING, 1 for the next one. 0 in every other state. */
int ludport_session_line_place(void);
/* While YOUR_TURN: takes the place that is held for the player, and the session goes ONLINE. Offer stop() next to it, for
 * a player who no longer wants to play: the next one in line then gets the place at once. A player who does neither in
 * time ends in FAILED with the code TURN_MISSED. */
int ludport_session_take_seat(void);

/* Queue a message and return at once. LUDPORT_SESSION_OK means it is queued. Anything else means it is not, and why.
 * Messages go out in order, normally within 10 ms. If the connection is lost first, see ludport_session_unsent. */
int ludport_session_set_me(const ludport_values *patch);
int ludport_session_set_shared(const ludport_values *patch);
/* The same for a decision that only counts now, such as "it is Ada's turn": given up when the connection is lost first, also
 * when the player comes back in the same seat. By then another player may have decided. */
int ludport_session_set_shared_now(const ludport_values *patch);
int ludport_session_send_event(const char *name, const ludport_values *data); /* data may be NULL */
/* An event with raw bytes, see ludport_send_event_bytes. */
int ludport_session_send_event_bytes(const char *name, const void *bytes, size_t n);
/* An event to one player: a player id, or LUDPORT_TO_HOST (see ludport_send_to for who may). */
int ludport_session_send_to(const char *to, const char *name, const ludport_values *data);
/* For ludport_map.h: a message of the room's map. */
int ludport_session_send_map(const void *frame, size_t n);
/* Asks the server for the time. number: 1 or more, to recognize the answer. It reaches the callback as "pong", with in
 * m->data: n (your number), time (how long the room has been open, in ms; not there on an older server), sent and got
 * (when this device sent the question and got the answer, in ms on its own clock from 0 to 2^31, so a slow frame doesn't
 * count). One at a time: a new question replaces one that has no answer yet. It counts as a message. */
int ludport_session_ping(unsigned long number);

/* 1 while this player is the room's host, as of the messages update() has delivered. The callback also gets "host" when
 * it changes in a game that gives plaintext players the full game (plaintextFullPlayers). */
int ludport_session_is_host(void);

/* How many queued messages were given up since start(), because the connection was lost and the player came back as a
 * new one: old moves and events would be wrong there. A player who comes back in the same seat loses none of them, except
 * what was sent with ludport_session_set_shared_now. A
 * message that was already on its way when the connection died can't be counted; the network doesn't tell. */
unsigned long ludport_session_unsent(void);

/* What was sent and received since the program started, as the server's limits count it (see ludport_traffic), pings and
 * the hello included. waiting: queued and not sent yet. */
typedef struct {
    unsigned sent_messages, sent_bytes, received_messages, received_bytes, waiting_messages, waiting_bytes;
} ludport_session_traffic;
void ludport_session_get_traffic(ludport_session_traffic *out);

/* Leaves the room. Returns at once in every state, also in the middle of joining Wi-Fi: state() is OFF from here on,
 * and nothing more is delivered. The thread tidies up by itself. Wi-Fi stays connected. */
void ludport_session_stop(void);

/* For quitting the game: stop(), then waits until the thread has ended, at most half a second. Returns 0 when it
 * ended, 1 when it is still held up inside the system (then just quit, that is safe). In a HOME-button exit callback
 * only set your own flag, and call this from the main loop. */
int ludport_session_shutdown(void);

/* ---------- your own slow work: saves, leaderboards ----------
 * Runs job(user) once on the session's thread, then done(user) from your next update(). So job may wait for the
 * network, and done may touch the game without a lock. The secure library allows one thread at a time, and this is
 * how ludport_data.h calls share it with the room. Works in every state; if the session was never started, call
 * ludport_session_start first. One job at a time: LUDPORT_SESSION_BUSY otherwise. done may be NULL.
 * stop() doesn't cancel a job; before shutdown(), wait for done. In a long job call ludport_session_breathe() while
 * waiting (it fits ludport_data_options.on_wait), so the room stays connected. */
int ludport_session_run(void (*job)(void *user), void (*done)(void *user), void *user);
void ludport_session_breathe(void *unused);
/* For ludport_nettest.h, as a job: this connection counts as lost, and the session makes a new one. */
void ludport_session_lose(void *unused);

#ifdef __cplusplus
}
#endif

#endif

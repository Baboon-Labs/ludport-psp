/*
 * Ludport C client (see LICENSE): the secure connection. TLS 1.3 to a Ludport game server's TLS port (8790), with strict
 * certificate checks and a lasting player identity. Built from Mbed TLS 4.1 (Apache-2.0) and jitterentropy
 * (BSD-3-Clause); see SECURE.md for how to build and link it.
 *
 *   ludport_client c;
 *   ludport_secure_options o;
 *   ludport_secure_options_init(&o);
 *   o.host = "your-server.ludport.com";   // tcp.host from get_game_status
 *   o.port = 8790;                // tcp.tlsPort
 *   o.public_key = "pk_...";
 *   o.name = "PSP Player";
 *   o.player_file = "ludport_player.txt";  // next to EBOOT.PBP; keeps the player between launches
 *   int err = ludport_secure_connect(&c, &o, on_message, NULL);  // on_message also gets the "welcome"
 *   if (err != LUDPORT_SECURE_OK) show(ludport_secure_error_message(err), ludport_secure_error_fix(err));
 *   // then ludport_set_me, ludport_send_event, ludport_poll and ludport_close, exactly as for a guest
 *
 * What it guarantees:
 * - Encrypted or nothing. If anything fails (randomness, clock, certificate, handshake), it returns an error and
 *   never retries over plaintext TCP. Plaintext guests (ludport_connect + ludport_register) are unchanged.
 * - The server must prove it is `host`: a certificate chain to one of the built-in roots (Let's Encrypt for game
 *   servers; Let's Encrypt, Google Trust Services and SSL.com for the API) with that name, valid now. There is no
 *   "accept anyway".
 * - A clock that is plainly wrong is reported as LUDPORT_SECURE_CLOCK_WRONG (code PSP_CLOCK_WRONG), with the date
 *   the device shows, so the player can fix it in Settings.
 * - Keys come from jitterentropy, a CPU timing noise source with its SP 800-90B health tests on. If it can't start
 *   or fails a health test, the connection is refused with LUDPORT_SECURE_NO_RANDOMNESS.
 * - The player secret is sent once by the server, saved to player_file and never sent back: later connections
 *   prove it with HMAC-SHA256 over the server's one-time challenge. A rejected saved player is never replaced
 *   automatically; the file stays as it is (it may hold progress) and the game decides (LUDPORT_SECURE_PLAYER_REJECTED).
 *
 * Memory: about 60 KB of heap during the handshake and 40 to 110 KB while connected (TLS buffers and a receive
 * buffer for welcome snapshots up to 64 KiB). The handshake takes a PSP about 2.3 seconds, and 0.4 when it resumes an earlier one.
 */
#ifndef LUDPORT_SECURE_H
#define LUDPORT_SECURE_H

#include "ludport_client.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_SECURE_DEFAULT_PORT 8790

enum {
    LUDPORT_SECURE_OK = 0,
    LUDPORT_SECURE_WAITING = 1,           /* only with wait_in_line: connected, and the player is in line */
    LUDPORT_SECURE_BAD_OPTIONS = -20,     /* host, port or public_key missing, or public_key or player_file too long */
    LUDPORT_SECURE_NO_RANDOMNESS = -21,   /* the random number source did not start or failed a health test */
    LUDPORT_SECURE_CLOCK_WRONG = -22,     /* the device's date is wrong, so certificates can't be checked */
    LUDPORT_SECURE_UNREACHABLE = -23,     /* no TCP connection to host:port (name lookup or connect failed) */
    LUDPORT_SECURE_HANDSHAKE_FAILED = -24,/* the TLS 1.3 handshake failed (or timed out) */
    LUDPORT_SECURE_UNTRUSTED = -25,       /* the server's certificate is not valid for this host name */
    LUDPORT_SECURE_NO_MEMORY = -26,       /* not enough heap for the connection */
    LUDPORT_SECURE_TIMEOUT = -27,         /* connected, but no challenge or welcome in time */
    LUDPORT_SECURE_PLAYER_REJECTED = -28, /* the saved player could not sign in; the file is kept */
    LUDPORT_SECURE_PLAYER_FILE = -29,     /* the player file could not be read or written */
    LUDPORT_SECURE_SERVER_ERROR = -30,    /* the server refused the join; the error went to the callback */
    LUDPORT_SECURE_CLOSED = -31,          /* the server closed the connection during the join or request */
    LUDPORT_SECURE_RESPONSE_TOO_LARGE = -32, /* an HTTPS response did not fit in body_size */
    LUDPORT_SECURE_BAD_RESPONSE = -33,    /* an HTTPS response was cut off or not HTTP/1.1 */
    LUDPORT_SECURE_EMULATOR = -34         /* running in a PSP emulator, whose timer gives no usable randomness */
};

/* A player kept in memory, see ludport_secure_options.player. Holds a secret: never print or send it. */
typedef struct {
    char id[48], secret[160];
} ludport_secure_player;

/* Every text here is copied or used before ludport_secure_connect returns, so it may be on the stack. */
typedef struct {
    const char *host;        /* game server name, e.g. "your-server.ludport.com"; also the name the certificate must match */
    unsigned short port;     /* its TLS port, normally 8790 */
    const char *public_key;  /* the game's public key, pk_... */
    const char *name;        /* display name; NULL: "Player" */
    const char *room;        /* room code to join; NULL or "": matchmaking */
    /* File that keeps the player's id and secret between launches. NULL: a new player on every connection, unless you
     * set player below. On a PSP use a path next to EBOOT.PBP, for example "ludport_player.txt". */
    const char *player_file;
    /* PEM certificates to trust instead of the built-in roots (a local test server, a private CA). NULL: built-in.
     * Verification stays strict either way. */
    const char *ca_pem;
    /* For the whole connect, handshake and join; default 15000. On top of it come ludport_secure_init, once per launch, and
     * up to a few seconds when the server's name can't be looked up. */
    int timeout_ms;
    /* 1: your game chose this server itself, so don't send the player to a closer one (see ludport_stay_here). With 0
     * a join without a room code may fail with LUDPORT_SECURE_SERVER_ERROR and ROOM_ON_OTHER_SERVER in the callback:
     * read its route with ludport_error_route_tls and connect once more, to that host and port. */
    int stay_here;
    int format;          /* see ludport_set_format; 0: none */
    int another_if_full; /* 1: see ludport_another_if_full */
    int open_new;        /* 1: see ludport_open_new_room */
    int list_only;       /* 1: join nothing, only ask for the list (ludport_ask_rooms). It returns once "rooms" has reached cb */
    /* 1: when the game is full, wait in line (see ludport_wait_in_line). ludport_secure_connect then returns
     * LUDPORT_SECURE_WAITING with the connection open: go on with ludport_poll, ludport_line_place and
     * ludport_take_seat until the "welcome". line_ticket: NULL, or a copy of ludport_line_ticket from before. */
    int wait_in_line;
    const char *line_ticket;
    /* Lets another thread give up the connect: it stops with LUDPORT_SECURE_CLOSED soon after *keep_going becomes 0.
     * The session sets it, and it must stay valid until the connection is closed. NULL: only timeout_ms counts. */
    volatile int *keep_going;
    /* Without player_file: keeps the player here, so the next connection is the same player for as long as your program
     * runs. Start with an empty one (= {{0}}) for each game (public_key). It must stay valid until the connection is closed;
     * it is emptied when the server refuses that player. NULL: not kept. The session does this by itself. */
    ludport_secure_player *player;
} ludport_secure_options;

void ludport_secure_options_init(ludport_secure_options *o);

/* Connects, checks the server, signs in the saved player (or registers a new one and saves it) and waits for the
 * "welcome", which is delivered to cb like every later message. Returns LUDPORT_SECURE_OK, LUDPORT_SECURE_WAITING
 * (only with wait_in_line) or an error above. On error the connection is closed. cb may be NULL. */
int ludport_secure_connect(ludport_client *c, const ludport_secure_options *o, ludport_on_message cb, void *user);

/* After waiting in line and the "welcome": 0 if a new player could not be written to player_file. They can play, but
 * the next launch starts a new player. (Without a line, ludport_secure_connect returns LUDPORT_SECURE_PLAYER_FILE.) */
int ludport_secure_player_saved(const ludport_client *c);
/* For the session (ludport_session.h): options.secure = ludport_session_use_secure() makes it connect this way. */
struct ludport_session_secure {
    int (*prepare)(void); /* ludport_secure_init: about 11 s on a PSP, once per launch */
    int (*connect)(ludport_client *c, const ludport_secure_options *o, ludport_on_message cb, void *user);
    const char *(*error_code)(int err);
    const char *(*error_message)(int err);
    const char *(*error_fix)(int err);
    int (*player_saved)(const ludport_client *c);
};
const struct ludport_session_secure *ludport_session_use_secure(void);

/* After LUDPORT_SECURE_PLAYER_REJECTED: 1 if the server allows starting a new player for this game, 0 if it said
 * newPlayerAllowed: false (the game has saved data for that player; offer recovery instead). */
int ludport_secure_new_player_allowed(void);

/* Starts over as a new player on the next connection, only when the player asks for it: renames player_file to
 * player_file + ".old" (replacing an older .old), so this player isn't deleted. Returns 0 on success. */
int ludport_secure_start_new_player(const char *player_file);

/* Starts the random number source now (it also starts on the first connect). Useful behind a title screen: on a
 * PSP the health tests take a moment. Returns LUDPORT_SECURE_OK, LUDPORT_SECURE_NO_RANDOMNESS, or
 * LUDPORT_SECURE_EMULATOR in an emulator that can't provide randomness. An emulator's PSP clock counts emulated CPU
 * cycles, so the timing noise the keys come from is predictable there. A PPSSPP that offers the host computer's
 * random generator ("kemulator:" GET_RANDOM) is used instead (SECURE.md, "Emulators"). Library builds made with
 * LUDPORT_TEST_ONLY_INSECURE_EMULATOR skip the refusal for automated tests and must never be shipped. */
int ludport_secure_init(void);

/* ---------- HTTPS requests to the Ludport HTTP API (data calls) ----------
 *
 *   char body[4096];
 *   ludport_https_request rq;
 *   ludport_https_response rs = {0};
 *   ludport_https_request_init(&rq);
 *   rq.host = "api.ludport.com";
 *   rq.method = "GET";
 *   rq.path = "/v1/...";
 *   rq.authorization = "Bearer ...";    // optional
 *   rs.body = body; rs.body_size = sizeof(body);
 *   int err = ludport_https_send(&rq, &rs);   // then rs.status (200, 404, ...) and rs.body (NUL-terminated)
 *
 * Same guarantees as the game connection: TLS 1.3 only, built-in roots for the API (Let's Encrypt, Google Trust
 * Services, SSL.com), strict name and date checks, PSP_CLOCK_WRONG, no plain HTTP. One request per connection
 * (Connection: close); a second request to the same host resumes the TLS session. An HTTP error status is not a
 * library error: err is LUDPORT_SECURE_OK and rs.body holds the API's error (code, message, fix). */
typedef struct {
    const char *method;        /* "GET" (default), "POST", "PUT", "PATCH", "DELETE" */
    const char *host;          /* e.g. "api.ludport.com"; the certificate must match it */
    unsigned short port;       /* default 443 */
    const char *path;          /* starts with "/", already URL-encoded */
    const char *authorization; /* the whole Authorization value, e.g. "Bearer ..."; NULL for none */
    const char *idempotency_key; /* "Idempotency-Key" value for a retry-safe write (e.g. "op_..."); NULL for none */
    const char *content_type;  /* default "application/json" when there is a body */
    const char *body;          /* may be res->body (the same buffer): the request is sent before the answer is read */
    size_t body_len;
    const char *ca_pem;        /* trust these PEM roots instead of the built-in ones (local tests) */
    int timeout_ms;            /* whole request, connecting included; default 15000 (see ludport_secure_options.timeout_ms) */
} ludport_https_request;

typedef struct {
    int status;       /* HTTP status, 0 if no response was read */
    char *body;       /* the caller's buffer: receives the response body, NUL-terminated */
    size_t body_size; /* its size; the response headers must fit in it too (they are read there first) */
    size_t body_len;  /* body bytes received */
} ludport_https_response;

void ludport_https_request_init(ludport_https_request *r);
int ludport_https_send(const ludport_https_request *r, ludport_https_response *res);

/* Stable code ("PSP_CLOCK_WRONG", "SECURE_UNTRUSTED", ...), plain-language text and what the player can do. Never NULL. */
const char *ludport_secure_error_code(int err);
const char *ludport_secure_error_message(int err);
const char *ludport_secure_error_fix(int err);

/* For LUDPORT_SECURE_CLOCK_WRONG: the date the device showed, "YYYY-MM-DD". Empty otherwise. */
const char *ludport_secure_device_date(void);

/* Details of the last connect for logs and tests: TLS version and cipher suite, handshake milliseconds, whether
 * the session was resumed, and the Mbed TLS error number (0 if none). Never contains secrets. */
typedef struct {
    char tls_version[16];
    char cipher_suite[48];
    unsigned long handshake_ms;
    int resumed;
    int mbedtls_error;
    unsigned int verify_flags; /* Mbed TLS certificate verification flags, 0 when the chain was accepted */
    unsigned long heap_now;    /* bytes Mbed TLS holds right now (all connections) */
    unsigned long heap_peak;   /* most bytes Mbed TLS held at once since start */
} ludport_secure_info;
void ludport_secure_last_info(ludport_secure_info *out);

#ifdef __cplusplus
}
#endif

#endif

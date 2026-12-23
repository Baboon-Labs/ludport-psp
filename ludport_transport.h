/*
 * Ludport C client (see LICENSE): internal hook between ludport_client.c and the secure connection (ludport_secure.c).
 * Games don't use this header. A plaintext guest connection has no transport (c->transport is NULL); then the
 * client reads and writes the socket itself with 2,048-byte frames, exactly as in 0.1.0.
 */
#ifndef LUDPORT_TRANSPORT_H
#define LUDPORT_TRANSPORT_H

#include <stddef.h>
#include <sys/socket.h>

#include "ludport_client.h"

#ifdef __cplusplus
extern "C" {
#endif

struct ludport_transport {
    /* Writes all n bytes. 0 on success. */
    int (*send)(ludport_client *c, const unsigned char *p, size_t n);
    /* Reads up to n bytes, waiting at most timeout_ms. Returns bytes read, 0 when none arrived, <0 on failure. */
    int (*recv)(ludport_client *c, unsigned char *p, size_t n, int timeout_ms);
    /* Sees each message before the game does. Returns 1 to keep it from the game (a credential reply). */
    int (*capture)(ludport_client *c, const ludport_message *m);
    /* Ends the connection and frees what the transport holds. */
    void (*close)(ludport_client *c);
    unsigned char *rbuf; /* receive buffer used instead of c->buf */
    size_t rcap;         /* its size in bytes */
    size_t max_frame;    /* largest frame in either direction */
};

/* Opens the TCP connection only (IPv4 literal or host name). Returns the socket, or -1. */
int ludport_tcp_open(const char *host, unsigned short port);
/* The same with a time limit, for the session's thread and the secure connection: gives up after timeout_ms, or soon after *keep_going becomes
 * 0 (NULL: only the time limit). The socket it returns never blocks: send() and recv() answer EAGAIN instead. Looking
 * up a name takes at most about two seconds a try on a PSP; on other systems the resolver decides. */
int ludport_tcp_open_within(const char *host, unsigned short port, int timeout_ms, volatile int *keep_going);
/* For a socket that never blocks: waits up to timeout_ms until it can be written (or read). Returns 1 when it can,
 * 0 when not yet, -1 when the socket failed. */
int ludport_socket_wait(int fd, int for_writing, int timeout_ms);

/* Flags for send(): writing to a connection the server closed returns an error instead of ending the process with
 * SIGPIPE (Linux; macOS uses SO_NOSIGPIPE on the socket, and the PSP has no signals). */
#if defined(MSG_NOSIGNAL) && !defined(__PSP__)
#define LUDPORT_SEND_FLAGS MSG_NOSIGNAL
#else
#define LUDPORT_SEND_FLAGS 0
#endif

/* A number for ludport_client.opened: another one for every connection. */
unsigned ludport_next_connection(void);

/* 0 once another thread asked to give up. */
#define LUDPORT_KEEP_GOING(flag) (!(flag) || __atomic_load_n((flag), __ATOMIC_SEQ_CST))

/* How long one message may take to leave on a session's or a secure connection, before that connection counts as lost. */
#define LUDPORT_SEND_LIMIT_MS 25000UL

/* Starts a hello in v, with what every join says: the protocol version and the options of this connection. */
void ludport_hello_start(const ludport_client *c, ludport_values *v, void *buf, size_t size);
/* Adds the player's name; a very long one is cut. NULL: "Player". */
void ludport_hello_name(ludport_values *v, const char *name);
/* Sends one whole message: v holds its fields, "t" among them. */
int ludport_send_whole(ludport_client *c, const ludport_values *v);
/* Sends a message that is already packed. */
int ludport_send_frame(ludport_client *c, const unsigned char *frame, size_t n);
/* Reads one frame of the server into m, which points into it. Player numbers are kept in players. Returns 1 when there is
 * a message, 0 for a frame that isn't understood and is ignored. */
int ludport_message_read(ludport_message *m, ludport_players *players, const unsigned char *frame, size_t n);

/* The first byte of a frame that is one whole message, "t" and all: from the server. */
#define LUDPORT_FRAME_WHOLE 0x06
/* And of each kind of frame a client sends for set_me, set_shared and events. */
#define LUDPORT_FRAME_ME 0x11
#define LUDPORT_FRAME_SHARED 0x12
#define LUDPORT_FRAME_EVENT 0x13
#define LUDPORT_FRAME_TO 0x14
/* The room's map (ludport_map.h): from the server, and to it. */
#define LUDPORT_FRAME_AREA 0x08
#define LUDPORT_FRAME_CHANGED 0x09
#define LUDPORT_FRAME_WATCH 0x15
#define LUDPORT_FRAME_CELLS 0x16
/* Sends one of these. name: events only. to: LUDPORT_FRAME_TO only. value: what goes with it, already packed. */
int ludport_send_packed(ludport_client *c, int kind, const char *to, const char *name, const unsigned char *value, size_t n);
/* The most a frame of this kind adds around its value. */
size_t ludport_packed_overhead(int kind, const char *to, const char *name);

#ifdef __cplusplus
}
#endif

#endif

/*
 * Ludport C client (see LICENSE): the sender. Set your values every frame; it sends what changed, at the rate you choose.
 *
 *   static ludport_sender sender;
 *   static ludport_send_value values[4];
 *   ludport_sender_init(&sender, ludport_net_session(), values, 4);
 *   ludport_sender_rate(&sender, 15);
 *   ludport_sender_times(&sender);                                       // for ludport_smooth.h
 *   X = ludport_sender_number(&sender, "x", 0, LUDPORT_SEND_NORMAL);      // whole pixels
 *   A = ludport_sender_number(&sender, "a", 2, LUDPORT_SEND_NORMAL);      // two decimals
 *   H = ludport_sender_number(&sender, "hp", 0, LUDPORT_SEND_FIRST);
 *   once per frame:
 *       ludport_sender_set(&sender, X, car.x);
 *       ludport_sender_set(&sender, A, car.angle);
 *       ludport_sender_update(&sender, now);
 *   ludport_sender_event(&sender, "goal", NULL);                          // goes out before any value
 *
 * What it sends is an ordinary change of this player's state, as from ludport_session_set_me, so every player in the room
 * reads it as always.
 *
 * Speed limit: it learns the limits from the server ("welcome" and "limits"), so nothing here changes when they do. It
 * stays below nine tenths of them. It counts everything this player really sends: its own messages, the other helpers',
 * yours and pings, at their real size. When it gets tight, values go out less often, down to 2 times a
 * second, and important messages go out first. When more of them wait than may go out, the values still get their turn in
 * between, at least twice a second. It slows down in steps of at most 15%, so ludport_smooth.h sees it
 * coming and movement goes on without a stop. When the server refuses a message anyway (RATE_LIMITED, DATA_RATE_LIMITED), or the device's
 * own queue fills up, it slows down for a few seconds and sends the newest values again, so nobody is left with old ones.
 *
 * When the network hangs (nothing from the server for almost two seconds, also no answer to a ping) it holds
 * everything back and goes on with the newest values and the waiting important messages as soon as it works again.
 * Otherwise they would all arrive at once, and the server would refuse part of them.
 *
 * After joining, also after a dropout, it sends every value once. Values that don't fit in one message (2,048 bytes) are
 * spread over several.
 *
 * Places in the room don't matter here: these are your own values, and shared values belong to the room.
 */
#ifndef LUDPORT_SENDER_H
#define LUDPORT_SENDER_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LUDPORT_SEND_LATER = 0,  /* when it gets tight, at most once a second: decoration */
    LUDPORT_SEND_NORMAL = 1, /* positions */
    LUDPORT_SEND_FIRST = 2   /* doesn't wait for the next turn: goes out in the frame it changes, as often as the server allows */
} ludport_send_priority;

typedef struct {
    const char *key; /* must stay valid: normally a literal */
    unsigned char *data; /* texts and raw bytes: the newest, then what was sent, half the buffer each. NULL: a number */
    int32_t now, sent;   /* the number in steps, or how many bytes */
    unsigned short data_size;
    unsigned char raw;
    unsigned char decimals, priority, shared, state;
} ludport_send_value;

#define LUDPORT_SENDER_EVENTS 512 /* bytes for important messages waiting to go out; also the longest one */

typedef struct {
    const ludport_net *net;
    ludport_send_value *values;
    int count, capacity;
    int rate, gap_now;           /* chosen, updates a second; and ms between two at the moment */
    int max_messages, max_bytes; /* a second, from the server */
    int32_t messages_left, bytes_left;     /* what may go out right now, in thousandths */
    unsigned messages_counted, bytes_counted; /* how much of the traffic is taken off already */
    int32_t spent_messages, spent_bytes;     /* since the last look at the speed */
    int32_t between_messages, between_bytes; /* of those, what wasn't values */
    int32_t other_messages, other_bytes;     /* the same a second, on average */
    int first_value;             /* where the next message begins, so a full message leaves nobody behind */
    ludport_ms last_update, last_send, last_later, slow_until, last_idle, last_heard;
    unsigned heard;              /* messages received */
    unsigned long refused;       /* messages the server refused for speed; 0 in a healthy game */
    unsigned short events_used;
    unsigned char joined, started, times, was_idle, asked, hung, moving;
    ludport_ms (*room_time)(void *clock, ludport_ms now); /* ludport_ahead_send_times; 0: not known yet */
    void *room_clock;
    ludport_ms last_time;        /* when the last message with a room time left */
    char me[28];
    unsigned char events[LUDPORT_SENDER_EVENTS];
} ludport_sender;

/* values is your array; it needs one place per value you add. */
void ludport_sender_init(ludport_sender *s, const ludport_net *net, ludport_send_value *values, int capacity);
/* Updates a second, 1 to 60. 10 to 15 suits most games together with ludport_smooth.h. Default 15. The server's limit
 * always wins: 27 a second where it allows 30 messages, 54 in games with faster updates, where it allows 60. */
void ludport_sender_rate(ludport_sender *s, int per_second);

/* Adds the sending time to every message with values ("_t", about 10 bytes), so the others see this player move evenly
 * on an uneven connection: they hand it to ludport_smooth_add_sent. Works with any server, and needs no shared clock.
 * For fast cars use ludport_ahead_send_times instead (ludport_ahead.h). */
void ludport_sender_times(ludport_sender *s);

/* Add a value once, at the start. They return its number, or -1 when the array is full
 * or the key isn't 1 to 40 characters long.
 * number: rounded to `decimals` (0 to 3); a change smaller than that isn't sent. */
int ludport_sender_number(ludport_sender *s, const char *key, int decimals, ludport_send_priority priority);
/* text: buffer keeps two copies, so it holds texts up to size / 2 bytes. */
int ludport_sender_text(ludport_sender *s, const char *key, void *buffer, size_t size, ludport_send_priority priority);
/* The same for raw bytes, such as those of ludport_pack.h. */
int ludport_sender_bytes(ludport_sender *s, const char *key, void *buffer, size_t size, ludport_send_priority priority);
/* Sends this value as shared room state instead of my own. For what the leader decides, such as the enemies in co-op. */
void ludport_sender_shared(ludport_sender *s, int value);

/* Every frame, or when you like. Only the newest value counts. */
void ludport_sender_set(ludport_sender *s, int value, float number);
void ludport_sender_set_int(ludport_sender *s, int value, int32_t number);
/* These return -1 when it's too long for its buffer or for one message; the old one stays. */
int ludport_sender_set_text(ludport_sender *s, int value, const char *text);
int ludport_sender_set_bytes(ludport_sender *s, int value, const void *bytes, size_t n);
/* Stop and start sending a value, for example shared values when I no longer lead. Starting sends it once. */
void ludport_sender_enable(ludport_sender *s, int value, int on);

/* An important message to everyone else, or to one player (id or LUDPORT_TO_HOST). Goes out in order and before the
 * values, normally in the next ludport_sender_update. When many wait, for example after the network hung, newer values can
 * pass them. Returns LUDPORT_SESSION_OK when it is accepted. Otherwise it isn't
 * sent: LUDPORT_SESSION_QUEUE_FULL (try again next frame), LUDPORT_SESSION_NOT_ONLINE (wait for the room), or
 * LUDPORT_SESSION_TOO_BIG (never try again: receiver, name and data together are over LUDPORT_SENDER_EVENTS - 5 bytes, so send
 * it with ludport_net_event, up to about 2,000 bytes; or the receiver or the name is empty or over 64 characters).
 * Accepted messages are given up only when the connection is lost and you come back as a new player. data may be NULL. */
int ludport_sender_event(ludport_sender *s, const char *name, const ludport_values *data);
int ludport_sender_event_to(ludport_sender *s, const char *to, const char *name, const ludport_values *data);
int ludport_sender_event_bytes(ludport_sender *s, const char *name, const void *bytes, size_t n);

void ludport_sender_update(ludport_sender *s, ludport_ms now);
void ludport_sender_on_message(ludport_sender *s, const ludport_message *m, ludport_ms now);

#ifdef __cplusplus
}
#endif

#endif

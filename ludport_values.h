/*
 * Ludport C client (see LICENSE): values, the contents of every message. You write them into your own buffer and read them
 * right out of the received message. Nothing is allocated and nothing is turned into text.
 *
 * WRITE key and value pairs, then send them:
 *   unsigned char room[64];
 *   ludport_values v;
 *   ludport_values_start(&v, room, sizeof(room));
 *   ludport_put_float(&v, "x", player.x, 1);      // one digit after the point
 *   ludport_put_float(&v, "y", player.y, 1);
 *   ludport_put_int(&v, "hp", player.hp);
 *   ludport_session_set_me(&v);
 *
 * READ them in the callback:
 *   float x;
 *   if (ludport_as_float(ludport_get(m->data, "x"), &x) == 0) ...
 *
 * Browser, iPhone and Android players see the same values: numbers, text, true and false, lists, objects and raw bytes.
 */
#ifndef LUDPORT_VALUES_H
#define LUDPORT_VALUES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A value inside a received message; valid as long as the message. "No value" has p NULL. Every function here takes that
 * and then answers "not found", so calls can be nested without checks. */
typedef struct {
    const unsigned char *p, *end;
} ludport_value;

/* ---------- writing ---------- */

#define LUDPORT_VALUES_DEPTH 8 /* objects and lists inside each other, the outermost included */

/* Your buffer and how far it is filled. The fields are the library's own. */
typedef struct {
    unsigned char *buf;
    size_t cap, len;
    int full;  /* something didn't fit, or an object was closed too often */
    int depth; /* how many objects and lists are open */
    struct {
        size_t at; /* where it starts */
        unsigned count;
        int object;
    } open[LUDPORT_VALUES_DEPTH];
} ludport_values;

/* Starts key and value pairs in buf. For a moving player 64 bytes are plenty; a message can have about 2,000. */
void ludport_values_start(ludport_values *v, void *buf, size_t size);
/* Starts a list instead, for an event whose data is a list. Give NULL as every key. */
void ludport_values_start_list(ludport_values *v, void *buf, size_t size);

/* Each key once. In a list the key is NULL. */
void ludport_put_int(ludport_values *v, const char *key, long value);
/* decimals: digits kept after the point, 0 to 6. One is enough for a position, two for an angle; fewer take less data. */
void ludport_put_float(ludport_values *v, const char *key, float value, int decimals);
/* A number you keep as a whole number of steps: 123 with 1 decimal is 12.3. decimals: 0 to 6. */
void ludport_put_fixed(ludport_values *v, const char *key, long steps, int decimals);
void ludport_put_text(ludport_values *v, const char *key, const char *text);
/* The first n bytes of text, which needs no NUL then. */
void ludport_put_text_n(ludport_values *v, const char *key, const char *text, size_t n);
void ludport_put_bool(ludport_values *v, const char *key, int value);
/* Deletes the key from a player's state or the shared state. */
void ludport_put_null(ludport_values *v, const char *key);
/* Raw bytes, such as a packed struct. Everyone who reads them must know the layout and the byte order. */
void ludport_put_bytes(ludport_values *v, const char *key, const void *bytes, size_t n);
/* A value from a received message, as it is. */
void ludport_put_value(ludport_values *v, const char *key, ludport_value value);
/* What follows goes into an object or a list under key, until ludport_put_end. */
void ludport_put_object(ludport_values *v, const char *key);
void ludport_put_list(ludport_values *v, const char *key);
void ludport_put_end(ludport_values *v);

/* The bytes written so far, or 0 when something didn't fit. Sending such values fails too. */
size_t ludport_values_size(const ludport_values *v);

/* ---------- reading ---------- */

/* The value of key in an object. */
ludport_value ludport_get(ludport_value object, const char *key);

/* These return 0 and set *out, or return -1 when the value isn't there or is something else. */
int ludport_as_int(ludport_value value, long *out); /* cuts off what is after the point */
int ludport_as_float(ludport_value value, float *out); /* never infinity or NaN: those, and what is too large, count as no number */
int ludport_as_double(ludport_value value, double *out); /* slow on a PSP */
int ludport_as_bool(ludport_value value, int *out);
int ludport_as_text(ludport_value value, char *out, size_t out_size); /* cut short when out is too small */
/* Points *bytes into the message, so nothing is copied. They may start at any address: memcpy a struct out of them. */
int ludport_as_bytes(ludport_value value, const void **bytes, size_t *n);
int ludport_is_null(ludport_value value);

/* Walks an object's pairs or a list's items. key may be NULL.
 *   ludport_cursor at = {0};
 *   while (ludport_next(m->data, &at, key, sizeof(key), &value)) ... */
typedef struct {
    const unsigned char *p;
    unsigned left;
} ludport_cursor;
int ludport_next(ludport_value value, ludport_cursor *at, char *key, size_t key_size, ludport_value *out);
/* How many pairs or items. 0 for anything else. */
size_t ludport_count(ludport_value value);

/* For your logs: writes the value as readable text, like {"x":10.5,"name":"Ada"}, with raw bytes as <0a1b2c>. Cut when it
 * doesn't fit. Returns out. */
const char *ludport_value_text(ludport_value value, char *out, size_t size);

/* The library's own: checks a whole value at p, so that the functions above can trust it. Returns the first byte after
 * it, or NULL when it is damaged. */
const unsigned char *ludport_value_check(const unsigned char *p, const unsigned char *end, int depth);

/* What was written so far, for reading. */
ludport_value ludport_values_read(const ludport_values *v);

#ifdef __cplusplus
}
#endif

#endif

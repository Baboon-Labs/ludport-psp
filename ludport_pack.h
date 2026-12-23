/*
 * Ludport C client (see LICENSE): packing. Many small values in a few raw bytes, that you send as one value or one event.
 *
 *   unsigned char room[32];
 *   ludport_packer p;
 *   int n;
 *   ludport_pack_start(&p, room, sizeof(room), MY_GAME_FORMAT);
 *   ludport_pack_fixed(&p, enemy.x, 0, 640, 0.5f);      // 11 bits
 *   ludport_pack_angle(&p, enemy.angle, 6);             // 64 directions
 *   ludport_pack_flag(&p, enemy.alive);
 *   n = ludport_pack_end(&p);
 *   if (n > 0) ludport_sender_set_bytes(&sender, ENEMIES, room, n);       // or ludport_net_event_bytes(net, "enemies", room, n)
 *
 *   ludport_unpacker u;
 *   if (ludport_unpack_start(&u, ludport_get(p.state, "en"), MY_GAME_FORMAT) == 0) {   // or m->data of the event
 *       x = ludport_unpack_fixed(&u, 0, 640, 0.5f);     // the same calls in the same order
 *       ...
 *       if (ludport_unpack_end(&u) == 0) use(x, ...);   // everything was there and nothing was left over
 *   }
 *
 * When to use it: a plain value already takes only 1 to 5 bytes and its key, which is fine for a few numbers. Pack when one
 * player sends many: ten enemies, twenty flags, a board. The first byte is the format version, the rest has 8 bits of your
 * values in every byte. Players in a browser or an app get the same raw bytes.
 *
 * Reading is safe with any input. Every value comes back inside the range you ask for, nothing is read past the end,
 * and after the first problem all further reads give the lowest value and ludport_unpack_end returns -1. Whether a value
 * makes sense in your game is still yours to check: a cheater can send a position that is in range and wrong.
 */
#ifndef LUDPORT_PACK_H
#define LUDPORT_PACK_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned char *out;
    size_t size, length;
    uint32_t bits;
    int bit_count, bad;
} ludport_packer;

/* format: 1 to 255. */
void ludport_pack_start(ludport_packer *p, void *out, size_t size, int format);
/* A whole number from min to max. Outside it is moved to the nearest end. Uses as few bits as the range needs. */
void ludport_pack_int(ludport_packer *p, int32_t value, int32_t min, int32_t max);
/* A number rounded to steps, for example 0.5f. */
void ludport_pack_fixed(ludport_packer *p, float value, float min, float max, float step);
/* An angle in radians, any size, in 2^bits directions (bits 1 to 16). */
void ludport_pack_angle(ludport_packer *p, float radians, int bits);
void ludport_pack_flag(ludport_packer *p, int on);
/* Several flags at once: the lowest `count` bits (1 to 32). */
void ludport_pack_flags(ludport_packer *p, uint32_t flags, int count);
/* Short UTF-8 text of at most max_bytes (up to 63), cut between characters when longer. */
void ludport_pack_text(ludport_packer *p, const char *text, int max_bytes);
/* Finishes. Returns how many bytes it became, or -1 when they didn't fit; then don't send them. */
int ludport_pack_end(ludport_packer *p);

typedef struct {
    const unsigned char *at, *end;
    uint32_t bits;
    int bit_count, bad;
} ludport_unpacker;

enum {
    LUDPORT_UNPACK_OK = 0,
    LUDPORT_UNPACK_BAD = -1,   /* missing, not raw bytes, or damaged */
    LUDPORT_UNPACK_OLDER = -2, /* made by an older format of your game */
    LUDPORT_UNPACK_NEWER = -3  /* made by a newer one: this player should update */
};

/* value: from ludport_get, or an event's m->data. Read it before the callback returns. */
int ludport_unpack_start(ludport_unpacker *u, ludport_value value, int format);
int32_t ludport_unpack_int(ludport_unpacker *u, int32_t min, int32_t max);
float ludport_unpack_fixed(ludport_unpacker *u, float min, float max, float step);
float ludport_unpack_angle(ludport_unpacker *u, int bits); /* from -pi to pi */
int ludport_unpack_flag(ludport_unpacker *u);
uint32_t ludport_unpack_flags(ludport_unpacker *u, int count);
/* out always ends up valid UTF-8 with a NUL. Give out max_bytes + 1 bytes. */
void ludport_unpack_text(ludport_unpacker *u, char *out, size_t size, int max_bytes);
int ludport_unpack_end(ludport_unpacker *u);

#ifdef __cplusplus
}
#endif

#endif

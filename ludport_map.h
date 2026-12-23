/*
 * Ludport C client (see LICENSE): the room's map, for worlds that players build: blocks, tiles, terrain. For games with the
 * `map` setting on "anyone" or "host". A map has cells of one byte, 64 high, and is as wide as players build. Your game has the
 * part around the player, in areas of 16 x 16 cells, and Ludport keeps the rest, also between sessions in a kept world.
 *
 *   static ludport_map map;
 *   static ludport_map_area areas[49];                    // 49 x 16 KB: two areas to see each way, see below
 *   ludport_map_init(&map, ludport_net_session(), areas, 49);
 *   in on_message:
 *       ludport_map_on_message(&map, m);
 *   once per frame:
 *       ludport_map_watch(&map, player.x, player.z, 2);   // whole cells; where the player is
 *       ludport_map_update(&map, now);
 *       for (i = 0; i < 49; i++) {
 *           if (areas[i].dirty) { areas[i].dirty = 0; build_mesh(i, &areas[i]); }   // new, changed or gone
 *           if (areas[i].loaded) draw_mesh(i);
 *       }
 *   when the player places or removes a block:
 *       ludport_map_set(&map, x, y, z, STONE);            // everyone who is near sees it
 *
 * 0 means "nobody changed this". Make the ground from a fixed seed on every device, and put only what players change in the
 * map, with a number of your own for "dug away". Areas nobody touched then cost nothing.
 *
 * How many areas: (2 x distance + 3) squared, because one more each way is kept, so walking to and fro over a border loads
 * nothing again. 25 areas (400 KB) for a distance of 1, 49 (784 KB) for 2, 81 (1.3 MB) for 3. With fewer you see less far.
 *
 * Two players who change one cell at once: the change that reaches the server last counts, for both. When the map is
 * full, or only the host may build, the change is taken back and an "error" comes with the code MAP_FULL or MAP_NOT_ALLOWED.
 */
#ifndef LUDPORT_MAP_H
#define LUDPORT_MAP_H

#include "ludport_helpers.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_MAP_WIDTH 16
#define LUDPORT_MAP_HEIGHT 64
#define LUDPORT_MAP_CELLS (LUDPORT_MAP_WIDTH * LUDPORT_MAP_WIDTH * LUDPORT_MAP_HEIGHT)
/* Your changes that may wait to be sent. They go out ten times a second, up to 680 in one message. */
#ifndef LUDPORT_MAP_CHANGES
#define LUDPORT_MAP_CHANGES 256
#endif
#define LUDPORT_MAP_PACKED (LUDPORT_MAP_CELLS + 64)

typedef struct {
    int x, z;              /* the area's lowest corner, in cells: multiples of 16 */
    unsigned char loaded;  /* 0: this place holds nothing to draw */
    unsigned char dirty;   /* something changed since you set this to 0 */
    unsigned char current; /* the library's own: came on this connection */
    unsigned char cells[LUDPORT_MAP_CELLS]; /* read with ludport_map_at, change with ludport_map_set */
} ludport_map_area;

typedef struct {
    int on;        /* this room has a map; 0 also on a server that doesn't know maps */
    int host_only; /* only the room's host may change it */
    int distance;  /* how far you see now, in areas */
    /* The library's own. */
    const ludport_net *net;
    ludport_map_area *areas;
    int side, most, wants, knows;
    struct { int x, z, distance; } wanted, known;
    struct { short x, z; unsigned short cell; unsigned char value; } changes[LUDPORT_MAP_CHANGES];
    int waiting;
    ludport_ms sent_at;
    char room[33];
    size_t packed;
    int part;
    unsigned char buf[LUDPORT_MAP_PACKED];
} ludport_map;

void ludport_map_init(ludport_map *map, const ludport_net *net, ludport_map_area *areas, int count);
/* Returns 1 when an area came, changed or went: see `dirty`. */
int ludport_map_on_message(ludport_map *map, const ludport_message *m);
/* Once per frame: sends your changes, and where you are when that changed. */
void ludport_map_update(ludport_map *map, ludport_ms now);
/* Where the player is, in whole cells, and how many areas to see each way. Every frame is fine. */
void ludport_map_watch(ludport_map *map, int x, int z, int distance);
/* The cell's value, 0 to 255; also 0 in an area you don't have, see ludport_map_find. */
int ludport_map_get(const ludport_map *map, int x, int y, int z);
/* The area with this cell, or NULL when you don't have it (yet). */
ludport_map_area *ludport_map_find(const ludport_map *map, int x, int z);
/* Changes a cell, for you at once and for everyone else. Returns 0, or -1 when it didn't: you don't have the area, y or value is
 * out of range, or LUDPORT_MAP_CHANGES changes are waiting (try again next frame). */
int ludport_map_set(ludport_map *map, int x, int y, int z, int value);

/* A cell of one area, for building its mesh: a and b from 0 to 15, for x and z. */
static inline unsigned char ludport_map_at(const ludport_map_area *area, int a, int y, int b) {
    return area->cells[y * 256 + b * 16 + a];
}

#ifdef __cplusplus
}
#endif

#endif

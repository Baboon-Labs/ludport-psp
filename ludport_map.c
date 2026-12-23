#include "ludport_map.h"

#include <string.h>

#include "ludport_transport.h"

#define SEND_EVERY_MS 100
#define CHANGE_BYTES 3
#define HEAD_BYTES 5 /* kind, area x, area z */

/* ---------- unpacking an area (zlib) ---------- */

typedef struct {
    const unsigned char *in, *end;
    unsigned char *out;
    size_t done;
    unsigned held;
    int count, failed;
} unpacker;

typedef struct {
    unsigned short count[16], symbol[288];
} codes;

static unsigned bits(unpacker *u, int n) {
    unsigned value;
    while (u->count < n) {
        if (u->in >= u->end) {
            u->failed = 1;
            return 0;
        }
        u->held |= (unsigned)*u->in++ << u->count;
        u->count += 8;
    }
    value = u->held & ((1u << n) - 1);
    u->held >>= n;
    u->count -= n;
    return value;
}

static void make_codes(codes *c, const unsigned char *lengths, int n) {
    unsigned short next[17];
    int i;
    memset(c->count, 0, sizeof(c->count));
    for (i = 0; i < n; i++) c->count[lengths[i]]++;
    c->count[0] = 0;
    next[1] = 0;
    for (i = 1; i < 16; i++) next[i + 1] = (unsigned short)(next[i] + c->count[i]);
    for (i = 0; i < n; i++)
        if (lengths[i]) c->symbol[next[lengths[i]]++] = (unsigned short)i;
}

static int read_code(unpacker *u, const codes *c) {
    int code = 0, first = 0, index = 0, length;
    for (length = 1; length < 16; length++) {
        int n = c->count[length];
        code |= (int)bits(u, 1);
        if (code - n < first) return c->symbol[index + code - first];
        index += n;
        first = (first + n) << 1;
        code <<= 1;
    }
    u->failed = 1;
    return 0;
}

static void read_block(unpacker *u, const codes *literals, const codes *distances) {
    static const unsigned short length_from[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                   31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    while (!u->failed) {
        int symbol = read_code(u, literals), d;
        size_t length, back;
        if (u->failed || symbol == 256) return;
        if (symbol < 256) {
            if (u->done >= LUDPORT_MAP_CELLS) break;
            u->out[u->done++] = (unsigned char)symbol;
            continue;
        }
        symbol -= 257;
        if (symbol > 28) break;
        length = length_from[symbol] + bits(u, symbol < 8 || symbol == 28 ? 0 : (symbol >> 2) - 1);
        d = read_code(u, distances);
        if (d > 29) break;
        back = d < 4 ? (size_t)d + 1 : ((size_t)(2 + (d & 1)) << ((d >> 1) - 1)) + 1 + bits(u, (d >> 1) - 1);
        if (u->failed || back > u->done || length > LUDPORT_MAP_CELLS - u->done) break;
        for (; length > 0; length--, u->done++) u->out[u->done] = u->out[u->done - back];
    }
    u->failed = 1;
}

/* The codes a block brings along. */
static void read_codes(unpacker *u, codes *literals, codes *distances) {
    static const unsigned char order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    unsigned char lengths[320];
    int first = (int)bits(u, 5) + 257, all = first + (int)bits(u, 5) + 1, n = (int)bits(u, 4) + 4, i;
    if (first > 286 || all - first > 30) u->failed = 1;
    memset(lengths, 0, 19);
    for (i = 0; i < n; i++) lengths[order[i]] = (unsigned char)bits(u, 3);
    make_codes(literals, lengths, 19);
    for (i = 0; i < all && !u->failed;) {
        int symbol = read_code(u, literals), times;
        unsigned char again = 0;
        if (symbol < 16) {
            lengths[i++] = (unsigned char)symbol;
            continue;
        }
        if (symbol == 16) {
            if (i == 0) u->failed = 1;
            else again = lengths[i - 1];
        }
        times = symbol == 16 ? 3 + (int)bits(u, 2) : symbol == 17 ? 3 + (int)bits(u, 3) : 11 + (int)bits(u, 7);
        if (i + times > all) u->failed = 1;
        while (times-- > 0 && !u->failed) lengths[i++] = again;
    }
    if (u->failed) return;
    make_codes(literals, lengths, first);
    make_codes(distances, lengths + first, all - first);
}

static int unpack(unsigned char *out, const unsigned char *in, size_t size) {
    codes literals, distances;
    unpacker u;
    int last = 0;
    if (size < 2) return -1;
    memset(&u, 0, sizeof(u));
    u.in = in + 2; /* zlib's own two bytes; the checksum at the end isn't read, the connection has one */
    u.end = in + size;
    u.out = out;
    while (!last && !u.failed) {
        unsigned kind;
        last = (int)bits(&u, 1);
        kind = bits(&u, 2);
        if (kind == 0) {
            size_t n;
            u.held = 0;
            u.count = 0;
            if (u.end - u.in < 4) return -1;
            n = (size_t)(u.in[0] | u.in[1] << 8);
            u.in += 4;
            if (n > (size_t)(u.end - u.in) || n > LUDPORT_MAP_CELLS - u.done) return -1;
            memcpy(out + u.done, u.in, n);
            u.in += n;
            u.done += n;
            continue;
        }
        if (kind == 1) {
            unsigned char lengths[288];
            memset(lengths, 8, 144);
            memset(lengths + 144, 9, 112);
            memset(lengths + 256, 7, 24);
            memset(lengths + 280, 8, 8);
            make_codes(&literals, lengths, 288);
            memset(lengths, 5, 30);
            make_codes(&distances, lengths, 30);
        } else if (kind == 2) {
            read_codes(&u, &literals, &distances);
        } else {
            return -1;
        }
        if (!u.failed) read_block(&u, &literals, &distances);
    }
    return !u.failed && u.done == LUDPORT_MAP_CELLS ? 0 : -1;
}

/* ---------- areas ---------- */

/* Which area a cell is in: rounds down, also below 0. */
static int area_of(int cell) { return cell >= 0 ? cell / 16 : -((15 - cell) / 16); }
static int cell_of(int x, int y, int z) { return y * 256 + (z & 15) * 16 + (x & 15); }

/* Every area in view has a place of its own, because the view is never wider than `side`. */
static ludport_map_area *place(const ludport_map *map, int ax, int az) {
    int a = ax % map->side, b = az % map->side;
    if (a < 0) a += map->side;
    if (b < 0) b += map->side;
    return &map->areas[b * map->side + a];
}

static int in_view(const ludport_map *map, int ax, int az) {
    int reach = map->known.distance + 1, dx = ax - map->known.x, dz = az - map->known.z;
    return map->knows && dx <= reach && dx >= -reach && dz <= reach && dz >= -reach;
}

static void forget(ludport_map_area *area) {
    area->loaded = 0;
    area->current = 0;
    area->dirty = 1;
}

void ludport_map_init(ludport_map *map, const ludport_net *net, ludport_map_area *areas, int count) {
    int i;
    memset(map, 0, sizeof(*map));
    map->net = net;
    map->areas = areas;
    while ((map->side + 1) * (map->side + 1) <= count) map->side++;
    map->most = map->side < 3 ? -1 : (map->side - 3) / 2;
    for (i = 0; i < count; i++) {
        areas[i].loaded = areas[i].dirty = areas[i].current = 0;
        areas[i].x = areas[i].z = 0;
    }
}

ludport_map_area *ludport_map_find(const ludport_map *map, int x, int z) {
    ludport_map_area *area;
    if (map->side == 0) return NULL;
    area = place(map, area_of(x), area_of(z));
    return area->loaded && area->x == area_of(x) * 16 && area->z == area_of(z) * 16 ? area : NULL;
}

int ludport_map_get(const ludport_map *map, int x, int y, int z) {
    const ludport_map_area *area = y >= 0 && y < LUDPORT_MAP_HEIGHT ? ludport_map_find(map, x, z) : NULL;
    return area ? area->cells[cell_of(x, y, z)] : 0;
}

void ludport_map_watch(ludport_map *map, int x, int z, int distance) {
    map->wanted.x = area_of(x);
    map->wanted.z = area_of(z);
    map->wanted.distance = distance < 0 ? 0 : distance;
    map->wants = 1;
}

/* This change among those that wait, or -1. */
static int find_change(const ludport_map *map, int ax, int az, int cell) {
    int i;
    for (i = 0; i < map->waiting; i++)
        if (map->changes[i].cell == cell && map->changes[i].x == ax && map->changes[i].z == az) return i;
    return -1;
}

int ludport_map_set(ludport_map *map, int x, int y, int z, int value) {
    ludport_map_area *area = ludport_map_find(map, x, z);
    int cell, i;
    if (!area || !map->on || y < 0 || y >= LUDPORT_MAP_HEIGHT || value < 0 || value > 255) return -1;
    cell = cell_of(x, y, z);
    if (area->cells[cell] == value) return 0;
    i = find_change(map, area_of(x), area_of(z), cell);
    if (i < 0) {
        if (map->waiting == LUDPORT_MAP_CHANGES) return -1;
        i = map->waiting++;
        map->changes[i].x = (short)area_of(x);
        map->changes[i].z = (short)area_of(z);
        map->changes[i].cell = (unsigned short)cell;
    }
    map->changes[i].value = (unsigned char)value;
    area->cells[cell] = (unsigned char)value;
    area->dirty = 1;
    return 0;
}

/* ---------- sending ---------- */

static void put_area(unsigned char *p, int x, int z) {
    p[0] = (unsigned char)((unsigned)x >> 8);
    p[1] = (unsigned char)x;
    p[2] = (unsigned char)((unsigned)z >> 8);
    p[3] = (unsigned char)z;
}

/* All waiting changes of one area that fit. Areas still on their way after a dropout wait. Returns 1 when something was sent,
 * -1 when it couldn't be, 0 when there is nothing. */
static int send_changes(ludport_map *map) {
    unsigned char frame[LUDPORT_MAX_FRAME];
    size_t n = HEAD_BYTES;
    int i, kept = 0, first = -1;
    for (i = 0; i < map->waiting && first < 0; i++) {
        const ludport_map_area *area = place(map, map->changes[i].x, map->changes[i].z);
        if (area->current && area->x == map->changes[i].x * 16 && area->z == map->changes[i].z * 16) first = i;
    }
    if (first < 0) return 0;
    frame[0] = LUDPORT_FRAME_CELLS;
    put_area(frame + 1, map->changes[first].x, map->changes[first].z);
    for (i = first; i < map->waiting && n + CHANGE_BYTES <= sizeof(frame); i++) {
        if (map->changes[i].x != map->changes[first].x || map->changes[i].z != map->changes[first].z) continue;
        frame[n++] = (unsigned char)(map->changes[i].cell >> 8);
        frame[n++] = (unsigned char)map->changes[i].cell;
        frame[n++] = map->changes[i].value;
    }
    if (map->net->send_map(map->net->user, frame, n) != LUDPORT_SESSION_OK) return -1;
    n = (n - HEAD_BYTES) / CHANGE_BYTES;
    {
        const int x = map->changes[first].x, z = map->changes[first].z;
        for (i = 0; i < map->waiting; i++) {
            if (n > 0 && map->changes[i].x == x && map->changes[i].z == z) n--;
            else map->changes[kept++] = map->changes[i];
        }
    }
    map->waiting = kept;
    return 1;
}

void ludport_map_update(ludport_map *map, ludport_ms now) {
    int distance = map->wanted.distance < map->most ? map->wanted.distance : map->most, sent, i;
    unsigned char frame[HEAD_BYTES + 1];
    if (!map->on || !map->net->send_map || map->net->state(map->net->user) != LUDPORT_SESSION_ONLINE) return;
    if (map->sent_at && ludport_ms_until(map->sent_at, now) < SEND_EVERY_MS) return;
    /* Changes first: the server may let go of their area with a new view. */
    sent = send_changes(map);
    if (sent) {
        map->sent_at = now ? now : 1;
        return;
    }
    if (!map->wants || distance < 0 ||
        (map->knows && map->known.x == map->wanted.x && map->known.z == map->wanted.z && map->known.distance == distance))
        return;
    frame[0] = LUDPORT_FRAME_WATCH;
    put_area(frame + 1, map->wanted.x, map->wanted.z);
    frame[HEAD_BYTES] = (unsigned char)distance;
    if (map->net->send_map(map->net->user, frame, sizeof(frame)) != LUDPORT_SESSION_OK) return;
    map->sent_at = now ? now : 1;
    map->known.x = map->wanted.x;
    map->known.z = map->wanted.z;
    map->known.distance = map->distance = distance;
    map->knows = 1;
    for (i = 0; i < map->side * map->side; i++)
        if (map->areas[i].loaded && !in_view(map, area_of(map->areas[i].x), area_of(map->areas[i].z))) forget(&map->areas[i]);
    for (i = 0; i < map->waiting;) {
        if (in_view(map, map->changes[i].x, map->changes[i].z)) i++;
        else map->changes[i] = map->changes[--map->waiting];
    }
}

/* ---------- receiving ---------- */

static int read_i16(const unsigned char *p) {
    int n = p[0] << 8 | p[1];
    return n >= 0x8000 ? n - 0x10000 : n;
}

static int welcome(ludport_map *map, const ludport_message *m) {
    ludport_value v = ludport_get(m->data, "map");
    char room[sizeof(map->room)] = "", write[8] = "";
    int i, same, went = 0;
    long distance = 0;
    ludport_as_text(ludport_get(m->data, "room"), room, sizeof(room));
    same = strcmp(room, map->room) == 0;
    memcpy(map->room, room, sizeof(room));
    map->on = v.p != NULL && ludport_as_int(ludport_get(v, "distance"), &distance) == 0;
    ludport_as_text(ludport_get(v, "write"), write, sizeof(write));
    map->host_only = strcmp(write, "host") == 0;
    map->knows = 0; /* the server has forgotten the view */
    map->packed = 0;
    map->part = 0;
    if ((map->side - 3) / 2 > distance) map->most = (int)distance;
    else map->most = map->side < 3 ? -1 : (map->side - 3) / 2;
    if (same && map->on) {
        for (i = 0; i < map->side * map->side; i++) map->areas[i].current = 0;
        return 0; /* what you see stays until the areas come again */
    }
    map->waiting = 0;
    for (i = 0; i < map->side * map->side; i++) {
        if (!map->areas[i].loaded) continue;
        forget(&map->areas[i]);
        went = 1;
    }
    return went;
}

static int area_message(ludport_map *map, const unsigned char *p, size_t n) {
    int ax, az, i;
    ludport_map_area *area;
    if (n < 7) return 0;
    ax = read_i16(p + 1);
    az = read_i16(p + 3);
    if (p[5] == 0) {
        map->packed = 0;
        map->part = 0;
    }
    if (p[5] != map->part || n - 7 > sizeof(map->buf) - map->packed) {
        map->part = -1; /* the next first part starts anew */
        return 0;
    }
    memcpy(map->buf + map->packed, p + 7, n - 7);
    map->packed += n - 7;
    if (++map->part < p[6]) return 0;
    map->part = -1;
    /* One that you walked away from while it was on its way: the server doesn't send its changes any more. */
    if (!in_view(map, ax, az)) return 0;
    area = place(map, ax, az);
    area->x = ax * 16;
    area->z = az * 16;
    area->dirty = 1;
    if (map->packed == 0) memset(area->cells, 0, sizeof(area->cells));
    else if (unpack(area->cells, map->buf, map->packed) != 0) {
        forget(area);
        return 1;
    }
    area->loaded = area->current = 1;
    for (i = 0; i < map->waiting; i++)
        if (map->changes[i].x == ax && map->changes[i].z == az) area->cells[map->changes[i].cell] = map->changes[i].value;
    return 1;
}

static int cells_message(ludport_map *map, const unsigned char *p, size_t n) {
    int ax, az, changed = 0;
    size_t i;
    ludport_map_area *area;
    if (n < 6) return 0;
    ax = read_i16(p + 2);
    az = read_i16(p + 4);
    area = place(map, ax, az);
    if (!area->current || area->x != ax * 16 || area->z != az * 16) return 0;
    for (i = 6; i + CHANGE_BYTES <= n; i += CHANGE_BYTES) {
        int cell = p[i] << 8 | p[i + 1];
        /* A newer change of your own is still on its way there and will count. */
        if (cell >= LUDPORT_MAP_CELLS || area->cells[cell] == p[i + 2] || find_change(map, ax, az, cell) >= 0) continue;
        area->cells[cell] = p[i + 2];
        area->dirty = 1;
        changed = 1;
    }
    return changed;
}

int ludport_map_on_message(ludport_map *map, const ludport_message *m) {
    if (strcmp(m->type, "welcome") == 0) return welcome(map, m);
    if (!map->on || map->side == 0) return 0;
    if (m->form == LUDPORT_FRAME_AREA) return area_message(map, m->frame, m->size);
    if (m->form == LUDPORT_FRAME_CHANGED) return cells_message(map, m->frame, m->size);
    return 0;
}

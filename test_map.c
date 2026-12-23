/* The room's map (ludport_map.h) against made-up server messages: unpacking, moving on, changes that cross, damaged data. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_map.h"
#include "ludport_transport.h"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            if (++failures > 20) exit(1);                                     \
        }                                                                     \
    } while (0)

/* pattern() below, packed by zlib as the server does, and with the codes every reader knows. */
static const unsigned char dynamic_codes[] = {
    120, 156, 237, 148, 65, 14, 132, 32, 16, 4, 153, 240, 255, 63, 239, 65, 93, 152, 57, 152, 184, 198, 222, 150,
    84, 29, 76, 68, 105, 138, 150, 216, 35, 34, 250, 116, 233, 121, 32, 46, 14, 244, 183, 229, 185, 249, 232, 243,
    220, 124, 164, 121, 110, 62, 250, 60, 55, 31, 109, 158, 155, 143, 60, 207, 205, 71, 159, 231, 230, 35, 205,
    115, 243, 209, 231, 185, 249, 104, 243, 220, 124, 228, 121, 110, 62, 250, 60, 55, 31, 105, 158, 155, 143, 62,
    207, 205, 71, 155, 231, 230, 35, 207, 115, 243, 209, 231, 185, 249, 72, 243, 220, 124, 244, 121, 110, 62, 218,
    188, 246, 59, 105, 254, 17, 248, 125, 182, 15, 108, 183, 99, 201, 49, 115, 187, 236, 47, 39, 159, 89, 112,
    206, 222, 243, 210, 22, 202, 244, 40, 211, 163, 76, 143, 188, 250, 225, 247, 16, 145, 250, 45, 125, 167, 190,
    90, 245, 73, 125, 77, 123, 202, 111, 143, 251, 212, 127, 221, 95, 156, 247, 255, 63, 242, 250, 253, 66, 95,
    237, 188, 175, 86, 246, 87, 207, 123, 238, 203, 151, 124, 62, 227, 70, 95, 173, 156, 247, 210, 215, 75, 41,
    254, 113, 163, 175, 37, 41, 251, 43, 231, 253, 233, 255, 159, 63, 171, 127, 127, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 88, 152, 15, 88, 139, 29,235};
static const unsigned char fixed_codes[] = {
    120, 1, 99, 102, 100, 100, 100, 100, 70, 34, 152, 81, 5, 24, 73, 20, 96, 30, 106, 230, 13, 119, 255, 17, 214,
    62, 220, 253, 135, 95, 96, 164, 165, 119, 252, 209, 63, 226, 210, 3, 243, 104, 249, 55, 90, 254, 141, 150,
    127, 163, 229, 223, 104, 249, 55, 90, 254, 141, 150, 127, 163, 229, 223, 104, 249, 55, 90, 254, 141, 150, 127,
    163, 229, 223, 104, 249, 55, 90, 254, 141, 128, 244, 192, 64, 62, 64, 209, 15, 51, 16, 46, 7, 21, 128, 112,
    17, 86, 34, 116, 66, 8, 168, 98, 20, 247, 32, 59, 16, 217, 108, 168, 121, 40, 94, 64, 211, 206, 136, 166, 157,
    17, 77, 59, 35, 170, 237, 48, 247, 209, 8, 48, 162, 132, 47, 90, 120, 163, 132, 23, 3, 186, 123, 80, 194, 11,
    201, 79, 12, 104, 1, 136, 22, 220, 140, 104, 193, 205, 204, 128, 22, 128, 216, 194, 127, 224, 0, 170, 253,
    204, 36, 132, 23, 3, 254, 240, 98, 64, 243, 31, 122, 122, 103, 68, 75, 175, 131, 21, 48, 227, 73, 79, 164,
    133, 23, 3, 90, 122, 71, 11, 175, 33, 10, 208, 220, 207, 72, 65, 120, 13, 75, 128, 230, 63, 180, 244, 78, 235,
    242, 111, 200, 133, 207, 40, 24, 5, 163, 96, 20, 140, 130, 81, 48, 10, 70, 193, 40, 24, 5, 163, 96, 20, 140,
    130, 81, 48, 10, 70, 193, 40, 24, 5, 163, 96, 20, 140, 130, 81, 48, 10, 70, 193, 40, 24, 5, 163, 96, 20, 140,
    130, 81, 48, 10, 70, 193, 40, 24, 5, 163, 96, 20, 12, 29, 0, 0, 88, 139, 29,235};

static int pattern(int cell) {
    int y = cell >> 8, b = (cell >> 4) & 15, a = cell & 15;
    return y < 20 + ((a * b) >> 5) ? 1 + ((a * 7 + b * 3 + y) % 5 == 0 ? 2 : 0) : 0;
}

/* ---------- a connection that remembers what was sent ---------- */

static unsigned char sent[64][LUDPORT_MAX_FRAME];
static size_t sent_size[64];
static int sent_count, state = LUDPORT_SESSION_ONLINE, answer = LUDPORT_SESSION_OK;
static int fake_send(void *user, const void *frame, size_t n) {
    (void)user;
    if (answer != LUDPORT_SESSION_OK) return answer;
    CHECK(n <= LUDPORT_MAX_FRAME && sent_count < 64);
    memcpy(sent[sent_count], frame, n);
    sent_size[sent_count++] = n;
    return LUDPORT_SESSION_OK;
}
static int fake_state(void *user) { (void)user; return state; }
static const ludport_net net = {.state = fake_state, .send_map = fake_send};

static ludport_map map;
static ludport_map_area areas[49];
static ludport_players players;
static ludport_ms now = 1000;

static int receives(const unsigned char *frame, size_t n) {
    /* Exactly as large as the message, so a checker sees every read past its end. */
    unsigned char *copy = (unsigned char *)malloc(n ? n : 1);
    ludport_message m;
    int changed = 0;
    memcpy(copy, frame, n);
    if (ludport_message_read(&m, &players, copy, n)) changed = ludport_map_on_message(&map, &m);
    free(copy);
    return changed;
}

static void welcome(const char *room, const char *write, int distance) {
    unsigned char frame[200];
    ludport_values v;
    frame[0] = 0x07;
    ludport_values_start(&v, frame + 1, sizeof(frame) - 1);
    ludport_put_text(&v, "room", room);
    if (write) {
        ludport_put_object(&v, "map");
        ludport_put_text(&v, "write", write);
        ludport_put_int(&v, "distance", distance);
        ludport_put_end(&v);
    }
    receives(frame, ludport_values_size(&v) + 1);
}

static int area(int x, int z, int part, int parts, const unsigned char *data, size_t n) {
    static unsigned char frame[20000];
    unsigned char head[7] = {0x08, 0, 0, 0, 0, 0, 0};
    head[1] = (unsigned char)((unsigned)x >> 8);
    head[2] = (unsigned char)x;
    head[3] = (unsigned char)((unsigned)z >> 8);
    head[4] = (unsigned char)z;
    head[5] = (unsigned char)part;
    head[6] = (unsigned char)parts;
    memcpy(frame, head, 7);
    if (n) memcpy(frame + 7, data, n);
    return receives(frame, 7 + n);
}

static int changed(int player, int x, int z, int cell, int value) {
    unsigned char f[9] = {0x09, 0, 0, 0, 0, 0, 0, 0, 0};
    f[1] = (unsigned char)player;
    f[2] = (unsigned char)((unsigned)x >> 8);
    f[3] = (unsigned char)x;
    f[4] = (unsigned char)((unsigned)z >> 8);
    f[5] = (unsigned char)z;
    f[6] = (unsigned char)(cell >> 8);
    f[7] = (unsigned char)cell;
    f[8] = (unsigned char)value;
    return receives(f, sizeof(f));
}

static void frames(int n) {
    while (n-- > 0) {
        now += 16;
        ludport_map_update(&map, now);
    }
}
static void clean(void) {
    int i;
    for (i = 0; i < 49; i++) areas[i].dirty = 0;
}
static int is_pattern(const ludport_map_area *a) {
    int i;
    for (i = 0; i < LUDPORT_MAP_CELLS; i++)
        if (a->cells[i] != pattern(i)) return 0;
    return 1;
}

static void begin(int count) {
    static const unsigned char numbers[] = {0x01, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2};
    ludport_map_init(&map, &net, areas, count);
    receives(numbers, sizeof(numbers));
    sent_count = 0;
}

/* ---------- tests ---------- */

static void test_unpacking(void) {
    static unsigned char stored[LUDPORT_MAP_CELLS + 20];
    size_t n = 0;
    int i, block;
    begin(49);
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, -1, 40, 2);
    frames(1);
    CHECK(sent_count == 1 && sent_size[0] == 6 && memcmp(sent[0], "\x15\xff\xff\x00\x02\x02", 6) == 0);
    /* In three parts, as on a plaintext connection. */
    CHECK(area(-1, 2, 0, 3, dynamic_codes, 100) == 0 && !ludport_map_find(&map, -1, 40));
    CHECK(area(-1, 2, 1, 3, dynamic_codes + 100, 50) == 0);
    CHECK(area(-1, 2, 2, 3, dynamic_codes + 150, sizeof(dynamic_codes) - 150) == 1);
    CHECK(ludport_map_find(&map, -1, 40) && ludport_map_find(&map, -1, 40)->x == -16 && ludport_map_find(&map, -1, 40)->z == 32);
    CHECK(is_pattern(ludport_map_find(&map, -16, 47)));
    CHECK(ludport_map_get(&map, -1, 3, 40) == pattern(3 * 256 + 8 * 16 + 15));
    CHECK(area(-2, 2, 0, 1, fixed_codes, sizeof(fixed_codes)) == 1 && is_pattern(ludport_map_find(&map, -17, 32)));
    /* Bytes that don't get smaller come as they are. */
    stored[n++] = 0x78;
    stored[n++] = 0x9c;
    for (block = 0; block < 2; block++) {
        int size = block == 0 ? 16383 : 1;
        stored[n++] = (unsigned char)block;
        stored[n++] = (unsigned char)size;
        stored[n++] = (unsigned char)(size >> 8);
        stored[n++] = (unsigned char)~size;
        stored[n++] = (unsigned char)(~size >> 8);
        for (i = 0; i < size; i++) stored[n++] = (unsigned char)pattern(block * 16383 + i);
    }
    CHECK(area(-3, 2, 0, 1, stored, n) == 1 && is_pattern(ludport_map_find(&map, -40, 32)));
    CHECK(area(0, 2, 0, 1, NULL, 0) == 1 && ludport_map_find(&map, 0, 32) && ludport_map_get(&map, 0, 0, 32) == 0);
    CHECK(area(3, 2, 0, 1, NULL, 0) == 0); /* four areas away: not asked for */
    CHECK(ludport_map_get(&map, 0, -1, 32) == 0 && ludport_map_get(&map, 0, 64, 32) == 0);
}

static void test_damaged(void) {
    static unsigned char large[1500];
    unsigned char bad[sizeof(dynamic_codes)];
    unsigned seed = 7;
    int round, i;
    begin(49);
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, 0, 0, 2);
    frames(1);
    for (round = 0; round < 20000; round++) {
        size_t n = sizeof(bad);
        memcpy(bad, round & 1 ? dynamic_codes : fixed_codes, n < sizeof(fixed_codes) ? n : sizeof(fixed_codes));
        for (i = 0; i < 1 + round % 4; i++) {
            seed = seed * 1664525u + 1013904223u;
            bad[(seed >> 8) % n] = (unsigned char)(seed >> 24);
        }
        if (round % 3 == 0) n = (seed >> 9) % n;
        area(0, 0, 0, 1, bad, n);
    }
    /* A part that is missing, one too many, and more than an area can be. */
    CHECK(area(1, 0, 1, 2, dynamic_codes, 10) == 0);
    CHECK(area(1, 0, 0, 3, dynamic_codes, 10) == 0 && area(1, 0, 2, 3, dynamic_codes, 10) == 0);
    memcpy(large, dynamic_codes, sizeof(dynamic_codes));
    for (i = 0; i < 12; i++) CHECK(area(1, 0, i, 12, large, sizeof(large)) == 0);
    CHECK(ludport_map_find(&map, 16, 0) == NULL);
    CHECK(area(1, 0, 0, 1, dynamic_codes, sizeof(dynamic_codes)) == 1 && is_pattern(ludport_map_find(&map, 16, 0)));
}

static void test_changes(void) {
    begin(49);
    welcome("A", "anyone", 6);
    CHECK(ludport_map_set(&map, 0, 0, 0, 1) == -1); /* nothing here yet */
    ludport_map_watch(&map, 0, 0, 2);
    frames(1);
    area(0, 0, 0, 1, NULL, 0);
    area(-1, 0, 0, 1, NULL, 0);
    clean();
    sent_count = 0;
    frames(20);
    CHECK(sent_count == 0);
    CHECK(ludport_map_set(&map, 1, 2, 3, 9) == 0 && ludport_map_set(&map, 1, 2, 3, 10) == 0);
    CHECK(ludport_map_set(&map, 2, 63, 3, 11) == 0 && ludport_map_set(&map, -1, 0, 0, 12) == 0);
    CHECK(ludport_map_set(&map, 1, 64, 3, 9) == -1 && ludport_map_set(&map, 1, -1, 3, 9) == -1 && ludport_map_set(&map, 1, 1, 1, 256) == -1);
    CHECK(ludport_map_get(&map, 1, 2, 3) == 10 && ludport_map_find(&map, 1, 3)->dirty);
    /* Somebody else's older change to a cell of ours doesn't flicker; one to another cell shows. */
    CHECK(changed(2, 0, 0, 2 * 256 + 3 * 16 + 1, 5) == 0 && ludport_map_get(&map, 1, 2, 3) == 10);
    CHECK(changed(2, 0, 0, 2 * 256 + 3 * 16 + 2, 5) == 1 && ludport_map_get(&map, 2, 2, 3) == 5);
    CHECK(changed(0, 0, 0, 64 * 256, 5) == 0);
    answer = LUDPORT_SESSION_QUEUE_FULL;
    frames(10);
    answer = LUDPORT_SESSION_OK;
    CHECK(sent_count == 0);
    frames(20);
    /* One message for each area. */
    CHECK(sent_count == 2 && sent_size[0] == 11 && memcmp(sent[0], "\x16\x00\x00\x00\x00\x02\x31\x0a\x3f\x32\x0b", 11) == 0);
    CHECK(sent_size[1] == 8 && memcmp(sent[1], "\x16\xff\xff\x00\x00\x00\x0f\x0c", 8) == 0);
    /* Refused: the server says what is really there. */
    CHECK(changed(0, 0, 0, 2 * 256 + 3 * 16 + 1, 0) == 1 && ludport_map_get(&map, 1, 2, 3) == 0);
}

static void test_many_changes(void) {
    int i, taken = 0, cells = 0;
    begin(49);
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, 0, 0, 2);
    frames(1);
    area(0, 0, 0, 1, NULL, 0);
    sent_count = 0;
    for (i = 0; i < 1000; i++) taken += ludport_map_set(&map, i & 15, i >> 8, (i >> 4) & 15, 7) == 0;
    CHECK(taken == LUDPORT_MAP_CHANGES);
    frames(20);
    for (i = 0; i < sent_count; i++) cells += (int)(sent_size[i] - 5) / 3;
    CHECK(cells == LUDPORT_MAP_CHANGES);
    CHECK(ludport_map_set(&map, 0, 50, 0, 7) == 0);
}

static void test_walking(void) {
    int i;
    begin(49);
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, 0, 0, 5); /* 49 areas are enough for 2 */
    frames(1);
    CHECK(map.distance == 2 && sent[0][5] == 2);
    for (i = 0; i < 25; i++) area(i % 5 - 2, i / 5 - 2, 0, 1, dynamic_codes, sizeof(dynamic_codes));
    clean();
    ludport_map_watch(&map, 16, 0, 2);
    frames(10);
    CHECK(sent_count == 2 && ludport_map_find(&map, -32, 0)); /* one more is kept */
    ludport_map_set(&map, -32, 5, 0, 44);
    ludport_map_watch(&map, 32, 0, 2);
    frames(20);
    CHECK(sent_count == 4 && sent[2][0] == 0x16 && sent[3][0] == 0x15); /* the change first */
    CHECK(ludport_map_find(&map, -32, 0) == NULL && ludport_map_find(&map, -16, 0));
    for (i = 0; i < 49 && !(areas[i].dirty && !areas[i].loaded); i++) {}
    CHECK(i < 49);
    /* On its way when we left. */
    CHECK(area(-2, 0, 0, 1, dynamic_codes, sizeof(dynamic_codes)) == 0 && ludport_map_find(&map, -32, 0) == NULL);
}

static void test_dropout(void) {
    begin(49);
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, 0, 0, 1);
    frames(1);
    area(0, 0, 0, 1, dynamic_codes, sizeof(dynamic_codes));
    state = LUDPORT_SESSION_RECONNECTING;
    CHECK(ludport_map_set(&map, 0, 40, 0, 33) == 0);
    sent_count = 0;
    frames(20);
    CHECK(sent_count == 0);
    state = LUDPORT_SESSION_ONLINE;
    welcome("A", "anyone", 6);
    CHECK(ludport_map_find(&map, 0, 0) != NULL); /* what you see stays */
    frames(20);
    CHECK(sent_count == 1 && sent[0][0] == 0x15); /* the change waits for its area */
    area(0, 0, 0, 1, NULL, 0);
    CHECK(ludport_map_get(&map, 0, 40, 0) == 33 && ludport_map_get(&map, 0, 0, 0) == 0);
    frames(20);
    CHECK(sent_count == 2 && sent[1][0] == 0x16 && sent[1][7] == 33);
    welcome("B", "host", 6);
    CHECK(map.on && map.host_only && ludport_map_find(&map, 0, 0) == NULL);
    welcome("B", NULL, 0); /* the setting is off, or an older server */
    sent_count = 0;
    frames(20);
    CHECK(!map.on && sent_count == 0 && ludport_map_set(&map, 0, 0, 0, 1) == -1);
    begin(8); /* too few areas for any view */
    welcome("A", "anyone", 6);
    ludport_map_watch(&map, 0, 0, 1);
    frames(5);
    CHECK(sent_count == 0);
}

int main(void) {
    test_unpacking();
    test_damaged();
    test_changes();
    test_many_changes();
    test_walking();
    test_dropout();
    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("map: ok\n");
    return 0;
}

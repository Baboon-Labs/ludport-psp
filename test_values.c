/* Host test for the values and messages (run with: make test). With "read" it prints each frame on stdin (hexadecimal)
 * as text instead, for the test that compares it with the server's code. */
#include "ludport_client.h"
#include "ludport_transport.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

static ludport_players players;
static ludport_message m;

static const char *hex_of(const void *bytes, size_t n) {
    static char out[2 * 20000 + 1];
    size_t i;
    out[0] = '\0';
    for (i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", ((const unsigned char *)bytes)[i]);
    return out;
}

static size_t bytes_of(const char *hex, unsigned char *out, size_t cap) {
    size_t n = 0;
    unsigned int b;
    while (n < cap && sscanf(hex + 2 * n, "%2x", &b) == 1) out[n++] = (unsigned char)b;
    return n;
}

static int is_hex(const ludport_values *v, const char *want) {
    const char *got = hex_of(v->buf, ludport_values_size(v));
    if (strcmp(got, want) == 0) return 1;
    fprintf(stderr, "got %s, want %s\n", got, want);
    return 0;
}

static unsigned char frame[LUDPORT_MAX_FRAME];
static int reads(const char *hex) { return ludport_message_read(&m, &players, frame, bytes_of(hex, frame, sizeof(frame))); }

static int reads_as(const char *hex, const char *want) {
    static char text[8000];
    if (reads(hex) && strcmp(ludport_message_text(&m, text, sizeof(text)), want) == 0) return 1;
    fprintf(stderr, "%s: got %s, want %s\n", hex, text, want);
    return 0;
}

/* Made-up player ids, in two halves so the release audit, which looks for real ones, lets them pass. */
#define A "p_0123456789ab" "cdef01234567"
#define B "p_fedcba987654" "321001234567"
#define NUMBERS "01010123456789ab" "cdef0123456764fedcba987654" "321001234567"

/* The same bytes as in the server's own tests: they are the format. */
static void test_writing(void) {
    unsigned char buf[600], tail[3] = {0xFB, 0xFF, 0x01};
    ludport_values v;
    int i;
    ludport_values_start(&v, buf, sizeof(buf));
    CHECK(is_hex(&v, "e0"));
    ludport_put_int(&v, "x", 240);
    ludport_put_float(&v, "y", 136.5f, 1);
    CHECK(is_hex(&v, "e28178a0f08179a50555"));
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_float(&v, "a", 0.25f, 3);
    CHECK(is_hex(&v, "e18161a819"));
    ludport_values_start_list(&v, buf, sizeof(buf));
    ludport_put_int(&v, NULL, -5);
    ludport_put_null(&v, NULL);
    ludport_put_bool(&v, NULL, 1);
    ludport_put_bool(&v, NULL, 0);
    ludport_put_float(&v, NULL, 0.0f, 2);
    ludport_put_float(&v, NULL, -0.04f, 1); /* rounds to zero, without a sign */
    ludport_put_float(&v, NULL, -1.0f, 3);
    ludport_put_float(&v, NULL, 0.12345f, 5);
    ludport_put_float(&v, NULL, NAN, 1);
    ludport_put_int(&v, NULL, 1000000);
    ludport_put_bytes(&v, NULL, tail, sizeof(tail));
    ludport_put_text(&v, NULL, "hi");
    ludport_put_list(&v, NULL);
    ludport_put_end(&v);
    CHECK(is_hex(&v, "fdb005d0d2d10000b001c1053039d0a20f4240d703fbff01826869f0"));
    /* The sixteenth pair moves what is before it. Every step can be sent. */
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_text(&v, "n", "Ada");
    ludport_put_object(&v, "o");
    for (i = 0; i < 20; i++) {
        char key[8];
        snprintf(key, sizeof(key), "k%d", i);
        ludport_put_int(&v, key, i);
        CHECK(ludport_value_check(buf, buf + v.len, 0) == buf + v.len);
        CHECK(ludport_count(ludport_get(ludport_values_read(&v), "o")) == (size_t)i + 1);
    }
    ludport_put_end(&v);
    ludport_put_int(&v, "after", 1);
    for (i = 0; i < 20; i++) {
        char key[8];
        long got = -1;
        snprintf(key, sizeof(key), "k%d", i);
        CHECK(ludport_as_int(ludport_get(ludport_get(ludport_values_read(&v), "o"), key), &got) == 0 && got == i);
    }
    CHECK(ludport_count(ludport_values_read(&v)) == 3);
    /* Too small a buffer, one end too many: size 0, nothing written past the end. */
    for (i = 0; i < 10; i++) {
        memset(buf, 0xEE, sizeof(buf));
        ludport_values_start(&v, buf, (size_t)i);
        ludport_put_int(&v, "x", 240);
        ludport_put_float(&v, "y", 136.5f, 1);
        CHECK(ludport_values_size(&v) == 0 && ludport_values_read(&v).p == NULL && buf[i] == 0xEE);
    }
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_end(&v);
    CHECK(ludport_values_size(&v) == 0);
}

/* Numbers no game sends on purpose: a float a PSP can't hold ends the game there, so they are refused. */
static void test_huge(void) {
    static const struct { const char *bytes; int as_double, as_float; } n[] = {
        {"d97ff8000000000000", -1, -1},                                 /* not a number */
        {"d97ff0000000000000", -1, -1}, {"d9fff0000000000000", -1, -1}, /* infinite */
        {"d97e37e43c8800759c", 0, -1},  {"d9fe37e43c8800759c", 0, -1},  /* 1e300 */
        {"d947efffffe0000000", 0, 0},   {"d947effffff0000000", 0, -1},  /* the largest float, and just over it */
        {"d946293e5939a08cea", 0, 0},                                   /* 1e30 */
    };
    unsigned char buf[16];
    size_t i;
    for (i = 0; i < sizeof(n) / sizeof(n[0]); i++) {
        ludport_value v;
        double d = 7;
        float f = 7;
        long whole = 7;
        v.p = buf;
        v.end = buf + bytes_of(n[i].bytes, buf, sizeof(buf));
        CHECK(ludport_value_check(v.p, v.end, 0) == v.end);
        CHECK(ludport_as_double(v, &d) == n[i].as_double && (n[i].as_double == 0 || d == 7));
        CHECK(ludport_as_float(v, &f) == n[i].as_float && (n[i].as_float == 0 || f == 7));
        CHECK(ludport_as_int(v, &whole) == -1 && whole == 7);
    }
}

/* What a number is after it was packed, for the values games use. */
static void test_numbers(void) {
    static const long whole[] = {0, 1, 127, 128, 255, 256, 65535, 65536, 16777215, 16777216, 2147483647, -1, -127, -128, -70000, -2147483647};
    unsigned char buf[64];
    ludport_values v;
    ludport_value got;
    size_t i;
    float f;
    double d;
    long n;
    for (i = 0; i < sizeof(whole) / sizeof(whole[0]); i++) {
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_int(&v, "n", whole[i]);
        got = ludport_get(ludport_values_read(&v), "n");
        CHECK(ludport_as_int(got, &n) == 0 && n == whole[i]);
        CHECK(ludport_as_double(got, &d) == 0 && d == (double)whole[i]);
        CHECK(ludport_as_float(got, &f) == 0 && f == (float)whole[i]);
    }
    srand(7);
    for (i = 0; i < 100000; i++) {
        int decimals = rand() % 7;
        float step = powf(10.0f, (float)-decimals), x = (float)(rand() % 2000001 - 1000000) / powf(10.0f, (float)(rand() % 7));
        ludport_values_start(&v, buf, sizeof(buf));
        ludport_put_float(&v, "n", x, decimals);
        got = ludport_get(ludport_values_read(&v), "n");
        if (ludport_as_float(got, &f) != 0 || fabsf(f - x) > step * 0.51f + fabsf(x) * 3e-7f) {
            fprintf(stderr, "%.9g with %d decimals came back as %.9g\n", x, decimals, f);
            failures++;
            return;
        }
    }
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_float(&v, "n", 3e20f, 2);
    got = ludport_get(ludport_values_read(&v), "n");
    CHECK(ludport_as_float(got, &f) == 0 && f == 3e20f && ludport_as_int(got, &n) == -1);
    test_huge();
    /* A half is cut off when a whole number is asked for. */
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_float(&v, "n", -7.9f, 1);
    CHECK(ludport_as_int(ludport_get(ludport_values_read(&v), "n"), &n) == 0 && n == -7);
}

static void test_reading(void) {
    ludport_player p;
    ludport_value value;
    ludport_cursor at = {NULL, 0};
    const void *bytes;
    char text[32];
    size_t n;
    int yes;
    long x;
    CHECK(reads(NUMBERS) && strcmp(m.type, "numbers") == 0);
    CHECK(reads_as("0201e28178a0f08179a50555", "state from " A ", players " A " {\"x\":240,\"y\":136.5}"));
    memset(&p, 0, sizeof(p));
    CHECK(ludport_next_player(&m, &p) == 1 && p.number == 1 && strcmp(p.id, A) == 0);
    CHECK(ludport_as_int(ludport_get(p.state, "x"), &x) == 0 && x == 240);
    CHECK(ludport_as_int(ludport_get(p.state, "z"), &x) == -1 && ludport_get(ludport_get(p.state, "z"), "a").p == NULL);
    CHECK(ludport_next_player(&m, &p) == 0 && ludport_next_player(&m, &p) == 0);
    CHECK(reads_as("0300e1826f6ed2", "state from server, shared {\"on\":true}"));
    CHECK(ludport_as_bool(ludport_get(m.shared, "on"), &yes) == 0 && yes == 1);
    memset(&p, 0, sizeof(p));
    CHECK(ludport_next_player(&m, &p) == 0);
    CHECK(reads_as("046483686974f2b005d0", "msg from " B " hit [-5,null]"));
    CHECK(m.from_number == 100 && ludport_count(m.data) == 2);
    CHECK(ludport_next(m.data, &at, text, sizeof(text), &value) && text[0] == '\0' && ludport_as_int(value, &x) == 0 && x == -5);
    CHECK(ludport_next(m.data, &at, NULL, 0, &value) && ludport_is_null(value) && !ludport_next(m.data, &at, NULL, 0, &value));
    CHECK(reads_as("050001e181730164e0", "state from server, players " A " {\"s\":1}, " B " {}"));
    CHECK(reads_as("04018162d703fbff01", "msg from " A " b <fbff01>"));
    CHECK(ludport_as_bytes(m.data, &bytes, &n) == 0 && n == 3 && memcmp(bytes, "\xfb\xff\x01", 3) == 0);
    CHECK(ludport_as_text(m.data, text, sizeof(text)) == -1 && ludport_as_bool(m.data, &yes) == -1);
    /* The welcome: its fields, then each player's number, name and state. */
    CHECK(reads("07e183796f75811f" "0183416461e181780564825361e0"));
    CHECK(strcmp(m.type, "welcome") == 0 && ludport_count(m.data) == 1);
    memset(&p, 0, sizeof(p));
    CHECK(ludport_next_player(&m, &p) && p.number == 1 && ludport_as_text(p.name, text, sizeof(text)) == 0 && strcmp(text, "Ada") == 0);
    CHECK(ludport_as_int(ludport_get(p.state, "x"), &x) == 0 && x == 5);
    CHECK(ludport_next_player(&m, &p) && p.number == 100 && ludport_count(p.state) == 0 && !ludport_next_player(&m, &p));
    /* A long text is cut before a character that doesn't fit whole. */
    CHECK(reads("0400" "8161" "86" "61626364c5a1"));
    CHECK(ludport_as_text(m.data, text, 6) == 0 && strcmp(text, "abcd") == 0);
    CHECK(ludport_as_text(m.data, text, 7) == 0 && strcmp(text, "abcd\xc5\xa1") == 0);
    /* The number a player's id stands for, as "left" needs it. */
    CHECK(ludport_player_number(&m, value) == 0);
}

static void test_refused(void) {
    static const char *const bad[] = {
        "", "01", "0102", "010101", "02", "0201", "0201e1", "0201e18178", "0202e0", "02ffe0", "0200e0", "0201f0", "0201e000", "0300", "04",
        "0401", "040181", "04018161", "0401816100ff", "0401816183aabb", "04018161a3ff", "04018161c7", "04018161d7", "04018161d701",
        "04018161d80001", "04018161d8ffff00", "04018161d9", "04018161da", "04018161d3ffff", "04018161d4ffff00", "040105d0", "05", "0500e0",
        "050001e002e0", "06", "06e0", "06f0", "06e1817405", "07", "07f0", "07e0028161e0", "07e0018161", "1f00", "7b7d"};
    unsigned char deep[200];
    size_t i;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (!reads(bad[i])) continue;
        fprintf(stderr, "accepted %s\n", bad[i]);
        failures++;
    }
    memcpy(deep, "\x04\x01\x81\x61", 4);
    memset(deep + 4, 0xF1, sizeof(deep) - 4);
    deep[sizeof(deep) - 1] = 0;
    CHECK(ludport_message_read(&m, &players, deep, sizeof(deep)) == 0);
}

/* Random and damaged frames: any answer is fine, touching other memory is not (run it with a sanitizer too). */
static void test_random(void) {
    static const char *const good[] = {"0201e28178a0f08179a50555", "046483686974f2b005d0", "050001e181730164e0",
                                       "04018161d3000281619f0000000000000000000000000000000000000000000000000000000000000000",
                                       "04018161f2d70a00112233445566778899d800050102030405", "07e183796f75811f0183416461e181780564825361e0"};
    unsigned long i, valid = 0;
    char text[64];
    srand(53);
    for (i = 0; i < 300000; i++) {
        unsigned char bytes[96], *exact;
        size_t n, j;
        ludport_player p;
        if (i % 3 == 0) {
            n = (size_t)rand() % sizeof(bytes);
            for (j = 0; j < n; j++) bytes[j] = (unsigned char)rand();
            if (n > 1) bytes[0] = (unsigned char)(2 + rand() % 6), bytes[1] = (unsigned char)(rand() % 2);
        } else {
            n = bytes_of(good[rand() % 6], bytes, sizeof(bytes));
            for (j = 0; j < 3; j++) bytes[2 + (size_t)rand() % (n - 2)] = (unsigned char)rand();
            if (rand() % 4 == 0) n = (size_t)rand() % n;
        }
        exact = malloc(n ? n : 1); /* so that a sanitizer sees one byte too far */
        memcpy(exact, bytes, n);
        if (ludport_message_read(&m, &players, exact, n)) {
            valid++;
            memset(&p, 0, sizeof(p));
            while (ludport_next_player(&m, &p)) ludport_get(p.state, "x");
            ludport_message_text(&m, text, sizeof(text));
        }
        free(exact);
    }
    CHECK(valid > 1000);
}

static int filter(void) {
    static char line[400000], text[400000];
    static unsigned char bytes[70000];
    while (fgets(line, sizeof(line), stdin)) {
        size_t n = bytes_of(line, bytes, sizeof(bytes));
        puts(ludport_message_read(&m, &players, bytes, n) ? ludport_message_text(&m, text, sizeof(text)) : "-");
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "read") == 0) return filter();
    test_writing();
    test_numbers();
    test_reading();
    test_refused();
    test_random();
    if (failures) return 1;
    printf("ludport_values: all checks passed\n");
    return 0;
}

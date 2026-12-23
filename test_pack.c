/* Host test for ludport_pack (run with: make test). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_pack.h"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            if (++failures > 20) exit(1);                                     \
        }                                                                     \
    } while (0)

static unsigned seed = 1;
static unsigned rnd(void) { return seed = seed * 1664525u + 1013904223u, (seed >> 8) ^ (seed << 16); }

/* As it arrives: raw bytes in a message. */
static ludport_value sent(const void *bytes, int n) {
    static unsigned char packed[600];
    ludport_values v;
    ludport_value value;
    ludport_values_start_list(&v, packed, sizeof(packed));
    ludport_put_bytes(&v, NULL, bytes, n < 0 ? 0 : (size_t)n);
    value = ludport_values_read(&v);
    value.p++;
    return value;
}
static ludport_value whole_number(long number) {
    static unsigned char packed[16];
    ludport_values v;
    ludport_value value;
    ludport_values_start_list(&v, packed, sizeof(packed));
    ludport_put_int(&v, NULL, number);
    value = ludport_values_read(&v);
    value.p++;
    return value;
}

static void whole_numbers(void) {
    int n;
    static const int32_t edge[] = {INT32_MIN, INT32_MIN + 1, -65537, -65536, -1, 0, 1, 65535, 65536, INT32_MAX - 1, INT32_MAX};
    int i, j, k;
    unsigned char text[16];
    ludport_packer p;
    ludport_unpacker u;
    /* Every pair of edges as a range, every edge as a value: a value outside is moved to the nearest end. */
    for (i = 0; i < 11; i++)
        for (j = i; j < 11; j++)
            for (k = 0; k < 11; k++) {
                int32_t want = edge[k] < edge[i] ? edge[i] : edge[k] > edge[j] ? edge[j] : edge[k];
                ludport_pack_start(&p, text, sizeof(text), 1);
                ludport_pack_flag(&p, 1); /* so nothing starts at a whole byte */
                ludport_pack_int(&p, edge[k], edge[i], edge[j]);
                CHECK((n = ludport_pack_end(&p)) > 0);
                CHECK(ludport_unpack_start(&u, sent(text, n), 1) == LUDPORT_UNPACK_OK);
                CHECK(ludport_unpack_flag(&u) == 1);
                CHECK(ludport_unpack_int(&u, edge[i], edge[j]) == want);
                CHECK(ludport_unpack_end(&u) == LUDPORT_UNPACK_OK);
            }
    for (i = 0; i < 200000; i++) {
        int32_t v = (int32_t)(rnd() ^ (rnd() << 11));
        ludport_pack_start(&p, text, sizeof(text), 31);
        ludport_pack_int(&p, v, INT32_MIN, INT32_MAX);
        CHECK((n = ludport_pack_end(&p)) == 5); /* 1 + 32 bits */
        ludport_unpack_start(&u, sent(text, n), 31);
        CHECK(ludport_unpack_int(&u, INT32_MIN, INT32_MAX) == v);
        CHECK(ludport_unpack_end(&u) == 0);
    }
    /* A range the wrong way round is a mistake in the game: it never becomes a message. */
    ludport_pack_start(&p, text, sizeof(text), 1);
    ludport_pack_int(&p, 1, 5, 4);
    CHECK(ludport_pack_end(&p) == -1);
}

static void positions_and_angles(void) {
    int n;
    static const float steps[] = {1.0f, 0.5f, 0.1f, 0.01f, 0.001f, 0.0001f};
    size_t s;
    int i, bits;
    unsigned char text[16];
    ludport_packer p;
    ludport_unpacker u;
    for (s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
        double worst = 0;
        for (i = 0; i < 20000; i++) {
            float v = -320.0f + (float)(rnd() % 640001) / 1000.0f, got;
            double off;
            ludport_pack_start(&p, text, sizeof(text), 2);
            ludport_pack_fixed(&p, v, -320.0f, 320.0f, steps[s]);
            CHECK((n = ludport_pack_end(&p)) > 0);
            ludport_unpack_start(&u, sent(text, n), 2);
            got = ludport_unpack_fixed(&u, -320.0f, 320.0f, steps[s]);
            CHECK(ludport_unpack_end(&u) == 0 && got >= -320.0f && got <= 320.0f);
            off = fabs((double)got - (double)v);
            if (off > worst) worst = off;
        }
        printf("  step %g: at most %.6f off\n", (double)steps[s], worst);
        CHECK(worst <= (double)steps[s] * 0.5 + 0.0001); /* and what a float can't hold at 320 */
    }
    /* Too fine for a float: refused on both sides, instead of a wrong position. */
    ludport_pack_start(&p, text, sizeof(text), 2);
    ludport_pack_fixed(&p, 1.0f, -320.0f, 320.0f, 0.00001f);
    CHECK((n = ludport_pack_end(&p)) == -1);
    for (i = 0; i < 3; i++) {
        static const float bad[3][3] = {{0, 1, 0}, {0, 1, -1}, {1, 0, 1}};
        ludport_pack_start(&p, text, sizeof(text), 2);
        ludport_pack_fixed(&p, 0.5f, bad[i][0], bad[i][1], bad[i][2]);
        CHECK((n = ludport_pack_end(&p)) == -1);
    }
    /* Not a number, and infinity, stay inside the range. */
    ludport_pack_start(&p, text, sizeof(text), 2);
    ludport_pack_fixed(&p, NAN, 0, 100, 1);
    ludport_pack_fixed(&p, INFINITY, 0, 100, 1);
    ludport_pack_fixed(&p, -INFINITY, 0, 100, 1);
    ludport_pack_angle(&p, NAN, 8);
    ludport_pack_angle(&p, INFINITY, 8);
    CHECK((n = ludport_pack_end(&p)) > 0);
    ludport_unpack_start(&u, sent(text, n), 2);
    CHECK(ludport_unpack_fixed(&u, 0, 100, 1) == 0.0f && ludport_unpack_fixed(&u, 0, 100, 1) == 100.0f);
    CHECK(ludport_unpack_fixed(&u, 0, 100, 1) == 0.0f && ludport_unpack_angle(&u, 8) == 0.0f);
    CHECK(ludport_unpack_angle(&u, 8) == 0.0f && ludport_unpack_end(&u) == 0);

    for (bits = 1; bits <= 16; bits++)
        for (i = 0; i < 2000; i++) {
            float a = ((float)(rnd() % 60001) - 30000.0f) / 1000.0f, got;
            double off;
            ludport_pack_start(&p, text, sizeof(text), 2);
            ludport_pack_angle(&p, a, bits);
            CHECK((n = ludport_pack_end(&p)) > 0);
            ludport_unpack_start(&u, sent(text, n), 2);
            got = ludport_unpack_angle(&u, bits);
            CHECK(ludport_unpack_end(&u) == 0 && got > -3.1416f && got < 3.1416f);
            off = fabs(remainder((double)got - (double)a, 6.283185307179586));
            CHECK(off <= 3.14159266 / (1 << bits) + 0.00001);
        }
}

static void texts_and_versions(void) {
    int n;
    unsigned char text[200];
    char out[64];
    ludport_packer p;
    ludport_unpacker u;
    /* The format itself: a browser game reads these same bytes, so they must never change. */
    ludport_pack_start(&p, text, sizeof(text), 3);
    ludport_pack_fixed(&p, 120.5f, 0, 640, 0.5f);
    ludport_pack_angle(&p, 1.5707963f, 6);
    ludport_pack_flag(&p, 1);
    ludport_pack_int(&p, -7, -10, 10);
    ludport_pack_text(&p, "Ana", 12);
    CHECK((n = ludport_pack_end(&p)) == 8);
    CHECK(memcmp(text, "\x03\x1E\x28\x46\x68\x2D\xCC\x20", 8) == 0); /* worked out by hand from the bits */
    ludport_unpack_start(&u, sent(text, n), 3);
    CHECK(ludport_unpack_fixed(&u, 0, 640, 0.5f) == 120.5f);
    CHECK(fabsf(ludport_unpack_angle(&u, 6) - 1.5707963f) < 0.001f);
    CHECK(ludport_unpack_flag(&u) == 1 && ludport_unpack_int(&u, -10, 10) == -7);
    ludport_unpack_text(&u, out, sizeof(out), 12);
    CHECK(strcmp(out, "Ana") == 0 && ludport_unpack_end(&u) == 0);

    CHECK(ludport_unpack_start(&u, sent(text, n), 4) == LUDPORT_UNPACK_OLDER);
    CHECK(ludport_unpack_int(&u, 5, 9) == 5 && ludport_unpack_end(&u) == LUDPORT_UNPACK_BAD);
    CHECK(ludport_unpack_start(&u, sent(text, n), 2) == LUDPORT_UNPACK_NEWER);
    CHECK(ludport_unpack_start(&u, (ludport_value){NULL, NULL}, 2) == LUDPORT_UNPACK_BAD);
    CHECK(ludport_unpack_start(&u, whole_number(12), 2) == LUDPORT_UNPACK_BAD);
    CHECK(ludport_unpack_start(&u, sent("", 0), 2) == LUDPORT_UNPACK_BAD);

    /* Cut between characters, never inside one; a control character can't come through. */
    ludport_pack_start(&p, text, sizeof(text), 1);
    ludport_pack_text(&p, "caf\xC3\xA9", 4);
    ludport_pack_text(&p, "a\nb", 10);
    ludport_pack_text(&p, NULL, 10);
    ludport_pack_flags(&p, 0xDEADBEEFu, 32);
    CHECK((n = ludport_pack_end(&p)) > 0);
    ludport_unpack_start(&u, sent(text, n), 1);
    ludport_unpack_text(&u, out, sizeof(out), 4);
    CHECK(strcmp(out, "caf") == 0);
    ludport_unpack_text(&u, out, sizeof(out), 10);
    CHECK(strcmp(out, "a?b") == 0);
    ludport_unpack_text(&u, out, sizeof(out), 10);
    CHECK(out[0] == '\0' && ludport_unpack_flags(&u, 32) == 0xDEADBEEFu && ludport_unpack_end(&u) == 0);

    /* No room: never half a message. */
    {
        char small[6];
        memset(small, 'x', sizeof(small));
        ludport_pack_start(&p, small, 4, 1);
        ludport_pack_flags(&p, 0, 32); /* one byte too many */
        CHECK(ludport_pack_end(&p) == -1 && small[4] == 'x');
        ludport_pack_start(&p, small, 0, 1);
        CHECK((n = ludport_pack_end(&p)) == -1);
    }
}

static int valid_utf8(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int more = *p < 0x80 ? 0 : *p >= 0xC2 && *p < 0xE0 ? 1 : (*p & 0xF0) == 0xE0 ? 2 : *p >= 0xF0 && *p < 0xF5 ? 3 : -1;
        if (more < 0 || (more == 0 && *p < 0x20)) return 0;
        for (p++; more > 0; more--, p++)
            if ((*p & 0xC0) != 0x80) return 0;
    }
    return 1;
}

/* One message made of everything, damaged in every way a stranger could. The copy is exactly as large as the value, so the
 * address checker (-fsanitize=address) sees a read of one byte too many. */
static void damaged(void) {
    int i, accepted = 0;
    for (i = 0; i < 300000; i++) {
        unsigned char text[120], *copy;
        char out[24];
        size_t n, k;
        int how = (int)(rnd() % 4), value;
        float f;
        ludport_value whole, given;
        ludport_packer p;
        ludport_unpacker u;
        ludport_pack_start(&p, text, sizeof(text), 5);
        ludport_pack_int(&p, (int32_t)rnd(), -1000, 1000);
        ludport_pack_fixed(&p, 5.0f, 0, 10, 0.25f);
        ludport_pack_text(&p, "Zo\xC3\xAB", 20);
        ludport_pack_flags(&p, rnd(), 17);
        ludport_pack_angle(&p, 1.0f, 9);
        whole = sent(text, ludport_pack_end(&p));
        n = (size_t)(whole.end - whole.p);
        if (how == 1) n = 1 + rnd() % (n - 1); /* cut off */
        copy = (unsigned char *)malloc(n);
        memcpy(copy, whole.p, n);
        if (how == 0) copy[rnd() % n] = (unsigned char)rnd();                           /* any byte anywhere */
        if (how == 1 && n > 2) copy[1] = (unsigned char)(n - 2);                         /* and it says so itself */
        if (how == 2) for (k = 3; k < n; k++) copy[k] = (unsigned char)rnd();             /* well formed nonsense */
        if (how == 3) for (k = 0; k < n; k++) copy[k] = (unsigned char)rnd();
        given.p = copy;
        given.end = copy + n;
        if (ludport_unpack_start(&u, given, 5) == 0) {
            value = ludport_unpack_int(&u, -1000, 1000);
            CHECK(value >= -1000 && value <= 1000);
            f = ludport_unpack_fixed(&u, 0, 10, 0.25f);
            CHECK(f >= 0.0f && f <= 10.0f);
            memset(out, 'x', sizeof(out));
            ludport_unpack_text(&u, out, 21, 20);
            CHECK(memchr(out, 0, 21) != NULL && valid_utf8(out));
            CHECK(ludport_unpack_flags(&u, 17) < 1u << 17);
            f = ludport_unpack_angle(&u, 9);
            CHECK(f > -3.1416f && f < 3.1416f);
            if (ludport_unpack_end(&u) == 0) accepted++;
        }
        free(copy);
    }
    printf("  300,000 damaged values: all numbers stayed in range; %d could still be read as something\n", accepted);
}

int main(void) {
    puts("whole numbers, the full range");
    whole_numbers();
    puts("positions and angles");
    positions_and_angles();
    puts("texts and format versions");
    texts_and_versions();
    puts("damaged input");
    damaged();
    puts(failures ? "test_pack FAILED" : "test_pack passed");
    return failures != 0;
}

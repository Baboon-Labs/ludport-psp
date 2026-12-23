/*
 * For the tests only: turns readable JSON text into the frames a server sends, and frames back into text, so a test can
 * say what is on the wire in plain words. The library itself has no JSON in its messages.
 */
#ifndef LUDPORT_TEST_TEXT_H
#define LUDPORT_TEST_TEXT_H

#include "ludport_client.h"
#include "ludport_transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FUNCTION static __attribute__((unused))

/* ---------- text to values ---------- */

static const char *text_string(const char *p, char *out, size_t size) {
    size_t n = 0;
    for (p++; *p && *p != '"'; p++) {
        char ch = *p;
        if (ch == '\\') {
            ch = *++p;
            if (ch == 'n') ch = '\n';
            if (ch == 'u') {
                ch = (char)strtol(p + 3, NULL, 16); /* the last two digits: enough for control characters */
                p += 4;
            }
        }
        if (n + 1 < size) out[n++] = ch;
    }
    out[n] = '\0';
    return p + 1;
}

static const char *text_value(ludport_values *v, const char *key, const char *p) {
    static __thread char text[20000];
    if (*p == '{' || *p == '[') {
        int object = *p == '{';
        if (key || v->depth > 0) {
            if (object) ludport_put_object(v, key);
            else ludport_put_list(v, key);
        }
        for (p++; *p && *p != '}' && *p != ']';) {
            char name[128];
            if (object) p = text_string(p, name, sizeof(name)) + 1; /* and the colon */
            p = text_value(v, object ? name : NULL, p);
            if (*p == ',') p++;
        }
        ludport_put_end(v);
        return p + 1;
    }
    if (*p == '"') {
        p = text_string(p, text, sizeof(text));
        ludport_put_text(v, key, text);
        return p;
    }
    if (*p == '<') { /* raw bytes, as ludport_value_text writes them */
        size_t n = 0;
        for (p++; *p && *p != '>'; p += 2, n++) {
            char two[3] = {p[0], p[1], '\0'};
            text[n] = (char)strtol(two, NULL, 16);
        }
        ludport_put_bytes(v, key, text, n);
        return p + 1;
    }
    if (*p == 't' || *p == 'f') {
        ludport_put_bool(v, key, *p == 't');
        return p + (*p == 't' ? 4 : 5);
    }
    if (*p == 'n') {
        ludport_put_null(v, key);
        return p + 4;
    }
    {
        char *end;
        double x = strtod(p, &end);
        const char *point = memchr(p, '.', (size_t)(end - p));
        int decimals = point ? (int)(end - point) - 1 : 0, i;
        double steps = x;
        for (i = 0; i < decimals; i++) steps *= 10.0;
        if (point && decimals <= 6 && steps > -4e9 && steps < 4e9) /* exact: a float can't hold every number */
            ludport_put_fixed(v, key, (long)(steps < 0 ? steps - 0.5 : steps + 0.5), decimals);
        else if (point) ludport_put_float(v, key, (float)x, decimals);
        else ludport_put_int(v, key, (long)x);
        return end;
    }
}

/* Packs an object, for ludport_set_me and the others. The values stay valid until the eighth call after it. */
TEST_FUNCTION const ludport_values *values_of(const char *json) {
    static __thread unsigned char bufs[8][20000];
    static __thread ludport_values all[8];
    static __thread int turn;
    ludport_values *v = &all[turn = (turn + 1) & 7];
    ludport_values root;
    const char *p = json;
    ludport_values_start(&root, bufs[turn], sizeof(bufs[turn]));
    for (p++; *p && *p != '}';) {
        char name[128];
        p = text_string(p, name, sizeof(name)) + 1;
        p = text_value(&root, name, p);
        if (*p == ',') p++;
    }
    *v = root;
    return v;
}

/* The frame for one whole message. Returns its size. */
TEST_FUNCTION size_t frame_of(const char *json, unsigned char *out, size_t size) {
    const ludport_values *v = values_of(json);
    size_t n = ludport_values_size(v);
    if (n == 0 || n + 1 > size) {
        fprintf(stderr, "frame_of: too long or damaged: %.100s\n", json);
        exit(9);
    }
    out[0] = LUDPORT_FRAME_WHOLE;
    memcpy(out + 1, v->buf, n);
    return n + 1;
}

/* ---------- values to text ---------- */

/* What a client's frame says. A player it sends to is a number. */
TEST_FUNCTION void text_of_frame(const unsigned char *frame, size_t n, char *out, size_t size) {
    char name[300] = "";
    char to[24] = "";
    ludport_value v;
    v.p = frame + 1;
    v.end = frame + n;
    out[0] = '\0';
    if (n < 2) return;
    if (frame[0] == LUDPORT_FRAME_TO) {
        if (*v.p == 0) snprintf(to, sizeof(to), "\"to\":\"host\",");
        else snprintf(to, sizeof(to), "\"to\":%d,", *v.p);
        v.p++;
    }
    if (frame[0] == LUDPORT_FRAME_TO || frame[0] == LUDPORT_FRAME_EVENT) {
        ludport_value_text(v, name, sizeof(name));
        v.p = ludport_value_check(v.p, v.end, 0);
    }
    if (ludport_value_check(v.p, v.end, 0) != v.end) {
        fprintf(stderr, "text_of_frame: damaged\n");
        exit(9);
    }
    if (frame[0] == LUDPORT_FRAME_ME) snprintf(out, size, "{\"t\":\"set\",\"scope\":\"me\",\"patch\":");
    else if (frame[0] == LUDPORT_FRAME_SHARED) snprintf(out, size, "{\"t\":\"set\",\"scope\":\"shared\",\"patch\":");
    else if (name[0]) snprintf(out, size, "{\"t\":\"send\",%s\"type\":%s,\"data\":", to, name);
    n = strlen(out);
    ludport_value_text(v, out + n, size - n);
    if (n > 0 && strlen(out) + 1 < size) strcat(out, "}");
}

/* What the game's callback got. */
TEST_FUNCTION const char *text_of(const ludport_message *m) {
    static __thread char out[20000];
    return ludport_message_text(m, out, sizeof(out));
}

#endif

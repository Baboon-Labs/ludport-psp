#include "ludport_values.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The format is described in Ludport's protocol documentation, "Values". The first byte of each value is its tag:
 *   00-7F        a number from 0 to 127
 *   80-9F        text of 0 to 31 bytes; D5: a length byte follows; D6: two length bytes
 *   A0-BF        a number with up to 3 digits after the point: sign, scale and size in the tag, then 1 to 4 bytes
 *   C0-CF        a number: sign and size in the tag, then its scale and 1 to 8 bytes; D9: a double
 *   D0 D1 D2     null, false, true
 *   D7 D8        raw bytes with one or two length bytes
 *   E0-EF        an object of 0 to 15 pairs; D3: two count bytes follow
 *   F0-FF        a list of 0 to 15 items; D4: two count bytes follow */
#define TAG_NULL 0xD0
#define TAG_FALSE 0xD1
#define TAG_TRUE 0xD2
#define TAG_DOUBLE 0xD9

#define MAX_DEPTH 32

/* ---------- writing ---------- */

static void put_all(ludport_values *v, const void *p, size_t n) {
    if (v->cap - v->len < n) {
        v->full = 1;
        return;
    }
    if (n > 0) memcpy(v->buf + v->len, p, n);
    v->len += n;
}

static void put(ludport_values *v, unsigned int b) {
    unsigned char one = (unsigned char)b;
    put_all(v, &one, 1);
}

static void put_text(ludport_values *v, const char *text, size_t n) {
    if (n < 32) {
        put(v, 0x80 | (unsigned int)n);
    } else if (n < 256) {
        put(v, 0xD5);
        put(v, (unsigned int)n);
    } else if (n < 65536) {
        put(v, 0xD6);
        put(v, (unsigned int)(n >> 8));
        put(v, (unsigned int)(n & 0xFF));
    } else {
        v->full = 1;
    }
    if (!v->full) put_all(v, text, n);
}

static void open_group(ludport_values *v, int object) {
    if (v->depth >= LUDPORT_VALUES_DEPTH) {
        v->full = 1;
        return;
    }
    v->open[v->depth].at = v->len;
    v->open[v->depth].count = 0;
    v->open[v->depth].object = object;
    v->depth++;
    put(v, object ? 0xE0 : 0xF0);
}

/* Counts one more pair or item in the innermost group and writes its key. Returns 0 when there is no room. The count is
 * always right, so the values can be sent at any time. */
static int begin(ludport_values *v, const char *key) {
    size_t at;
    unsigned count;
    int object;
    if (v->full || v->depth == 0) {
        v->full = 1;
        return 0;
    }
    at = v->open[v->depth - 1].at;
    count = ++v->open[v->depth - 1].count;
    object = v->open[v->depth - 1].object;
    if (count == 16) {
        /* From here on the count has two bytes of its own. */
        if (v->cap - v->len < 2) {
            v->full = 1;
            return 0;
        }
        memmove(v->buf + at + 3, v->buf + at + 1, v->len - at - 1);
        v->len += 2;
        v->buf[at] = object ? 0xD3 : 0xD4;
    }
    if (count < 16) {
        v->buf[at] = (unsigned char)((object ? 0xE0 : 0xF0) | count);
    } else {
        v->buf[at + 1] = (unsigned char)(count >> 8);
        v->buf[at + 2] = (unsigned char)count;
    }
    if (object) put_text(v, key ? key : "", key ? strlen(key) : 0);
    return !v->full;
}

static void start(ludport_values *v, void *buf, size_t size, int object) {
    v->buf = (unsigned char *)buf;
    v->cap = size;
    v->len = 0;
    v->full = 0;
    v->depth = 0;
    open_group(v, object);
}

void ludport_values_start(ludport_values *v, void *buf, size_t size) { start(v, buf, size, 1); }
void ludport_values_start_list(ludport_values *v, void *buf, size_t size) { start(v, buf, size, 0); }

/* digits with `scale` of them after the point. */
static void put_number(ludport_values *v, int negative, uint32_t digits, int scale) {
    int size, i;
    while (scale > 0 && digits % 10 == 0) {
        digits /= 10;
        scale--;
    }
    if (scale == 0 && !negative && digits < 128) {
        put(v, digits);
        return;
    }
    size = digits < 0x100 ? 1 : digits < 0x10000 ? 2 : digits < 0x1000000 ? 3 : 4;
    if (scale <= 3) {
        put(v, 0xA0u | (negative ? 0x10u : 0u) | ((unsigned int)scale << 2) | (unsigned int)(size - 1));
    } else {
        put(v, 0xC0u | (negative ? 0x08u : 0u) | (unsigned int)(size - 1));
        put(v, (unsigned int)scale);
    }
    for (i = size - 1; i >= 0; i--) put(v, (digits >> (8 * i)) & 0xFF);
}

void ludport_put_int(ludport_values *v, const char *key, long value) {
    unsigned long digits = value < 0 ? 0UL - (unsigned long)value : (unsigned long)value;
    if (!begin(v, key)) return;
    if (digits > 0xFFFFFFFFUL) {
        /* Only where long has 64 bits. */
        int i;
        put(v, 0xC0u | (value < 0 ? 0x08u : 0u) | 7u);
        put(v, 0);
        for (i = 7; i >= 0; i--) put(v, (unsigned int)(((uint64_t)digits >> (8 * i)) & 0xFF));
        return;
    }
    put_number(v, value < 0, (uint32_t)digits, 0);
}

void ludport_put_float(ludport_values *v, const char *key, float value, int decimals) {
    static const float powers[] = {1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f, 100000.0f, 1000000.0f};
    float size = fabsf(value), digits;
    if (!begin(v, key)) return;
    if (!(size <= 4.0e9f)) {
        /* Not a number, or far outside any game world: null, or the value with fewer digits. */
        union {
            double d;
            uint64_t bits;
        } whole;
        int i;
        whole.d = (double)value;
        if (!(size <= 3.4028235e38f)) {
            put(v, TAG_NULL);
            return;
        }
        put(v, TAG_DOUBLE);
        for (i = 7; i >= 0; i--) put(v, (unsigned int)((whole.bits >> (8 * i)) & 0xFF));
        return;
    }
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    while (decimals > 0 && size * powers[decimals] > 4.0e9f) decimals--;
    digits = size * powers[decimals];
    /* Above 2^23 a float has no digits after the point left, and adding a half would only disturb it. */
    if (digits < 8388608.0f) digits += 0.5f;
    put_number(v, value < 0.0f && digits >= 1.0f, (uint32_t)digits, decimals);
}

void ludport_put_fixed(ludport_values *v, const char *key, long steps, int decimals) {
    unsigned long digits = steps < 0 ? 0UL - (unsigned long)steps : (unsigned long)steps;
    if (digits > 0xFFFFFFFFUL || decimals < 0 || decimals > 6) v->full = 1;
    else if (begin(v, key)) put_number(v, steps < 0, (uint32_t)digits, decimals);
}

void ludport_put_text(ludport_values *v, const char *key, const char *text) {
    ludport_put_text_n(v, key, text, text ? strlen(text) : 0);
}

void ludport_put_text_n(ludport_values *v, const char *key, const char *text, size_t n) {
    if (begin(v, key)) put_text(v, text, n);
}

void ludport_put_bool(ludport_values *v, const char *key, int value) {
    if (begin(v, key)) put(v, value ? TAG_TRUE : TAG_FALSE);
}

void ludport_put_null(ludport_values *v, const char *key) {
    if (begin(v, key)) put(v, TAG_NULL);
}

void ludport_put_bytes(ludport_values *v, const char *key, const void *bytes, size_t n) {
    if (!begin(v, key)) return;
    if (n > 65535) {
        v->full = 1;
        return;
    }
    if (n < 256) {
        put(v, 0xD7);
    } else {
        put(v, 0xD8);
        put(v, (unsigned int)(n >> 8));
    }
    put(v, (unsigned int)(n & 0xFF));
    put_all(v, bytes, n);
}

void ludport_put_object(ludport_values *v, const char *key) {
    if (begin(v, key)) open_group(v, 1);
}

void ludport_put_list(ludport_values *v, const char *key) {
    if (begin(v, key)) open_group(v, 0);
}

void ludport_put_end(ludport_values *v) {
    if (v->depth > 1) v->depth--;
    else v->full = 1;
}

size_t ludport_values_size(const ludport_values *v) { return v->full ? 0 : v->len; }

ludport_value ludport_values_read(const ludport_values *v) {
    ludport_value out = {NULL, NULL};
    if (!v->full) {
        out.p = v->buf;
        out.end = v->buf + v->len;
    }
    return out;
}

/* ---------- reading ---------- */

/* What a tag and the bytes after it say: how far the head goes, and how many bytes, pairs or items follow it. */
typedef struct {
    enum { NUMBER, TEXT, BYTES, OBJECT, LIST, OTHER, DAMAGED } kind;
    const unsigned char *body;
    size_t n;
} head;

static head read_head(const unsigned char *p, const unsigned char *end) {
    head h;
    unsigned int tag;
    int lengths = 0;
    h.kind = DAMAGED;
    h.body = p;
    h.n = 0;
    if (p >= end) return h;
    tag = *p++;
    if (tag < 0x80) {
        h.kind = NUMBER;
    } else if (tag < 0xA0) {
        h.kind = TEXT;
        h.n = tag & 0x1F;
    } else if (tag < 0xC0) {
        h.kind = NUMBER;
        h.n = (tag & 3) + 1;
    } else if (tag < 0xD0) {
        h.kind = NUMBER;
        h.n = (tag & 7) + 2;
    } else if (tag >= 0xE0) {
        h.kind = tag < 0xF0 ? OBJECT : LIST;
        h.n = tag & 0x0F;
    } else {
        switch (tag) {
        case TAG_NULL:
        case TAG_FALSE:
        case TAG_TRUE: h.kind = OTHER; break;
        case 0xD3: h.kind = OBJECT; lengths = 2; break;
        case 0xD4: h.kind = LIST; lengths = 2; break;
        case 0xD5: h.kind = TEXT; lengths = 1; break;
        case 0xD6: h.kind = TEXT; lengths = 2; break;
        case 0xD7: h.kind = BYTES; lengths = 1; break;
        case 0xD8: h.kind = BYTES; lengths = 2; break;
        case TAG_DOUBLE: h.kind = NUMBER; h.n = 8; break;
        default: return h;
        }
    }
    if (end - p < lengths) {
        h.kind = DAMAGED;
        return h;
    }
    while (lengths-- > 0) h.n = (h.n << 8) | *p++;
    h.body = p;
    /* Every pair and item has at least one byte, so this holds for groups too. */
    if ((size_t)(end - p) < h.n) h.kind = DAMAGED;
    return h;
}

/* How many bytes a small number or a short text takes, its tag included, and 0 for the rest: those need read_head. Nearly
 * everything in a game's messages is one of these, and a PSP has a frame of 16 ms for all of them. */
static size_t short_size(unsigned int tag) {
    if (tag < 0x80) return 1;
    if (tag < 0xA0) return 1 + (tag & 0x1F);
    if (tag < 0xC0) return 2 + (tag & 3);
    return tag < 0xD0 ? 3 + (tag & 7) : 0;
}

const unsigned char *ludport_value_check(const unsigned char *p, const unsigned char *end, int depth) {
    head h = read_head(p, end);
    size_t i;
    if (h.kind == DAMAGED || depth > MAX_DEPTH) return NULL;
    if (h.kind != OBJECT && h.kind != LIST) return h.body + h.n;
    p = h.body;
    for (i = 0; i < h.n; i++) {
        size_t size;
        if (h.kind == OBJECT) {
            head key = read_head(p, end);
            if (key.kind != TEXT) return NULL;
            p = key.body + key.n;
        }
        size = p < end && depth < MAX_DEPTH ? short_size(*p) : 0;
        if (size > 0 && size <= (size_t)(end - p)) {
            p += size;
            continue;
        }
        p = ludport_value_check(p, end, depth + 1);
        if (!p) return NULL;
    }
    return p;
}

/* The first byte after the value at p, or end when it is damaged. Counts instead of calling itself. */
static const unsigned char *skip(const unsigned char *p, const unsigned char *end) {
    size_t todo = 1, size = p < end ? short_size(*p) : 0;
    if (size > 0 && size <= (size_t)(end - p)) return p + size;
    while (todo > 0) {
        head h = read_head(p, end);
        if (h.kind == DAMAGED) return end;
        todo--;
        if (h.kind == OBJECT) todo += 2 * h.n;
        else if (h.kind == LIST) todo += h.n;
        p = h.kind == OBJECT || h.kind == LIST ? h.body : h.body + h.n;
    }
    return p;
}

void ludport_put_value(ludport_values *v, const char *key, ludport_value value) {
    if (!value.p) {
        ludport_put_null(v, key);
        return;
    }
    if (begin(v, key)) put_all(v, value.p, (size_t)(skip(value.p, value.end) - value.p));
}

ludport_value ludport_get(ludport_value object, const char *key) {
    static const ludport_value none = {NULL, NULL};
    size_t length = strlen(key), i;
    head h = read_head(object.p, object.end);
    const unsigned char *p = h.body;
    if (h.kind != OBJECT) return none;
    for (i = 0; i < h.n; i++) {
        head k;
        if (p < object.end && (*p & 0xE0) == 0x80 && (size_t)(*p & 0x1F) < (size_t)(object.end - p)) { /* a short key */
            k.kind = TEXT;
            k.n = *p & 0x1F;
            k.body = p + 1;
        } else {
            k = read_head(p, object.end);
        }
        if (k.kind != TEXT) return none;
        p = k.body + k.n;
        if (k.n == length && (length == 0 || (k.body[0] == (unsigned char)key[0] && memcmp(k.body, key, length) == 0))) {
            ludport_value out;
            out.p = p < object.end ? p : NULL;
            out.end = object.end;
            return out;
        }
        p = skip(p, object.end);
    }
    return none;
}

int ludport_next(ludport_value value, ludport_cursor *at, char *key, size_t key_size, ludport_value *out) {
    head h = read_head(value.p, value.end);
    if (h.kind != OBJECT && h.kind != LIST) return 0;
    if (!at->p) {
        at->p = h.body;
        at->left = (unsigned)h.n;
    }
    if (at->left == 0) return 0;
    if (h.kind == OBJECT) {
        ludport_value name;
        head k = read_head(at->p, value.end);
        if (k.kind != TEXT) return 0;
        name.p = at->p;
        name.end = value.end;
        if (key) ludport_as_text(name, key, key_size);
        at->p = k.body + k.n;
    } else if (key && key_size > 0) {
        key[0] = '\0';
    }
    if (at->p >= value.end) return 0;
    out->p = at->p;
    out->end = value.end;
    at->p = skip(at->p, value.end);
    at->left--;
    return 1;
}

size_t ludport_count(ludport_value value) {
    head h = read_head(value.p, value.end);
    return h.kind == OBJECT || h.kind == LIST ? h.n : 0;
}

/* The parts of a number: digits / 10^scale. Returns 0 for a double, which is in *whole instead, -1 for no number. */
static int number_parts(ludport_value value, int *negative, uint64_t *digits, int *scale, double *whole) {
    head h = read_head(value.p, value.end);
    unsigned int tag;
    const unsigned char *p = h.body;
    size_t n = h.n;
    if (h.kind != NUMBER) return -1;
    tag = *value.p;
    *negative = 0;
    *scale = 0;
    *digits = 0;
    if (tag < 0x80) {
        *digits = tag;
        return 1;
    }
    if (tag < 0xC0) {
        *negative = (tag & 0x10) != 0;
        *scale = (int)((tag >> 2) & 3);
    } else if (tag < 0xD0) {
        *negative = (tag & 0x08) != 0;
        *scale = *p > 127 ? (int)*p - 256 : (int)*p;
        p++;
        n--;
    }
    while (n-- > 0) *digits = (*digits << 8) | *p++;
    if (tag == TAG_DOUBLE) {
        union {
            double d;
            uint64_t bits;
        } u;
        u.bits = *digits;
        *whole = u.d;
        return 0;
    }
    return 1;
}

int ludport_as_double(ludport_value value, double *out) {
    int negative, scale, kind;
    uint64_t digits;
    double x = 0, power = 1, step = 10;
    kind = number_parts(value, &negative, &digits, &scale, &x);
    if (kind < 0) return -1;
    if (kind > 0) {
        int n = scale < 0 ? -scale : scale;
        for (; n > 0; n >>= 1, step *= step)
            if (n & 1) power *= step;
        x = scale < 0 ? (double)digits * power : (double)digits / power;
        if (negative) x = -x;
    }
    if (!(x >= -DBL_MAX && x <= DBL_MAX)) return -1; /* infinity, or not a number at all */
    *out = x;
    return 0;
}

int ludport_as_float(ludport_value value, float *out) {
    static const float powers[] = {1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f, 100000.0f, 1000000.0f};
    int negative, scale, kind;
    uint64_t digits;
    double x;
    kind = number_parts(value, &negative, &digits, &scale, &x);
    if (kind < 0) return -1;
    if (kind > 0 && scale >= 0 && scale <= 6 && digits <= 0xFFFFFFFFu) {
        /* The usual case, without the doubles a PSP has to work out in software. */
        float f = (float)(uint32_t)digits / powers[scale];
        *out = negative ? -f : f;
        return 0;
    }
    /* 1e300 is a normal number in a browser and infinity in a float. */
    if (ludport_as_double(value, &x) != 0 || !(x >= -FLT_MAX && x <= FLT_MAX)) return -1;
    *out = (float)x;
    return 0;
}

int ludport_as_int(ludport_value value, long *out) {
    int negative, scale, kind;
    uint64_t digits;
    double x;
    kind = number_parts(value, &negative, &digits, &scale, &x);
    if (kind < 0) return -1;
    if (kind == 0) {
        if (!(x > -2147483649.0 && x < 2147483648.0)) return -1;
        *out = (long)x;
        return 0;
    }
    for (; scale > 0 && digits > 0; scale--) digits /= 10;
    for (; scale < 0 && digits > 0; scale++) {
        if (digits > (uint64_t)LONG_MAX) return -1;
        digits *= 10;
    }
    if (digits > (uint64_t)LONG_MAX) return -1;
    *out = negative ? -(long)digits : (long)digits;
    return 0;
}

int ludport_as_bool(ludport_value value, int *out) {
    if (!value.p || value.p >= value.end || (*value.p != TAG_TRUE && *value.p != TAG_FALSE)) return -1;
    *out = *value.p == TAG_TRUE;
    return 0;
}

int ludport_is_null(ludport_value value) { return value.p && value.p < value.end && *value.p == TAG_NULL; }

int ludport_as_text(ludport_value value, char *out, size_t out_size) {
    head h = read_head(value.p, value.end);
    size_t n = h.n;
    if (h.kind != TEXT || out_size == 0) return -1;
    if (n >= out_size) {
        n = out_size - 1;
        while (n > 0 && (h.body[n] & 0xC0) == 0x80) n--; /* never half a UTF-8 character */
    }
    memcpy(out, h.body, n);
    out[n] = '\0';
    return 0;
}

int ludport_as_bytes(ludport_value value, const void **bytes, size_t *n) {
    head h = read_head(value.p, value.end);
    if (h.kind != BYTES) return -1;
    *bytes = h.body;
    *n = h.n;
    return 0;
}

/* ---------- for your logs ---------- */

typedef struct {
    char *out;
    size_t size, n;
} text_out;

static void add(text_out *o, const char *text, size_t n) {
    size_t room = o->size - 1 - o->n;
    if (n > room) n = room;
    memcpy(o->out + o->n, text, n);
    o->n += n;
}

static void add_text(text_out *o, const unsigned char *p, size_t n) {
    add(o, "\"", 1);
    for (; n > 0; n--, p++) {
        char code[8];
        if (*p < 0x20) add(o, code, (size_t)snprintf(code, sizeof(code), "\\u%04x", *p));
        else {
            if (*p == '"' || *p == '\\') add(o, "\\", 1);
            add(o, (const char *)p, 1);
        }
    }
    add(o, "\"", 1);
}

static void add_value(text_out *o, ludport_value value) {
    head h = read_head(value.p, value.end), key;
    ludport_value item;
    char text[40];
    double x;
    size_t i;
    if (h.kind == TEXT) {
        add_text(o, h.body, h.n);
    } else if (h.kind == BYTES) {
        add(o, "<", 1);
        for (i = 0; i < h.n; i++) add(o, text, (size_t)snprintf(text, sizeof(text), "%02x", h.body[i]));
        add(o, ">", 1);
    } else if (ludport_as_double(value, &x) == 0) {
        add(o, text, (size_t)snprintf(text, sizeof(text), "%.10g", x));
    } else if (h.kind == OBJECT || h.kind == LIST) {
        item.p = h.body;
        item.end = value.end;
        add(o, h.kind == OBJECT ? "{" : "[", 1);
        for (i = 0; i < h.n && o->n + 1 < o->size; i++) {
            if (i > 0) add(o, ",", 1);
            if (h.kind == OBJECT) {
                key = read_head(item.p, item.end);
                if (key.kind != TEXT) return;
                add_text(o, key.body, key.n);
                add(o, ":", 1);
                item.p = key.body + key.n;
            }
            add_value(o, item);
            item.p = skip(item.p, item.end);
        }
        add(o, h.kind == OBJECT ? "}" : "]", 1);
    } else if (value.p && value.p < value.end && *value.p == TAG_TRUE) {
        add(o, "true", 4);
    } else if (value.p && value.p < value.end && *value.p == TAG_FALSE) {
        add(o, "false", 5);
    } else {
        add(o, "null", 4);
    }
}

const char *ludport_value_text(ludport_value value, char *out, size_t size) {
    text_out o;
    if (size == 0) return "";
    o.out = out;
    o.size = size;
    o.n = 0;
    add_value(&o, value);
    out[o.n] = '\0';
    return out;
}

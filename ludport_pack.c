#include "ludport_pack.h"

/* The bytes are the format version and then a stream of bits, highest bit of each value first. The last byte is filled up
 * with zeros. */

#define TWO_PI 6.28318530717958648f
#define MOST_STEPS 16777216.0f /* a float counts whole numbers exactly up to here */

static int bits_for(uint32_t range) {
    int bits = 0;
    while (range) {
        bits++;
        range >>= 1;
    }
    return bits;
}

/* ---------- writing ---------- */

static void put_byte(ludport_packer *p, uint32_t byte) {
    if (p->length >= p->size) p->bad = 1;
    if (!p->bad) p->out[p->length++] = (unsigned char)byte;
}

/* count: 0 to 32 */
static void put_bits(ludport_packer *p, uint32_t value, int count) {
    if (count > 16) {
        put_bits(p, value >> 16, count - 16);
        value &= 0xFFFFu;
        count = 16;
    }
    p->bits = (p->bits << count) | (value & ((1u << count) - 1u));
    p->bit_count += count;
    while (p->bit_count >= 8) {
        p->bit_count -= 8;
        put_byte(p, p->bits >> p->bit_count);
    }
    p->bits &= (1u << p->bit_count) - 1u;
}

void ludport_pack_start(ludport_packer *p, void *out, size_t size, int format) {
    p->out = (unsigned char *)out;
    p->size = size;
    p->length = 0;
    p->bits = 0;
    p->bit_count = 0;
    p->bad = format < 1 || format > 255;
    put_byte(p, (uint32_t)format);
}

void ludport_pack_int(ludport_packer *p, int32_t value, int32_t min, int32_t max) {
    if (min > max) {
        p->bad = 1;
        return;
    }
    if (value < min) value = min;
    if (value > max) value = max;
    put_bits(p, (uint32_t)value - (uint32_t)min, bits_for((uint32_t)max - (uint32_t)min));
}

/* The number of steps from min to max, or -1 when the three don't make sense. */
static int32_t steps_in(float min, float max, float step) {
    float steps;
    if (!(step > 0.0f) || !(max >= min)) return -1;
    steps = (max - min) / step + 0.5f;
    return steps < MOST_STEPS ? (int32_t)steps : -1;
}

void ludport_pack_fixed(ludport_packer *p, float value, float min, float max, float step) {
    int32_t steps = steps_in(min, max, step), at;
    if (steps < 0) {
        p->bad = 1;
        return;
    }
    if (!(value > min)) value = min; /* also for "not a number" */
    if (value > max) value = max;
    at = (int32_t)((value - min) / step + 0.5f);
    ludport_pack_int(p, at, 0, steps);
}

void ludport_pack_angle(ludport_packer *p, float radians, int bits) {
    float turns = radians * (1.0f / TWO_PI);
    if (bits < 1 || bits > 16) {
        p->bad = 1;
        return;
    }
    if (!(turns > -1e6f && turns < 1e6f)) turns = 0.0f;
    turns -= (float)(int32_t)turns;
    if (turns < 0.0f) turns += 1.0f;
    put_bits(p, (uint32_t)(turns * (float)(1 << bits) + 0.5f), bits); /* a full turn wraps to 0 */
}

void ludport_pack_flag(ludport_packer *p, int on) { put_bits(p, on ? 1u : 0u, 1); }

void ludport_pack_flags(ludport_packer *p, uint32_t flags, int count) {
    if (count < 1 || count > 32) p->bad = 1;
    else put_bits(p, flags, count);
}

void ludport_pack_text(ludport_packer *p, const char *text, int max_bytes) {
    int length = 0, i;
    if (max_bytes < 1 || max_bytes > 63) {
        p->bad = 1;
        return;
    }
    while (text && text[length] && length < max_bytes) length++;
    if (text && text[length]) /* cut: not inside a character */
        while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80) length--;
    ludport_pack_int(p, length, 0, max_bytes);
    for (i = 0; i < length; i++) put_bits(p, (unsigned char)text[i], 8);
}

int ludport_pack_end(ludport_packer *p) {
    if (p->bit_count > 0) put_bits(p, 0, 8 - p->bit_count);
    return p->bad ? -1 : (int)p->length;
}

/* ---------- reading ---------- */

static uint32_t get_bits(ludport_unpacker *u, int count) {
    uint32_t high = 0, value;
    if (count > 16) {
        high = get_bits(u, count - 16) << 16;
        count = 16;
    }
    while (!u->bad && u->bit_count < count) {
        if (u->at == u->end) {
            u->bad = 1;
            break;
        }
        u->bits = (u->bits << 8) | *u->at++;
        u->bit_count += 8;
    }
    if (u->bad) return 0;
    u->bit_count -= count;
    value = u->bits >> u->bit_count;
    u->bits &= (1u << u->bit_count) - 1u;
    return high | value;
}

int ludport_unpack_start(ludport_unpacker *u, ludport_value value, int format) {
    const void *bytes;
    size_t n;
    int theirs;
    u->at = u->end = NULL;
    u->bits = 0;
    u->bit_count = 0;
    u->bad = 1;
    if (ludport_as_bytes(value, &bytes, &n) != 0 || n == 0) return LUDPORT_UNPACK_BAD;
    theirs = *(const unsigned char *)bytes;
    if (theirs == 0) return LUDPORT_UNPACK_BAD;
    if (theirs != format) return theirs < format ? LUDPORT_UNPACK_OLDER : LUDPORT_UNPACK_NEWER;
    u->at = (const unsigned char *)bytes + 1;
    u->end = (const unsigned char *)bytes + n;
    u->bad = 0;
    return LUDPORT_UNPACK_OK;
}

int32_t ludport_unpack_int(ludport_unpacker *u, int32_t min, int32_t max) {
    uint32_t range, value;
    if (min > max) {
        u->bad = 1;
        return min;
    }
    range = (uint32_t)max - (uint32_t)min;
    value = get_bits(u, bits_for(range));
    if (value > range) u->bad = 1;
    if (u->bad) return min;
    return (int32_t)((int64_t)min + (int64_t)value);
}

float ludport_unpack_fixed(ludport_unpacker *u, float min, float max, float step) {
    int32_t steps = steps_in(min, max, step), at;
    float value;
    if (steps < 0) {
        u->bad = 1;
        return min;
    }
    at = ludport_unpack_int(u, 0, steps);
    value = min + (float)at * step;
    return value > max ? max : value;
}

float ludport_unpack_angle(ludport_unpacker *u, int bits) {
    int32_t at;
    if (bits < 1 || bits > 16) {
        u->bad = 1;
        return 0.0f;
    }
    at = (int32_t)get_bits(u, bits);
    if (at > 1 << (bits - 1)) at -= 1 << bits;
    return (float)at * (TWO_PI / (float)(1 << bits));
}

int ludport_unpack_flag(ludport_unpacker *u) { return (int)get_bits(u, 1); }

uint32_t ludport_unpack_flags(ludport_unpacker *u, int count) {
    if (count < 1 || count > 32) u->bad = 1;
    return u->bad ? 0 : get_bits(u, count);
}

/* Bytes in the UTF-8 character at p, which has `left` bytes. 0: not a valid character. */
static int utf8_length(const unsigned char *p, int left) {
    int more, i;
    uint32_t code;
    if (p[0] < 0x80) return p[0] >= 0x20 && p[0] != 0x7F;
    if (p[0] >= 0xC2 && p[0] <= 0xDF) more = 1;
    else if ((p[0] & 0xF0) == 0xE0) more = 2;
    else if (p[0] >= 0xF0 && p[0] <= 0xF4) more = 3;
    else return 0;
    if (left <= more) return 0;
    code = p[0] & (0x3Fu >> more);
    for (i = 1; i <= more; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        code = (code << 6) | (p[i] & 0x3Fu);
    }
    if (more == 2 && (code < 0x800 || (code >= 0xD800 && code <= 0xDFFF))) return 0;
    if (more == 3 && (code < 0x10000 || code > 0x10FFFF)) return 0;
    return more + 1;
}

void ludport_unpack_text(ludport_unpacker *u, char *out, size_t size, int max_bytes) {
    unsigned char bytes[64];
    int length, i, j;
    size_t to = 0;
    if (size > 0) out[0] = '\0';
    if (max_bytes < 1 || max_bytes > 63) {
        u->bad = 1;
        return;
    }
    length = ludport_unpack_int(u, 0, max_bytes);
    for (i = 0; i < length; i++) bytes[i] = (unsigned char)get_bits(u, 8);
    if (u->bad || size == 0) return;
    for (i = 0; i < length;) {
        int n = utf8_length(bytes + i, length - i);
        if (to + (size_t)(n ? n : 1) >= size) break;
        if (n == 0) { /* damaged, or a control character */
            out[to++] = '?';
            i++;
        } else {
            for (j = 0; j < n; j++) out[to++] = (char)bytes[i++];
        }
    }
    out[to] = '\0';
}

int ludport_unpack_end(ludport_unpacker *u) {
    if (u->bad || u->bit_count >= 8 || u->bits != 0 || u->at != u->end) {
        u->bad = 1;
        return LUDPORT_UNPACK_BAD;
    }
    return LUDPORT_UNPACK_OK;
}

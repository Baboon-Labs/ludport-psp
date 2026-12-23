#include "ludport_json.h"

#include <stdlib.h>
#include <string.h>

static const char *ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *skip_string(const char *p) {
    if (*p != '"') return NULL;
    for (p++; *p; p++) {
        if (*p == '\\') {
            if (!p[1]) return NULL;
            p++;
        } else if (*p == '"') {
            return p + 1;
        }
    }
    return NULL;
}

const char *ludport_json_skip(const char *p) {
    int depth = 0;
    p = ws(p);
    if (!p || !*p) return NULL;
    do {
        p = ws(p);
        switch (*p) {
        case '"':
            p = skip_string(p);
            if (!p) return NULL;
            break;
        case '{':
        case '[':
            depth++;
            p++;
            break;
        case '}':
        case ']':
            if (depth == 0) return NULL;
            depth--;
            p++;
            break;
        case ',':
        case ':':
            if (depth == 0) return NULL;
            p++;
            break;
        case '\0':
            return NULL;
        default: /* number, true, false, null */
            if (!strchr("-0123456789tfn", *p)) return NULL;
            while (*p && !strchr(",:]} \t\r\n", *p)) p++;
            break;
        }
    } while (depth > 0);
    return p;
}

int ludport_json_next(const char *obj, const char **cursor, char *key, size_t key_len, const char **value) {
    const char *p;
    if (!obj || !cursor) return 0;
    if (*cursor == NULL) {
        p = ws(obj);
        if (*p != '{') return 0;
        p = ws(p + 1);
    } else {
        p = ws(*cursor);
        if (*p != ',') return 0;
        p = ws(p + 1);
    }
    if (*p != '"') return 0;
    if (ludport_json_as_string(p, key, key_len) != 0) return 0;
    p = skip_string(p);
    p = ws(p);
    if (!p || *p != ':') return 0;
    p = ws(p + 1);
    if (value) *value = p;
    p = ludport_json_skip(p);
    if (!p) return 0;
    *cursor = p;
    return 1;
}

const char *ludport_json_get(const char *obj, const char *key) {
    const char *cursor = NULL, *value;
    char k[64];
    while (ludport_json_next(obj, &cursor, k, sizeof(k), &value))
        if (strcmp(k, key) == 0) return value;
    return NULL;
}

int ludport_json_as_number(const char *value, double *out) {
    char *end;
    double d;
    value = ws(value);
    if (!value || !strchr("-0123456789", *value) || *value == '\0') return -1;
    d = strtod(value, &end);
    if (end == value) return -1;
    *out = d;
    return 0;
}

static int hex(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

int ludport_json_as_string(const char *value, char *out, size_t out_len) {
    size_t o = 0;
    const char *p = ws(value);
    if (!p || *p != '"' || out_len == 0) return -1;
    for (p++; *p && *p != '"'; p++) {
        char ch = *p;
        if (ch == '\\') {
            p++;
            switch (*p) {
            case 'n': ch = '\n'; break;
            case 't': ch = '\t'; break;
            case 'r': ch = '\r'; break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'u': {
                int i, cp = 0;
                for (i = 1; i <= 4; i++) {
                    int h = hex(p[i]);
                    if (h < 0) return -1;
                    cp = cp * 16 + h;
                }
                p += 4;
                ch = cp < 0x80 ? (char)cp : '?';
                break;
            }
            case '\0': return -1;
            default: ch = *p; /* \" \\ \/ */
            }
        }
        if (o + 1 < out_len) out[o++] = ch;
    }
    out[o] = '\0';
    return *p == '"' ? 0 : -1;
}

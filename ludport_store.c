/* Ludport C client (see LICENSE): safe small-file records for credentials and unfinished work. See ludport_store.h. */
#include "ludport_store.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#if defined(_PSP) || defined(__psp__)
#include <pspiofilemgr.h>
#define store_mkdir(path) sceIoMkdir(path, 0777)
#else
#include <sys/stat.h>
#include <sys/types.h>
#define store_mkdir(path) mkdir((path), 0777)
#endif

#define PATH_MAX_LEN 280
#define RECORD_MAX 512

static void make_path(char *out, size_t n, const char *path, const char *suffix) {
    snprintf(out, n, "%s%s", path, suffix);
}

static void copy_str(char *out, size_t n, const char *s) {
    size_t i = 0;
    if (!out || n == 0) return;
    for (; s && s[i] && i + 1 < n; i++) out[i] = s[i];
    out[i] = '\0';
}

/* Reads the whole file into out (NUL-terminated). FOUND, NONE (absent), CORRUPT (not a regular small file) or
 * UNAVAILABLE (could not be opened or read). */
static int read_file(const char *path, char *out, size_t out_size) {
    FILE *f;
    size_t n;
    int c;
    if (!path || !*path || out_size < 2) return LUDPORT_STORE_UNAVAILABLE;
    f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? LUDPORT_STORE_NONE : LUDPORT_STORE_UNAVAILABLE;
    n = fread(out, 1, out_size - 1, f);
    if (ferror(f)) {
        fclose(f);
        return LUDPORT_STORE_UNAVAILABLE;
    }
    c = fgetc(f); /* anything past the buffer means the file is not one of ours */
    if (fclose(f) != 0) return LUDPORT_STORE_UNAVAILABLE;
    if (c != EOF) {
        out[0] = '\0';
        return LUDPORT_STORE_CORRUPT;
    }
    out[n] = '\0';
    if (memchr(out, '\0', n) != NULL) {
        out[0] = '\0';
        return LUDPORT_STORE_CORRUPT; /* binary data, not a text record */
    }
    return LUDPORT_STORE_FOUND;
}

static void trim_eol(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = '\0';
}

static int exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return errno != ENOENT && errno != ENOTDIR; /* ENOTDIR: a parent is a file, so nothing is there */
    fclose(f);
    return 1;
}

/* Writes content to path.tmp, reads it back and compares, swaps it in keeping path.bak, then verifies path. */
static int write_record(const char *path, const char *content) {
    char tmp[PATH_MAX_LEN], bak[PATH_MAX_LEN], back[RECORD_MAX];
    FILE *f;
    size_t len = strlen(content), got;
    if (!path || !*path || strlen(path) + 8 >= PATH_MAX_LEN || len + 1 > sizeof(back)) return LUDPORT_STORE_UNAVAILABLE;
    make_path(tmp, sizeof(tmp), path, ".tmp");
    make_path(bak, sizeof(bak), path, ".bak");
    f = fopen(tmp, "wb");
    if (!f) return LUDPORT_STORE_UNAVAILABLE;
    got = fwrite(content, 1, len, f);
    if (fflush(f) != 0) got = 0;
    if (fclose(f) != 0) got = 0; /* always closed, also when the card is full */
    if (got != len) {
        remove(tmp);
        return LUDPORT_STORE_UNAVAILABLE;
    }
    /* Verified before the old record is touched: a short or misdirected write changes nothing. */
    if (read_file(tmp, back, sizeof(back)) != LUDPORT_STORE_FOUND || strcmp(back, content) != 0) {
        remove(tmp);
        return LUDPORT_STORE_CORRUPT;
    }
    remove(bak);
    if (exists(path) && rename(path, bak) != 0) {
        remove(tmp);
        return LUDPORT_STORE_UNAVAILABLE;
    }
    if (rename(tmp, path) != 0) {
        /* Put the old record back if the swap failed halfway. */
        if (exists(bak)) rename(bak, path);
        remove(tmp);
        return LUDPORT_STORE_UNAVAILABLE;
    }
    /* Verified again in place: callers may rely on it being stored. */
    if (read_file(path, back, sizeof(back)) != LUDPORT_STORE_FOUND || strcmp(back, content) != 0) {
        remove(path);
        if (exists(bak) && rename(bak, path) == 0) return LUDPORT_STORE_CORRUPT;
        return LUDPORT_STORE_UNAVAILABLE;
    }
    remove(bak);
    return 0;
}

/* Parses a "ludport-player 1" record. FOUND, NONE (another game's), CORRUPT or UNAVAILABLE (file read error). */
static int parse_player(const char *path, const char *public_key, char *id, size_t id_len, char *secret,
                        size_t secret_len) {
    char text[RECORD_MAX], line[RECORD_MAX], key[160] = "", got_id[200] = "", got_secret[200] = "";
    int r, first = 1;
    char *p, *eol;
    r = read_file(path, text, sizeof(text));
    if (r != LUDPORT_STORE_FOUND) return r;
    p = text;
    while (*p) {
        eol = strchr(p, '\n');
        if (eol) *eol = '\0';
        snprintf(line, sizeof(line), "%s", p);
        trim_eol(line);
        if (first) {
            if (strncmp(line, "ludport-player 1", 16) != 0) return LUDPORT_STORE_CORRUPT; /* not a Ludport record */
            first = 0;
        } else if (strncmp(line, "key=", 4) == 0) {
            copy_str(key, sizeof(key), line + 4);
        } else if (strncmp(line, "player=", 7) == 0) {
            copy_str(got_id, sizeof(got_id), line + 7);
        } else if (strncmp(line, "secret=", 7) == 0) {
            copy_str(got_secret, sizeof(got_secret), line + 7);
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (first) return LUDPORT_STORE_CORRUPT; /* empty file */
    if (key[0] && public_key && strcmp(key, public_key) != 0) return LUDPORT_STORE_NONE; /* another game: leave it */
    if (!got_id[0] || !got_secret[0] || strlen(got_id) + 1 > id_len || strlen(got_secret) + 1 > secret_len)
        return LUDPORT_STORE_CORRUPT;
    memcpy(id, got_id, strlen(got_id) + 1);
    memcpy(secret, got_secret, strlen(got_secret) + 1);
    return LUDPORT_STORE_FOUND;
}

/* Makes src the main record (when the main one is missing or damaged) and checks it reads back. */
static void promote(const char *src, const char *path) {
    char text[RECORD_MAX];
    if (read_file(src, text, sizeof(text)) != LUDPORT_STORE_FOUND) return;
    remove(path);
    if (rename(src, path) == 0 && read_file(path, text, sizeof(text)) == LUDPORT_STORE_FOUND) remove(src);
}

int ludport_store_read_player(const char *path, const char *public_key, char *id, size_t id_len, char *secret,
                              size_t secret_len) {
    char tmp[PATH_MAX_LEN], bak[PATH_MAX_LEN];
    int r;
    if (id && id_len) id[0] = '\0';
    if (secret && secret_len) secret[0] = '\0';
    if (!path || !*path || !id || !secret) return LUDPORT_STORE_NONE;
    r = parse_player(path, public_key, id, id_len, secret, secret_len);
    if (r == LUDPORT_STORE_FOUND || r == LUDPORT_STORE_UNAVAILABLE) return r;
    if (r == LUDPORT_STORE_NONE && exists(path)) return r; /* another game's player: finishing our own write would delete it */
    if (strlen(path) + 8 >= PATH_MAX_LEN) return r;
    make_path(tmp, sizeof(tmp), path, ".tmp");
    make_path(bak, sizeof(bak), path, ".bak");
    if (r == LUDPORT_STORE_NONE) {
        /* No main record: finish a write that was interrupted between the two renames. */
        if (parse_player(tmp, public_key, id, id_len, secret, secret_len) == LUDPORT_STORE_FOUND) {
            promote(tmp, path);
            return LUDPORT_STORE_FOUND;
        }
        if (parse_player(bak, public_key, id, id_len, secret, secret_len) == LUDPORT_STORE_FOUND) {
            promote(bak, path);
            return LUDPORT_STORE_FOUND;
        }
        return LUDPORT_STORE_NONE;
    }
    /* The main record is damaged: bring back the previous working one if a good copy survived. */
    if (parse_player(bak, public_key, id, id_len, secret, secret_len) == LUDPORT_STORE_FOUND) {
        promote(bak, path);
        return LUDPORT_STORE_FOUND;
    }
    if (parse_player(tmp, public_key, id, id_len, secret, secret_len) == LUDPORT_STORE_FOUND) {
        promote(tmp, path);
        return LUDPORT_STORE_FOUND;
    }
    id[0] = '\0';
    secret[0] = '\0';
    return LUDPORT_STORE_CORRUPT;
}

/* The key recorded in an existing player file: 1 with it in key ("" when none), 0 when absent/damaged/not a record. */
static int existing_key(const char *path, char *key, size_t key_len) {
    char text[RECORD_MAX], line[RECORD_MAX];
    char *p, *eol;
    int first = 1;
    key[0] = '\0';
    if (read_file(path, text, sizeof(text)) != LUDPORT_STORE_FOUND) return 0;
    p = text;
    while (*p) {
        eol = strchr(p, '\n');
        if (eol) *eol = '\0';
        snprintf(line, sizeof(line), "%s", p);
        trim_eol(line);
        if (first) {
            if (strncmp(line, "ludport-player 1", 16) != 0) return 0;
            first = 0;
        } else if (strncmp(line, "key=", 4) == 0) {
            copy_str(key, key_len, line + 4);
            return 1;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return first ? 0 : 1; /* a valid header but no key line: key stays "" */
}

int ludport_store_write_player(const char *path, const char *public_key, const char *id, const char *secret) {
    char content[RECORD_MAX], old_key[160];
    int n;
    if (!path || !*path || !public_key || !id || !secret) return LUDPORT_STORE_UNAVAILABLE;
    if (existing_key(path, old_key, sizeof(old_key)) && strcmp(old_key, public_key) != 0)
        return LUDPORT_STORE_OTHER_GAME; /* never overwrite another game's player */
    n = snprintf(content, sizeof(content), "ludport-player 1\nkey=%s\nplayer=%s\nsecret=%s\n", public_key, id, secret);
    if (n < 0 || (size_t)n >= sizeof(content)) return LUDPORT_STORE_UNAVAILABLE;
    return write_record(path, content);
}

/* 64-bit FNV-1a of the public key as 16 lower-case hex digits (safe on case-insensitive FAT). */
static void game_file_name(const char *public_key, char *out, size_t out_size) {
    static const char hexd[] = "0123456789abcdef";
    unsigned long long h = 0xcbf29ce484222325ULL;
    char hbuf[17];
    int i;
    const char *s;
    for (s = public_key; s && *s; s++) {
        h ^= (unsigned char)*s;
        h *= 0x100000001b3ULL;
    }
    for (i = 15; i >= 0; i--) {
        hbuf[i] = hexd[h & 15];
        h >>= 4;
    }
    hbuf[16] = '\0';
    snprintf(out, out_size, "player-%s.txt", hbuf);
}

static int any_of(const char *path, int with_leftovers) {
    char p[PATH_MAX_LEN];
    if (exists(path)) return 1;
    if (!with_leftovers || strlen(path) + 8 >= PATH_MAX_LEN) return 0;
    make_path(p, sizeof(p), path, ".tmp");
    if (exists(p)) return 1;
    make_path(p, sizeof(p), path, ".bak");
    return exists(p);
}

int ludport_store_player_for_game(const char *dir, const char *public_key, const char *legacy_file, char *out,
                                  size_t out_size) {
    char name[40], target[PATH_MAX_LEN], legacy_id[200], legacy_secret[200], moved[PATH_MAX_LEN];
    int legacy_ok, w;
    if (!dir || !*dir || !public_key || !*public_key || !out || out_size == 0) return -1;
    game_file_name(public_key, name, sizeof(name));
    if (snprintf(target, sizeof(target), "%s/%s", dir, name) < 0 || strlen(dir) + strlen(name) + 2 >= sizeof(target))
        return -1;
    store_mkdir(dir); /* EEXIST or a read-only card is fine here: the reads and writes report the truth */
    legacy_ok = legacy_file && *legacy_file &&
                ludport_store_read_player(legacy_file, public_key, legacy_id, sizeof(legacy_id), legacy_secret,
                                          sizeof(legacy_secret)) == LUDPORT_STORE_FOUND;
    if (!any_of(target, 1) && legacy_ok) {
        w = ludport_store_write_player(target, public_key, legacy_id, legacy_secret);
        if (w == 0) {
            /* Retire the old file so it can never migrate back over a newer player later on. */
            if (snprintf(moved, sizeof(moved), "%s.migrated", legacy_file) > 0 && strlen(legacy_file) + 10 < sizeof(moved))
                rename(legacy_file, moved);
        } else if (w == LUDPORT_STORE_OTHER_GAME || w < 0) {
            /* The shared directory is not usable for this game right now: keep the working legacy file. */
            if (strlen(legacy_file) + 1 > out_size) return -1;
            copy_str(out, out_size, legacy_file);
            return 0;
        }
    }
    if (strlen(target) + 1 > out_size) return -1;
    copy_str(out, out_size, target);
    return 0;
}

int ludport_store_read_text(const char *path, const char *header, char *out, size_t out_size) {
    char text[RECORD_MAX];
    size_t hlen = strlen(header);
    int r;
    if (out && out_size) out[0] = '\0';
    if (!path || !*path || !header || !out) return LUDPORT_STORE_UNAVAILABLE;
    r = read_file(path, text, sizeof(text));
    if (r != LUDPORT_STORE_FOUND) return r;
    if (strncmp(text, header, hlen) != 0 || (text[hlen] != '\n' && text[hlen] != '\0')) return LUDPORT_STORE_CORRUPT;
    if (text[hlen] == '\0') {
        out[0] = '\0';
        return LUDPORT_STORE_FOUND;
    }
    if (strlen(text + hlen + 1) + 1 > out_size) {
        out[0] = '\0';
        return LUDPORT_STORE_CORRUPT;
    }
    strcpy(out, text + hlen + 1);
    return LUDPORT_STORE_FOUND;
}

int ludport_store_write_text(const char *path, const char *header, const char *body) {
    char content[RECORD_MAX];
    int n;
    if (!path || !*path || !header || !body) return LUDPORT_STORE_UNAVAILABLE;
    n = snprintf(content, sizeof(content), "%s\n%s\n", header, body);
    if (n < 0 || (size_t)n >= sizeof(content)) return LUDPORT_STORE_UNAVAILABLE;
    return write_record(path, content);
}

int ludport_store_set_aside(const char *path) {
    static const char *const suffixes[] = {"", ".tmp", ".bak"}; /* the last two only when a write was interrupted */
    char from[PATH_MAX_LEN], old[PATH_MAX_LEN];
    int i, moved = 0;
    if (!path || !*path || strlen(path) + 8 >= PATH_MAX_LEN) return -1;
    make_path(old, sizeof(old), path, ".old");
    for (i = 0; i < 3; i++) {
        make_path(from, sizeof(from), path, suffixes[i]);
        if (!exists(from)) continue;
        if (moved) {
            remove(from); /* or the next read would bring that player back */
            continue;
        }
        remove(old);
        if (rename(from, old) != 0) return -1;
        moved = 1;
    }
    return moved ? 0 : -1;
}

int ludport_store_remove(const char *path) {
    char side[PATH_MAX_LEN];
    if (!path || !*path) return -1;
    remove(path);
    make_path(side, sizeof(side), path, ".tmp");
    remove(side);
    make_path(side, sizeof(side), path, ".bak");
    remove(side);
    return exists(path) ? -1 : 0;
}

/*
 * Ludport C client (see LICENSE): tiny JSON helpers for what ludport_data.h gives you: saved data and leaderboards. Messages in a
 * room have no JSON; read those with ludport_values.h. No allocation.
 *
 *   double level;
 *   if (ludport_json_as_number(ludport_json_get(saved, "level"), &level) == 0) start_at((int)level);
 */
#ifndef LUDPORT_JSON_H
#define LUDPORT_JSON_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns a pointer just past the JSON value at p (leading whitespace allowed), or NULL if it is malformed. */
const char *ludport_json_skip(const char *p);
/* Returns the value of "key" among the direct members of the object at obj, or NULL. obj may be NULL. */
const char *ludport_json_get(const char *obj, const char *key);
/* Iterates the direct members of the object at obj. Set *cursor to NULL first. Returns 1 per member, 0 at the end. */
int ludport_json_next(const char *obj, const char **cursor, char *key, size_t key_len, const char **value);
/* Reads a number. Returns 0 on success, -1 if value is NULL or not a number. */
int ludport_json_as_number(const char *value, double *out);
/* Copies a string, decoding escapes (non-ASCII \u escapes become '?'). Returns 0 on success. */
int ludport_json_as_string(const char *value, char *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif

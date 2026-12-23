/*
 * Ludport C client (see LICENSE): small plain files that keep credentials and unfinished work on the device (Memory Stick).
 *
 * Used by the secure connection (the player file) and by ludport_data.h (player credentials, the replaced player and
 * the pending redemption). Writes never leave a half-written file: the record goes to "<path>.tmp", is read back and
 * compared, the old file moves to "<path>.bak", the new one takes its place and is read back again. A power cut or
 * full disk leaves either the old record or the new one; reading repairs an interrupted swap.
 *
 * There is no encryption and no tamper protection here: on a PSP the Memory Stick is plain FAT storage that any
 * homebrew or card reader can read and copy. See DATA.md ("What the storage protects and what it does not").
 */
#ifndef LUDPORT_STORE_H
#define LUDPORT_STORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUDPORT_STORE_FOUND 1
#define LUDPORT_STORE_NONE 0
#define LUDPORT_STORE_CORRUPT (-1)     /* the file exists but is damaged or not a Ludport record for this game */
#define LUDPORT_STORE_UNAVAILABLE (-2) /* the storage could not be read at all (not mounted, busy, I/O error) */
#define LUDPORT_STORE_OTHER_GAME (-3)  /* the file holds a valid player for a different game and was left untouched */

/* Reads a saved player ("ludport-player 1": key, player, secret) for public_key from path. FOUND, NONE, CORRUPT or
 * UNAVAILABLE. A file for another game counts as NONE and is left untouched. An interrupted write is finished from
 * the verified .tmp or .bak copy when the main file is missing or damaged. */
int ludport_store_read_player(const char *path, const char *public_key, char *id, size_t id_len, char *secret,
                              size_t secret_len);

/* Writes the player record verified and atomically (see above). 0 on success; on failure the previous file stays in
 * place and the return is LUDPORT_STORE_UNAVAILABLE (or CORRUPT when a read-back did not match), negative. A file
 * that already holds a valid player record for another game is never overwritten: LUDPORT_STORE_OTHER_GAME. */
int ludport_store_write_player(const char *path, const char *public_key, const char *id, const char *secret);

/* Picks the player file for a game inside a directory of shared app data (on a PSP: "ms0:/PSP/GAME/ludport", the
 * same on every card and for every Ludport app on it, so two apps of the same game share one player):
 *   "<dir>/player-<16 hex>.txt", the hex being a 64-bit FNV-1a hash of the public key.
 * The hash (not the key) keeps the name short and safe on the Memory Stick's case-insensitive FAT; the record
 * inside still carries the full key, so unrelated games never read or overwrite each other's credentials.
 * Migration: when that file does not exist yet and legacy_file holds a player record for public_key, it is copied
 * there (verified write) and legacy_file is renamed to "<legacy_file>.migrated" (kept, just not read again); if
 * the copy cannot be written the legacy file keeps being used. A legacy file for another game is ignored.
 * The directory is created when missing (its parent must exist). Returns 0 and the chosen path in out; -1 when the
 * arguments are bad or out is too small. */
int ludport_store_player_for_game(const char *dir, const char *public_key, const char *legacy_file, char *out,
                                  size_t out_size);

/* Reads a small text record (first line must be header). FOUND (body copied to out, NUL-terminated), NONE, CORRUPT
 * (wrong header, not text, too big for out) or UNAVAILABLE. */
int ludport_store_read_text(const char *path, const char *header, char *out, size_t out_size);

/* Writes header + "\n" + body verified and atomically, like the player record. 0 on success, negative on failure. */
int ludport_store_write_text(const char *path, const char *header, const char *body);

/* Renames path to "<path>.old", replacing an older one, and removes its .tmp and .bak leftovers, so nothing is read from
 * path any more. Returns 0 when it did, -1 when there was nothing to rename or it failed. */
int ludport_store_set_aside(const char *path);

/* Removes path (also its .tmp and .bak leftovers). Returns 0 when the file is gone. */
int ludport_store_remove(const char *path);

#ifdef __cplusplus
}
#endif

#endif

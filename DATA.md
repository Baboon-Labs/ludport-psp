# Saved data and player identity on PSP (C, `ludport_data.h`)

`ludport_data.h` adds Ludport's saved game data and player codes to the C library: private player progress, the
creator's game configuration and moving a player between devices. It is the same feature as `client.data` /
`client.identity` in the JS library and `data` / `identity` in the Swift and Android libraries (ADR 0042, ADR 0043; the Ludport saved-data design document). Everything runs over the library's secure connection
([SECURE.md](SECURE.md)): HTTPS with TLS 1.3, strict certificate and date checks, no plaintext path of any kind.
Plaintext TCP guests (`ludport_connect`) keep working exactly as before and have no identity or saves.

`ludport_data.c` + `ludport_store.c` are separate objects in `libludport_secure.a`: a game that never calls
`ludport_data_*` links none of it (the archive members are only pulled in when referenced).

## Quick start

```c
#include "ludport_data.h"
#include "ludport_json.h"
#include "ludport_secure.h" /* also gives HTTPS and the API roots */
#include "ludport_store.h"  /* ludport_store_player_for_game */

static ludport_data d;           /* about 1.4 KB: keep it static or global, not on the PSP stack */
static char work[4096];          /* one request/answer: ~4 KB for small saves, 20 KB for 16 KB values */
static char value[512], next[512], player_path[128];

static int add_level(const char *current_json, char *next_json, size_t next_size, void *user) {
    double level = 0;
    const char *v = current_json ? ludport_json_get(current_json, "level") : NULL; /* NULL: first launch */
    if (v) ludport_json_as_number(v, &level);
    snprintf(next_json, next_size, "{\"level\":%d,\"best\":%d}", (int)level + 1, (int)level * 100);
    return 0; /* save it; return non-zero to stop without saving */
}

void load_and_save_progress(void) {
    ludport_data_options o;
    ludport_saved saved;
    int rc;
    ludport_data_options_init(&o);
    o.public_key = "pk_YOUR_GAME_PUBLIC_KEY";
    /* One shared player per game on the Memory Stick; see "Player file" below. */
    ludport_store_player_for_game("ms0:/PSP/GAME/ludport", o.public_key, "ludport_player.txt", player_path, sizeof(player_path));
    o.player_file = player_path;            /* same file ludport_secure_connect uses */
    o.work = work;
    o.work_size = sizeof(work);
    ludport_data_init(&d, &o);              /* no I/O yet: the player is loaded on the first call */

    /* Title screen: load progress. Show "Loading...". */
    rc = ludport_data_get(&d, "progress", &saved, value, sizeof(value));
    if (rc == LUDPORT_DATA_MISSING) { /* new player: start defaults */ }
    else if (rc != LUDPORT_DATA_OK) { /* show ludport_data_error_message/fix; keep playing without saving */ }
    else use_progress(value, saved.version, saved.can_undo);

    /* Milestone: level finished. update() reads, applies your change and saves; on a conflict it reads again. */
    rc = ludport_data_update(&d, "progress", add_level, NULL, value, sizeof(value), next, sizeof(next), &saved);
    if (rc == LUDPORT_DATA_OK) show_saved(saved.version, saved.can_undo);
    else show_error(ludport_data_error_message(&d), ludport_data_error_fix(&d));
}
```

## The calls

| Call | What it does |
| --- | --- |
| `ludport_data_init(&d, &o)` | Copies the options (`public_key`, `host`, `player_file` are copied; `ca_pem` and the work buffer stay the caller's). No I/O |
| `ludport_data_ready(&d)` | Loads the saved player or registers one now (a "Loading..." screen); 0 or an error |
| `ludport_data_player_id(&d)` | This device's player id (`p_...`), or `""` |
| `ludport_data_get(&d, key, &saved, value, size)` | A saved value; `LUDPORT_DATA_MISSING` when none; `saved.version`, `bytes`, `can_undo`, `updated_at` |
| `ludport_data_update(&d, key, change, user, value, value_size, next, next_size, &saved)` | Read-change-save with conflict retries; the saved value text ends in `next`; `saved.can_undo` is 0 when central kept no undo copy (`undoKept:false`) |
| `ludport_data_set(&d, key, value_json, version, &w)` | Save in place of a known version (0 for a new key); `SAVED_DATA_VERSION_CONFLICT` + `ludport_data_error_current_version()` |
| `ludport_data_undo(&d, key, version, &w)` | Swap with the previous version (once: undo again to return) |
| `ludport_data_delete(&d, key, version, &deleted)` | Delete key and its previous version; `deleted = 0` when already gone (so a retry is safe) |
| `ludport_data_delete_all(&d, &count)` | Delete everything this player saved. **Not retried** after a lost answer (see below) |
| `ludport_data_list(&d, out_json, out_size)` | All of this player's entries as JSON (`{"entries":[...]}`) |
| `ludport_data_game_get` / `ludport_data_game_list` | The creator's public game configuration (no player needed) |
| `ludport_data_move_code(&d, code, size, expires, expires_size)` | 8-symbol code (`ABCD-EFGH`) for a new device, 15 minutes, single use |
| `ludport_data_recovery_code(&d, code, size)` | A new 12-symbol recovery code, shown once; `ludport_data_confirm_recovery_code(&d, code)` makes it the active one |
| `ludport_data_redeem(&d, code, &redeemed)` | Makes this device the code's player; a recovery code returns `redeemed.recovery_code` (the new one, shown once) |
| `ludport_data_resume(&d, code, size)` | Finishes a recovery that stopped after the new player was stored; 1 when it completed, 0 when nothing was waiting |
| `ludport_data_devices(&d, out_json, out_size)` / `ludport_data_revoke_device(&d, id)` | List devices (`{"devices":[...],"hasRecoveryCode":bool}`) and remove one (removing this device forgets the player here) |
| `ludport_data_error_code/_message/_fix/_current_version/_limit/_retry_after` | The last error, ready to show; `code` is a stable string (`SAVED_DATA_VERSION_CONFLICT`, `SAVED_DATA_LIMIT_REACHED`, `PLAYER_CODE_INVALID`, `PLAYER_STORAGE_UNREADABLE`, `SECURE_UNTRUSTED`, `PSP_CLOCK_WRONG`, ...) |

Return values: `0` ok, `LUDPORT_DATA_MISSING` (1) for a get with nothing stored, negative for errors. Text (keys,
values, ids, codes) is passed in caller buffers; nothing is allocated per call beyond the TLS layer of
`ludport_https_send`.

The example screens are in [`psp/codes/`](psp/codes/README.md): code entry through the PSP's on-screen keyboard
(`SceUtilityOsk`), showing move and recovery codes, confirming a new recovery code, and the device list with removal.
Dot Tag ([`psp/`](psp/README.md)) shows saved progress: visits and the last position, loaded at start and saved at
milestones (launch, quit, every 60 s online), never every frame.

## Leaderboards

Rankings for the whole game, across rooms, servers and platforms. The creator makes each leaderboard first (dashboard
or Ludport MCP server) and chooses whether the highest or the lowest score wins. Saved data does not have to be on.

```c
ludport_score result;
ludport_standing rows[10], you;
int i, count = 0;

/* At the end of a run, never per frame. With NULL as name Ludport shows a neutral one, like "Player 7F3A". */
if (ludport_leaderboard_submit(&d, "high-scores", 1200, "Ada", &result) == LUDPORT_DATA_OK)
    show_rank(result.you.rank, result.you.score, result.improved);

if (ludport_leaderboard_top(&d, "high-scores", 10, 0, rows, &count, &you) == LUDPORT_DATA_OK) {
    for (i = 0; i < count; i++) draw_row(rows[i].rank, rows[i].name, rows[i].score, rows[i].is_you);
    if (you.rank > 0) draw_own_place(you.rank, you.score); /* rank 0: no score yet */
}
```

- `ludport_leaderboard_remove_mine(&d, &removed)` takes this player off every leaderboard of the game.
- `limit` is 1 to 100, and `rows` must have room for `limit` entries. The work buffer holds the whole answer: 4 KB is
  enough for 10 rows (allow about 300 bytes for each row).
- Names are public UTF-8 text of up to 32 characters. Ludport cleans them and never shows player ids.
- The score belongs to the player in the player file, so it follows a move or recovery code.
- A submit is retried with the same operation id. `LEADERBOARD_UNREACHABLE` means the outcome is unknown; sending the
  score again is always safe, because only a better score replaces the old one.
- **Not cheat-proof.** The game sends the score, so a modified game can send a false one. Give the leaderboard a lowest
  and highest possible score, and remove bad entries in the dashboard.

## Retries, conflicts and errors

- Every save and undo carries an operation id (`Idempotency-Key: op_...`). Network failures, timeouts, unreadable
  answers, `SAVED_DATA_BUSY`, rate limits and 5xx answers are retried (up to 5 attempts, 250 ms doubling to 8 s,
  honouring `details.retryAfterSeconds` up to 30 s) **with the same operation id and the same player**, so a save
  whose answer was lost is answered again (`replayed:true`) instead of stored twice. When no answer comes the call
  returns `SAVED_DATA_UNREACHABLE` with the outcome unknown: keep the game's data and save again later with
  `update()` (which reads first, so that is always safe).
- `deleteAll()` is **not** retried automatically. A second delete after a lost answer could erase progress another
  device saved in between. On `SAVED_DATA_UNREACHABLE`, load first (`get`/`list`), then delete again if something is
  left. Single-key `delete(key, version)` is safe to retry: it names the version it replaces and answers
  `deleted:false` when the key is already gone.
- `update()` binds the whole read-change-save to one player: the credentials are fixed before the first read and
  used for every conflict retry and the write. If the device's player changes meanwhile (a redemption, a revoked
  device), the call stops with `PLAYER_CHANGED` before writing anything.
- Server errors are returned as they are (code, message, fix, `details.limit`, `details.currentVersion`,
  `details.retryAfterSeconds`). The library does not duplicate the server's size, count or rate limits as hard
  client limits; the usual server limits are 16 KB per key, 64 KB and 16 keys per player per game (see
  the Ludport saved-data design document).
- Identity calls retry only where repeating is safe: `redeem`, `redeem/complete` and `recovery-code/confirm`
  (3 attempts). Creating a move code, a recovery code, listing devices and removing a device are single attempts.

## Credentials and the Memory Stick

A player's credentials are `{id, secret}`. On a PSP there is no Keychain; the only writable storage is the Memory
Stick (or the PSP's flash via custom firmware), and the same file is shared with the secure game connection
(`ludport_secure_options.player_file`), so the player who joins a room is the player whose data loads and saves.

### Player file: one per game, shared by Ludport apps on the Memory Stick

`ludport_store_player_for_game(dir, public_key, legacy_file, out, out_size)` picks the file both
`ludport_secure_connect` and `ludport_data_init` use. A PSP game should pass the folder
`ms0:/PSP/GAME/ludport` (shared by every Ludport app on the card), the game's public key and the old
`ludport_player.txt` name:

- The file is `<dir>/player-<16 hex>.txt`: the hex is a 64-bit FNV-1a hash of the public key. It is short and safe on
  the Memory Stick's case-insensitive FAT, and two unrelated games in the same folder get different files. The
  record inside still carries the full public key, and `ludport_store_write_player` refuses to overwrite a valid
  record of another game (`LUDPORT_STORE_OTHER_GAME`), so credentials of unrelated games are never mixed.
- **Both samples share one player for the same game.** Dot Tag lives in `PSP/GAME/DOTTAG` and Ludport Codes in
  `PSP/GAME/LUDCODES`, yet both resolve the same `ms0:/PSP/GAME/ludport/player-<hash>.txt` for the same public
  key: a player moved or recovered in Ludport Codes is the player Dot Tag plays as, on the same Memory Stick.
- **Older files keep working.** On first launch, a `ludport_player.txt` next to `EBOOT.PBP` holding a player for
  this game is copied (verified) into the shared folder and renamed to `ludport_player.txt.migrated` (kept, just not
  read again). If the shared folder cannot be written, the old file keeps being used. A `ludport_player.txt` of
  another game is ignored and left untouched.
- The folder is created when missing (its parent, `ms0:/PSP/GAME`, exists on every PSP; in PPSSPP it is the
  emulator's memstick). Games with their own storage can pass any folder.

The player file is the text format the secure connection already used:

```
ludport-player 1
key=<game public key>
player=<player id>
secret=<player secret>
```

Writes are made safe, never trusted blind:

- A write goes to `<file>.tmp`, is read back and compared, the old file moves to `<file>.bak`, the new file is
  renamed into place and is read back again. The `.bak` is removed only after the new file verified. A full disk, a
  write error or a power cut leaves the old record or the new one, never a half-written file. The secure connection's
  own player-file writes use the same code.
- Reading finishes an interrupted write: when the main file is missing, a verified `.tmp` (newer) or `.bak` (older)
  is moved into place; when the main file is damaged, a verified `.bak`/`.tmp` restores the previous working
  identity.
- **Missing, damaged and unavailable are different.** No file (or a file for another game) means "no player yet" and
  a new player is registered (`POST /v1/players`). A file that exists but cannot be parsed is
  `PLAYER_STORAGE_UNREADABLE`; a store that cannot be opened (card removed, I/O error) is
  `PLAYER_STORAGE_UNAVAILABLE`. Neither ever registers a new player, and the failure is not cached: once the store
  works again the next call reads it.
- New credentials are stored **and verified** before they are used: a recovery is completed
  (`POST /identity/redeem/complete`, which spends the code) only after the new credentials and the
  "saved" pending marker are on the card; if saving fails, `PLAYER_CREDENTIALS_NOT_SAVED` is returned, the old
  identity stays in memory and in the file, the previous player is kept in `<file>.replaced`, and the pending
  redemption (a request id, never the code itself) stays in `<file>.redeem` so the same step can be retried.
- The pending redemption record holds only the request id and whether the new credentials were stored
  (`saved=1`). Typing the same code again, or calling `ludport_data_resume()` at start, finishes an interrupted
  recovery with the same request, so the server replays its answer instead of starting over.
- A client created without a `player_file` has no store: identity lives in memory only, and
  `ludport_data_redeem()` refuses with `PLAYER_STORAGE_REQUIRED` before sending anything (the code stays unused),
  because a recovery must not be completed when the new credentials cannot be kept.
- When saved data or the store fails, the game keeps the player file and shows the error; nothing silently replaces
  the player (the server also answers `newPlayerAllowed:false` for games with saved data).

### What the storage protects and what it does not

- **No encryption and no hardware protection.** A PSP Memory Stick (or the PSP's flash) is plain FAT storage: any
  homebrew on the PSP, any card reader, or anyone who copies or steals the card can read `ludport_player.txt` and
  act as that player on Ludport for that game. There is no Secure Enclave, no Keychain, no hardware-backed key.
- **No invented crypto, no keys in the game.** Encrypting the file with a key inside `EBOOT.PBP` would only hide
  the key inside the binary every owner already has; a device-bound key cannot be derived from user-mode PSP
  hardware that has none. The library does not pretend otherwise.
- **What still protects the player:** the secret is per game and per player, never reused as a password; a stolen
  copy can be cut off by removing that device on the player's other device (`ludport_data_revoke_device`, one of the
  devices from `ludport_data_devices`), after which it cannot load, save or join as that player; the player's other
  devices keep working. A recovery code kept off the PSP (password manager, paper) lets the owner recover the player
  onto a new device even if the old one is lost or stolen. Codes are never written to the card: the pending record
  keeps only a random request id.
- **Tell players plainly:** writing down the recovery code and keeping it away from the PSP is the only protection
  against a lost, stolen or wiped card. Do not describe the player file as protected or encrypted.

## Keeping the game responsive on a PSP

An HTTPS call on a PSP waits for a TLS handshake (about 0.5 s resumed, over 2 s the first time) and up to five attempts
when the network is struggling. In the main loop that freezes the picture. The secure library also allows only **one
thread at a time**: never call `ludport_secure.h` or `ludport_data.h` from two threads at once.

The [session](README.md#use) solves both. It has one network thread, and `ludport_session_run` runs your saves there:

```c
static struct { int level; int ok; char error[128]; } save;   /* the job's own copy: the game doesn't touch it meanwhile */

static void save_job(void *user) {        /* on the session's thread: may wait for the network */
    save.ok = ludport_data_update(&d, "progress", write_progress, &save, value, sizeof(value), next, sizeof(next), &saved)
              == LUDPORT_DATA_OK;
    if (!save.ok) snprintf(save.error, sizeof(save.error), "%s", ludport_data_error_message(&d));
}
static void save_done(void *user) {       /* on your thread, from ludport_session_update */
    show_text(save.ok ? "Saved." : save.error, "");
}

save.level = level;
if (ludport_session_run(save_job, save_done, NULL) == LUDPORT_SESSION_BUSY) save_again_next_frame = 1;
```

- **Keep the room going.** Set `ludport_data_options.on_wait = ludport_session_breathe`. The library calls it at least every
  100 ms while a save waits to retry, so the room is silent for one HTTP attempt at most (`timeout_ms`, 10 s by default).
  The session doesn't count that time as a lost connection. With a healthy API a save costs the room about 1 to 1.5 s:
  other players see yours pause and catch up.
- **One thread.** While the session runs, call the secure library only from jobs. The 11 seconds of preparation
  (`ludport_secure_init`, once per launch) also happen on the session's thread. Set up `ludport_data_init` before
  `ludport_session_start`.
- **Background saves:** `max_attempts = 2`, at most once a minute, and treat `SAVED_DATA_UNREACHABLE` as "try again next
  minute".
- **Quitting:** start the final save, keep calling `ludport_session_update` until `done` runs or about 3 s have passed, then
  call `ludport_session_shutdown()`. Being cut off in the middle is safe: player files are written to `.tmp`, checked and
  swapped, saves carry an operation id, and `update()` reads the stored value first.
- **Memory:** one `ludport_data` (1.4 KB), one work buffer (4 KB), the session's stack (32 KB with the secure connection)
  and the TLS heap. Keep the structs and buffers static, not on the job's stack.

Dot Tag (`psp/main.c`) does all of this. If your game doesn't use the session, make one network thread of your own that owns
every secure and data call and `ludport_poll`, with a lower priority than the main thread and a 32 KB stack, and share what
you draw under a semaphore.

## Compatibility with the secure game connection

- The same player id and secret sign in to rooms (`ludport_secure_connect`) and to saved data: a player created by
  the game connection (server-saved `player_file`) can load and save; a player created by saved data
  (`POST /v1/players`) can join the game server. One `player_file` path gives both.
- **Moved and recovered players join secure rooms too.** The TLS hello proves the stored credential with
  HMAC-SHA-256 over the server's challenge, keyed with whatever credential the device holds: the original
  43-character secret, or a device secret from a move or recovery code (`D` + 16 hex + 43 base64url, 60
  characters - the library signs with the string exactly as received). Central checks the proof against the
  original credential (unless the player removed it) and against every device that is not revoked, each in constant
  time; a match joins as the same player id. A revoked device, a removed original or a wrong credential gets
  `PLAYER_AUTH_FAILED` (fatal); the library keeps the stored player file and reports `newPlayerAllowed: false`
  for games with saved data, and never registers a new player in its place. The library needs no protocol change:
  the hello format is unchanged.)
- **Plaintext TCP guests are unchanged.** They never carry credentials, codes or saves. A game that needs saved data
  or a lasting player uses `ludport_secure_connect`; the library never falls back between the two.

## Memory and size

- `ludport_data` is about 1.4 KB (options copy, player id + secret, pending request id, last error text). Put it in
  static storage; a game's stack on PSP is small.
- `ludport_data_options.work` is the caller's buffer: one request body or answer at a time. 2-4 KB covers typical
  progress saves; about 20 KB is needed to save a value near central's 16 KB limit; `list()` needs the whole answer,
  up to about 72 KB for a full player (or read keys one by one with `get()`).
- No heap per call beyond the TLS layer (`ludport_https_send`): one connection, one request, `Connection: close`,
  with the TLS session resumed for the same API host. The work buffer is reused for the request body and the
  answer; request bodies that must survive a retry are rebuilt into it before every attempt.
- Binary cost (measured on the PSP build with `psp-size`): `ludport_data.o` 28,944 B (leaderboards included) and `ludport_store.o` 4,959 B
  of code, ~34 KB in total, linked into a secure EBOOT only when `ludport_data_*` is referenced (nothing when not
  used). The Dot Tag sample before it used the session was 492,768 B (production secure build). Mbed TLS heap use is the same as any HTTPS call (39 KB peak
  measured in a handshake, 44 KB on a real PSP).
- HTTPS calls block for the TLS handshake (about 0.5 s resumed, ~2.3 s first on a real PSP): call them at
  milestones behind a "Saving..." message, never in the render loop or on every move. The random number source
  starts once per launch (`ludport_secure_init()`); the session does it on its own thread.

## Testing

- `make -f Makefile.secure test` runs `test_data` (store, pending records, shared per-game player path and legacy
  migration, input checks, storage failures without a network) and `test_secure`.
- The repository's saved-data test driver (`psp-data/run.ts` under the tests folder of the source repository)
  runs 35 scripted mock HTTPS scenarios (lost answers, retries, operation ids, identity switching, undoKept,
  storage failures, interrupted recovery, HTTPS-only answers...) and a live suite against a local Ludport stack
  (registration, restart persistence, conflicts, undo, delete, game configuration, move and recovery codes, devices,
  revocation, saved data switched off, secure room joins with moved, recovered and revoked device credentials,
  kept worlds: shared state round trip in the welcome, world limit, recovered-device join; 97 checks). Local only.
- `psp-data/world-join.ts` runs `test_world_join` against a scripted mock TLS game server: WORLD_UNAVAILABLE is
  retried whole after 1 + 2 s (and 1 + 2 + 3 s before the single final error reaches the game), NODE_UNAVAILABLE
  reaches the game and the connection closes, and PLAYER_AUTH_FAILED with `newPlayerAllowed:false` refuses any new
  player (15 checks). Local only.
- `psp-data/ppsspp.ts` runs the two PSP samples in PPSSPP against a local stack with throwaway settings: the
  production secure build must refuse the emulator (no real random source), the plaintext build joins a plaintext
  guest room, and the separately built test-only library (`EMULATOR_TEST=1`; its screen says TEST BUILD) exercises
  saved data, the shared player file, legacy migration and the periodic save as a session job. Local only.
- The code needs no plain-HTTP path: the live suite reaches local central through a TLS front with a throwaway
  self-signed test certificate, passed as `ca_pem` (the same strict checks stay on).

## Kept worlds (Phase 2B, ADR 0044)

A room's shared state normally resets when the last player leaves. A game set to keep worlds stores each named
room's shared state on central (see docs/WORLDS.md, ADR 0044). Nothing new is needed on the wire: the world is the
room's shared state, exactly as before.

- **Reading the world:** the `welcome` message delivered to your `ludport_on_message` callback includes `shared`
  (the room's current state): read it from `m->shared` with `ludport_get`; later changes arrive in `state`
  messages the same way. `ludport_session_set_shared(&v)` merges values into the shared state (like
  `ludport_session_set_me` for the room; `null` deletes a key). Writes follow the game's `sharedWrite` setting
  (`SHARED_WRITE_DENIED` when host-only and you are not the host; a plaintext guest is host only in games with
  the setting `plaintextFullPlayers`).
- **WORLD_UNAVAILABLE at join:** the world exists but can't be opened this moment (no compatible server online,
  the database is busy, or the room is moving). Nothing was opened and the stored world is unchanged. The secure
  join (`ludport_secure_connect`) retries the whole join three more times after 1, 2 and 3 seconds by itself; the
  game's callback only hears about the final failure, and the join then returns `LUDPORT_SECURE_SERVER_ERROR` with
  the server's `message` and `fix` already delivered to the callback. Plaintext builds drive the join themselves
  (`ludport_connect` + `ludport_register` and the error arrives in `on_message`); Dot Tag retries the whole join
  after 1, 2 and 3 seconds, then stops and shows the error.
- **Ownership loss (NODE_UNAVAILABLE):** when a room's world opened again on another server, the old room stops
  saving and disconnects its players with the error `NODE_UNAVAILABLE`. It is not fatal: show it and join again -
  the existing reconnect loop (Dot Tag's `join_game`/`net_thread`) reaches the room that holds the world.
- **WORLD_LIMIT_REACHED:** the game already keeps the most worlds allowed (new room names beyond the limit). No
  retry is made; show the server's `message` and `fix`.
- **Player saves stay separate:** keep progress in `ludport_data` (above), never in the world. Deleting or
  resetting a world never touches player data.
- Plaintext guests get a kept world of any size, up to 128 KB: what doesn't fit in the 2,048-byte welcome follows straight after it
  in `state` messages. Only a single value over 2,048 bytes can't reach them, so store a world as one value for each small area.
  `ludport_set_shared` works the same way on plaintext and TLS connections.

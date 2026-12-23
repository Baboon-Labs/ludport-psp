# Changelog

## 0.13.0

New, and nothing changes for a game that doesn't use it:

- `ludport_map.h`: a big world that players build together, blocks, tiles or terrain, up to 4 MB, with players on every other
  platform. A PSP has only the areas around the player, 16 KB of memory each. For games with the setting `map`, on plaintext and
  secure connections.
- Tested on a computer and in the PPSSPP emulator, with browser and Godot players in one room. Not on a real PSP yet.

## 0.12.0

A new [license](README.md#license). The code is the same as in 0.11.0.

## 0.11.0

Nothing in an existing game has to change.

- New: `ludport_ahead.h` for racing games. Other cars are drawn where they are now, not a moment ago, and players on every other
  platform see a PSP's car where it is. In a simulated race at up to 200 km/h on a home connection, a car was drawn 0.3 metres
  off on average; `ludport_smooth.h`, which shows the past, was 5.8 metres off. The browser, Swift, Android and Godot libraries
  use the same times (`sendTimes`), so all of them can share a race.
- With game rules run by Ludport's server, a slow connection no longer adds to a PSP player's lap and finish times, up to 0.3
  seconds: `ludport_ahead_send_times` is all it takes.
- A whole race and a whole shooter in C, for PSP and browser players together:
  [Racing games and shooters](https://docs.ludport.com/sdk/racing-and-shooting/).
- Tested on a computer and in the PPSSPP emulator, against browser players on a local Ludport server. This version has not
  run on a real PSP yet.

## 0.10.2

- Fixed: after the network hung for some seconds, the others kept seeing a player in the old place until every important
  message that had waited in `ludport_sender` was out, about two seconds after a hang of ten. The newest values now go out at once,
  in between those messages. In a game that sends as many important messages as it can, values never went out; now they do,
  at least twice a second. Nothing in a game has to change.

## 0.10.1

Fixes from an independent review of the library. Nothing in an existing game has to change, and an update is worth it for
every game that uses floats, the waiting line, kept worlds or the secure connection.

- Fixed: a number too large for a `float`, sent by another player, could end the game on a real PSP. `ludport_as_float` and
  `ludport_as_double` now refuse such numbers. Also call `pspSdkDisableFPUExceptions()` first in your `main` (see the README);
  the session's own thread does.
- Fixed: closing the connection and opening a new one inside the message callback crashed `ludport_poll`. It is allowed now.
- Fixed: a new player who first waited in line on the secure connection could be saved in the wrong file, or not at all,
  when the game's option texts were gone by then. The library keeps its own copy.
- Fixed: in a room that keeps its world, a start from before the room was closed could keep a new round waiting for hours.
- Fixed: `ludport_secure_connect` could wait minutes for a server that doesn't answer. `timeout_ms` now covers all of it,
  except preparing the random numbers and looking up the name.
- Fixed: a secure session without `player_file` came back as a new player after every dropout. It stays the same player until
  the game quits. Without the session, `ludport_secure_options.player` does the same.
- Fixed: `ludport_sender_event_to` with an empty or too long receiver blocked everything after it. It returns
  `LUDPORT_SESSION_TOO_BIG`.
- Fixed: `make -f Makefile.secure PSP=1 install` left out `ludport_data.h` and `ludport_store.h`.
- Fixed: after `stop()` without Wi-Fi, the next `start()` could bring the player back to the room before.
- Fixed: a full Memory Stick left files open; starting as a new player could bring back an older one; reading a player could
  delete another game's player file; and an unfinished recovery was forgotten when the Memory Stick couldn't be read once.
- Fixed: after one failure of the random numbers, later failed connections were blamed on it. `ludport_psp_net_init` says
  when the network can't start, and you can call it again.
- The waiting line's ticket is no longer in the messages your callback gets, so it can't end up in a log. Read it with
  `ludport_line_ticket`.
- New: `ludport_store_set_aside`.
- Corrected in the docs: message sizes on the secure connection, how often Dot Tag sends, and where the player is saved.
- Tested on a computer and in the PPSSPP emulator. This version has not run on a real PSP yet.

## 0.10.0

Nothing in an existing game has to change.

- New, optional helpers. Each is one header and one file, needs no memory of its own beyond the struct you give it, and
  never waits. A game only gets what it uses.
  - `ludport_sender.h`: set your values every frame; it sends the changes, below the server's limits, important ones first.
  - `ludport_pack.h`: many small values in a few raw bytes, safe to read when they are damaged.
  - `ludport_smooth.h`: other players move smoothly, however unevenly their positions arrive.
  - `ludport_clock.h`: the same time on every device, and a common start.
  - `ludport_room.h`: who is in the room, in which place, and who leads it.
  - `ludport_lobby.h`: list, create and join rooms, ready, countdown, round, and back to the lobby.
  - `ludport_turns.h`: whose turn it is, with a timer, late moves, and players who leave or drop out.
  - `ludport_nettest.h`: a bad network on purpose, and a meter. Gone from release builds.
- New: `open_new` in the session's options opens a new room that others find in the list. `list_only` asks for the list and
  joins nothing. Ludport's servers know both since this release.
- New: `ludport_session_ping` asks the server for the room's time, with when the question left and the answer came.
- New: `ludport_session_get_traffic` and `ludport_client.traffic` count what is really sent and received.
- New: `ludport_session_set_shared_now` changes shared state only if the connection lasts until it is sent.
- Every public header can be used from C++ (`extern "C"`).
- Tested on a computer and against a local Ludport server with 2 and 8 players, plaintext and secure. Measured on a real
  PSP at 222 MHz with 8 players: all helpers together take 0.09 ms in an average frame and 0.47 ms in the worst one, and
  joining a room takes 0.8 ms once. Sender, smoothing and clock also ran there over Wi-Fi. The lobby, the turns and the
  test network have not been played on a real PSP yet.

## 0.9.0

**Your game needs changes for this version.** Messages in a room are no longer JSON text. They are a few bytes, written
from your variables and read straight into them: a position takes about 10 bytes instead of about 108, and a PSP no longer
spends its time on text. The same goes for every Ludport library. Ludport's servers don't accept
JSON any more, so a game built with 0.8.0 or older has to be rebuilt with this version.

What to change:

| Before | Now |
| --- | --- |
| `on_message(const char *type, const char *json, void *user)` | `on_message(const ludport_message *m, void *user)`; the type is `m->type` |
| `ludport_json_get(json, "players")` and `ludport_json_next` | `ludport_player p = {0}; while (ludport_next_player(m, &p))`, with `p.id`, `p.number` and `p.state` |
| `ludport_json_get(json, "shared")` | `m->shared` |
| event: `ludport_json_get(json, "type")`, `"data"`, `"from"` | `m->name`, `m->data`, `m->from`, `m->from_number` |
| other fields: `ludport_json_string(json, "code", out, n)` | `ludport_as_text(ludport_get(m->data, "code"), out, n)` |
| `ludport_json_as_number(value, &d)` (a double) | `ludport_as_float(value, &f)` or `ludport_as_int(value, &i)` |
| `snprintf(patch, ..., "{\"x\":%d}", x); ludport_session_set_me(patch)` | `ludport_values_start(&v, buf, sizeof(buf)); ludport_put_int(&v, "x", x); ludport_session_set_me(&v)` |
| `ludport_session_send_event("hit", "{...}")`, `_send_to` | the same calls with `&v`, or `NULL` for no data |
| `ludport_json_from_bytes` and `ludport_send_event` | `ludport_session_send_event_bytes(name, bytes, n)` |
| `ludport_json_as_bytes` | `ludport_as_bytes(m->data, &bytes, &n)` |
| `ludport_use_binary`, `o.binary`, `ludport_binary.h` | delete them: this is how every message travels now |
| `ludport_send_raw(&c, "{\"t\":\"rooms\",...}")` | `ludport_ask_rooms(&c, public_key)` |
| `ludport_error_route(json, ...)` | `ludport_error_route(m, ...)` |
| building with your own file list | add `ludport_values.c`; `ludport_json.c` is only for saved data |

Joining, the session's options and states, waiting in line, held places and saved data work as before. Without the
session, the same calls are there with `&c` in front.

- New: `ludport_values.h`, numbers, text, lists, objects and raw bytes without any text in between. It doesn't use the
  heap, and refuses damaged messages.
- New: player numbers. `p.number` and `m->from_number` are 1 to 128 and stay the same while a player is in the room, so
  they are an index into your own array.
- New: raw bytes as an event or inside a state, about 2,000 bytes in one plaintext message (1,400 before).
- New: `format` in the session's options, and `ludport_set_format`: the version of your game's own messages. The server
  never puts players with different numbers together. `another_if_full` joins another room when the one from a list is full.
- New: `ludport_message_text` for your logs.
- A room with many players or much state can send its welcome in parts, so it no longer has to fit in 2,048 bytes.
- The library no longer uses `double` or `snprintf` for messages, which a PSP does slowly.
- Tested on a computer against a local Ludport server, in one room with a browser, an Android and an iPhone library and
  a game that still sends JSON, and in the PPSSPP emulator. Not yet run on a real PSP.

## 0.8.0

- New: waiting in line for a full game, for games with the `waitingLine` setting (ADR 0061). `ludport_wait_in_line` asks for
  it, `ludport_line_place` is the player's place, and `ludport_take_seat` takes the place that is held for them. With the
  secure connection: `wait_in_line` in the options, and the new result `LUDPORT_SECURE_WAITING`. With the session:
  `wait_in_line` and `confirm_turn` in the options, the states `LUDPORT_SESSION_WAITING` and `LUDPORT_SESSION_YOUR_TURN`,
  `ludport_session_line_place` and `ludport_session_take_seat`. Optional; without it a
  full game answers with an error as before. Tested on a computer and in the PPSSPP emulator, not on a real PSP.
- Dot Tag waits in line, too.
- Fixed: `ludport_secure_error_code` and the texts next to it for a number they don't know.

## 0.7.0

- New, and now the recommended way to play online: the session (`ludport_session.h`). No call waits for the network, so a
  game can use it from its main loop without freezing. One thread inside the library joins Wi-Fi, connects, sends and
  reconnects; the game never needs a lock. Existing functions work as before.
  - `ludport_session_start`, `_update`, `_state`, `_problem`, `_fix`, `_set_me`, `_set_shared`, `_send_event`, `_send_to`,
    `_is_host`, `_stop` and `_shutdown`. A full queue is reported, never dropped silently.
  - It notices a dead connection (WLAN switch off, out of range, sleep): Wi-Fi is checked four times a second, a ping goes out
    after 8 seconds of silence, and after 25 seconds the connection counts as lost. A quiet room stays online.
  - It reconnects by itself (at once when Wi-Fi was lost, otherwise with growing, slightly random
    waits, and with a limit on tries), goes back to the same room, takes a
    held place back, and follows one redirect per attempt.
  - Works on the plaintext and the secure connection, with binary messages, and runs saves with `ludport_session_run`.
  - Tested on Linux against a fake server and a local Ludport stack, and in the PPSSPP emulator with Wi-Fi lost ten times
    in a row. An earlier build ran on one real PSP (plaintext) and came back slowly after lost Wi-Fi. The faster
    reconnect in this version has not run on a real PSP yet.
- Dot Tag uses the session: its own network thread and its lock are gone.
- New: `ludport_psp_wifi_switch_on` and `ludport_psp_wifi_wait_disconnected`. `ludport_psp_wifi_disconnect` returns at once.
- Fixed: looking up a host name on a PSP now tries once more when the first request gets no answer.

## 0.6.0

- New: the full game on a plaintext connection, for games with the `plaintextFullPlayers` setting (ADR 0055). See "The
  full game on a plaintext connection" in the README. Everything is optional and existing functions work as before.
  - `ludport_hold_seat` and `ludport_reconnect` give a player their id, name and state back within 30 seconds of a
    dropout; `ludport_leave` leaves for good. `ludport_rejoin_token` and `ludport_rejoin` are the two halves for games that
    connect by themselves.
  - `ludport_send_to` sends to one player or to the host (`LUDPORT_TO_HOST`), and `ludport_is_host` tells who is host.
  - `ludport_client` has new members at its end: compile your game against the header of the library you link.
- Dot Tag takes its place back after a dropout, greys out players who are away, shows whether you are host, and waves
  at the host with X. Tested against a local Ludport stack on Linux and macOS and in the PPSSPP emulator; not yet run on
  a real PSP.

## 0.5.0

- New: binary messages (`ludport_binary.h`), an optional extra. `ludport_use_binary` asks the server for them: positions
  and events take a fraction of the bytes, and the game's code stays the same, because the library packs and unpacks the
  JSON it already uses. Without it, or when the game's setting is off, everything is JSON as before. Tested against a
  local Ludport stack on Linux (plaintext and TLS) and in the PPSSPP emulator (plaintext); not yet run on a real PSP.
- New: `ludport_stay_here`, and `stay_here` in `ludport_secure_options`, for games that choose their server themselves:
  Ludport then doesn't send the player to a closer one. Optional; `ludport_register` is unchanged. See "Regions" in the
  README.
- New: `ludport_error_route_tls` reads the TLS port of a route, for the secure connection.
- Dot Tag follows one redirect to a closer server or to the server with its room, on both connections. The region
  changes were tested against a local Ludport stack (plaintext and TLS) and in the PPSSPP emulator (plaintext); not yet
  run on a real PSP.
- Changed: a small message and its length now go out in one packet (one TLS record on the secure connection) instead of
  two. Every game gets this, with or without binary messages.

## 0.4.0

- New: global leaderboards in `ludport_data.h` (ADR 0049): `ludport_leaderboard_submit` (keeps only the player's best
  score, retried with one operation id), `ludport_leaderboard_top` (top rows plus the player's own place, without
  registering a player) and `ludport_leaderboard_remove_mine`. They work without saved data and without a room. Tested
  against a mock HTTPS server and a local Ludport stack, and built with psp-gcc; not yet run on a real PSP.
- Fixed: on Linux and macOS, sending on a connection the server had just closed ended the whole process (SIGPIPE).
  The call now returns -1 like any other failed send. The PSP was not affected.
- Fixed: a player name, room or event type with a line break or another control character made invalid JSON on the
  plaintext connection, so the server refused the message. A name that is too long is no longer cut in the middle of a
  UTF-8 character, on either connection.
- `make -f Makefile.secure test` compiles again with current GCC on Linux (test code only).

## 0.3.0

- New: saved game data and player codes (`ludport_data.h`): private player progress (get, update, set, undo, delete,
  delete all), the creator's public game configuration, move and recovery codes, device list and removal - all over
  HTTPS (TLS 1.3) only. The player file is the one the secure connection uses, written to a temp file, verified and
  swapped in; damaged or unavailable storage never becomes a new player, and a recovery completes only after the new
  credentials are stored and verified. `update()` runs one read-change-save as one player; saves retry with operation
  ids; `deleteAll()` is not retried after a lost answer. See DATA.md. Tested against a mock HTTPS server and a
  local Ludport stack, and with Dot Tag on one real PSP.
- New: `ludport_data_options.on_wait` (called at least every 100 ms while a call waits to retry, so the game can keep
  polling its room) and `max_attempts` (a cap for background saves). Dot Tag uses both, so a slow or failing Ludport
  API never drops a PSP player from a working room.
- New sample `psp/codes/` (Ludport Codes): on-screen keyboard code entry, move and recovery code display, device
  list and removal. It draws in a buffer that isn't on screen: the first build cleared the visible one every frame, so
  a real PSP showed only a black screen with a few flickering dots (found on hardware, 21 Dec 2026). It opens its
  menu once the player is loaded, pressing START to close the keyboard no longer quits the app, and removing a
  device asks once more.
- Dot Tag in secure builds keeps persistent progress: visits and last position, loaded at start and saved at
  milestones (launch, quit, every 60 seconds online). All network work runs on one lower-priority worker thread
  that owns the secure library, so drawing and input never wait for a save; START waits up to 3 seconds for the
  final save.
- Kept worlds (ADR 0044): `ludport_secure_connect` retries a join that answers `WORLD_UNAVAILABLE` three more
  times after 1, 2 and 3 seconds and reports only the final failure to the game; `ludport_set_shared` writes room
  shared state (the world arrives in the welcome's `shared` field); `WORLD_LIMIT_REACHED` is shown and not
  retried; `NODE_UNAVAILABLE` (ownership lost) goes to the game and the room closes so the existing reconnect
  joins the room that holds the world. Dot Tag retries the plaintext join the same way (1, 2, 3 seconds).
- `ludport_https_request` gains `idempotency_key` (sent as `Idempotency-Key`), and the request body may reuse the
  response buffer. The secure connection's player file writes now use the same verified, crash-safe store.
- `ludport_store_player_for_game`: one shared player file per game on the Memory Stick
  (`ms0:/PSP/GAME/ludport/player-<hash>.txt`) so Dot Tag and Ludport Codes share the same player and unrelated
  games never mix; an old `ludport_player.txt` next to `EBOOT.PBP` is migrated (`.migrated`). Writing another game's
  player file is refused (`LUDPORT_STORE_OTHER_GAME`).
- Secure room joins with a moved or recovered player work with the unchanged TLS hello (central checks the proof
  against every device; a revoked device gets `PLAYER_AUTH_FAILED`, the file is kept).
- `ludport_secure_options.host` still takes the server name; `ludport_data.h` takes a separate API host (`api` in
  `ludport.cfg`, default api.ludport.com).

## 0.2.1

- `ludport_psp_wifi_connect_any` connects with whichever saved connection works: first a "Hi-Speed USB" connection
  when the [pspkit-usbnet](https://github.com/chriopter/pspkit-usbnet) gateway answers over the USB cable, then every
  other saved connection in order. Dot Tag uses it, so players no longer need their network in slot 1.
  A test build using the same method has connected over the USB cable on one real PSP. Needs pspkit-usbnet 0.1.5 or newer.
- `ludport_psp_wifi_last_attempt` reports the PSP's own error code for a failed connection.

## 0.2.0

- New, experimental: a secure connection (`ludport_secure.h`, TLS 1.3 with Mbed TLS 4.1 and jitterentropy) with strict
  certificate checks, `PSP_CLOCK_WRONG`, a player that is saved between launches, and HTTPS requests to the API. One
  real PSP has connected with it over Wi-Fi. It does not run in stock PPSSPP. See SECURE.md.
- `ludport_psp_wifi_connect` waits up to its full timeout instead of giving up after one second, and disconnects after a
  failure. `ludport_psp_wifi_last_attempt` tells you how far it got and the PSP's error code.
- Host names: the PSP's name resolver is now started with the network.
- Dot Tag: HOME > Quit closes the game at once, also while it is connecting.

## 0.1.0

First release.

- Join a Ludport game from a PSP over plaintext TCP as a guest; set your state, send events, read other players.
- `ludport_psp.h`: Wi-Fi bring-up with plain-language errors and fixes.
- `ludport_poll` sends keepalive pings, so a player who stands still is not disconnected.
- Builds with the pspdev Makefile system (`Makefile.psp`), CMake (`psp-cmake`) or by copying the files.
- Dot Tag, a complete sample game, in `psp/`.

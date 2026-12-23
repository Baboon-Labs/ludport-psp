# Dot Tag for PSP

A complete sample game for the Ludport PSP library: every player is a dot, and players on a PSP and in a browser game
share a room and see each other move. How to set up Ludport, install the library and use its API is in the
[library README](../README.md).

| Status | What |
| --- | --- |
| Verified in PPSSPP (production build) | Wi-Fi connect, join the same room as a browser player, movement both ways, a fresh guest on every run (plaintext); the secure build refuses to run there (`SECURE_EMULATOR_UNSUPPORTED`, no player file written) |
| Verified in PPSSPP (test-only build, `EMULATOR_TEST=1`) | TLS room join, saved progress (load, launch save, periodic 60 s save as a session job), the shared player file, Ludport Codes sharing that player, legacy `ludport_player.txt` migration (`psp-data/ppsspp.ts`) |
| Verified on host (mock + live local stack) | secure joins with moved, recovered and revoked device credentials; kept worlds: world shared state in the welcome, a world kept after leaving, `WORLD_LIMIT_REACHED`, `WORLD_UNAVAILABLE` retries (1, 2, 3 s), `NODE_UNAVAILABLE` ownership loss |
| Verified on one real PSP (21 Dec 2026, live Ludport service) | Dot Tag's secure build over Wi-Fi and over the USB cable, with progress kept between launches; Ludport Codes: menu, device list, a new recovery code, removing a device, the refusal to remove the only device without a recovery code |
| Not yet verified on a real PSP | typing a code with the on-screen keyboard (passes in PPSSPP), kept worlds, other PSP models (checklist below) |

## Build

With the [pspdev toolchain](https://pspdev.github.io) installed, from this folder:

```sh
make                 # EBOOT.PBP
```

Or with CMake from the library folder (`psp-cmake -B build && cmake --build build`, which writes `build/EBOOT.PBP`),
or with Docker and no install (from the library folder):

```sh
docker run --rm -v "$PWD:/src" -w /src/psp pspdev/pspdev make
```

`make SECURE=1` adds `connection=secure` (TLS 1.3 on port 8790: see [SECURE.md](../SECURE.md)) and,
with a saved-data game, persistent progress (see [DATA.md](../DATA.md)). `securetest/` is a measurement program for
real PSPs. `codes/` is the Ludport Codes sample: code entry with the on-screen keyboard, move and recovery code
display, and the device list.

## Configure

Copy `ludport.cfg.example` to `ludport.cfg` next to `EBOOT.PBP` and set:

- `host`: the game server's address. For a server on your own network use its LAN IP, not `localhost`.
- `port`: its plaintext TCP port.
- `key`: your game's public key (`pk_...`). Never the secret key.
- `name` (optional): shown to other players; empty uses the PSP's nickname.
- `room` (optional): a room code; empty joins any open room.
- `api` (optional, `connection=secure`): the Ludport API host for saved data, `host` or `host:port`; empty uses
  `api.ludport.com`. `api_ca` (optional): a PEM file to trust for the API on your own test server (empty uses `ca`).

The game must allow plaintext TCP (see the library README, *Before you start*); saved data needs `connection=secure`
and `savedData: true` in the game's settings.

## Run

- **PSP:** copy `EBOOT.PBP` and `ludport.cfg` to `ms0:/PSP/GAME/DOTTAG/`. Needs custom firmware for homebrew and a
  connection saved in Settings > Network Settings.
- **PPSSPP:** put the same two files in `memstick/PSP/GAME/DOTTAG/`, turn on Settings > Networking > Enable
  networking/WLAN, then open the game from the Games tab.

Controls: D-pad or analog stick to move, X to wave at the host (plaintext build, in a game that gives these players the
full game), START to quit.

## What happens on the device

Dot Tag has one thread, the main loop, and no locks. Everything that can wait happens in the library's
[session](../README.md#use).

1. `ludport_session_start` returns at once. While the session joins Wi-Fi (the first saved connection that works, USB
   networking first), connects and joins a room, the screen keeps drawing and the dot already moves.
2. It joins any open room, or `room` from `ludport.cfg`: as a new guest, or as the saved player in the secure build.
3. It sends its position at most 20 times a second and only when it moves.
4. If the connection drops, also by the WLAN switch, sleep or walking out of range, the session reconnects by itself and
   the screen says so. When the session gives up, or the room is full, the problem and its fix are on screen and X tries again.
   If the game has a waiting line (`waitingLine`), a full game shows the player's place in line instead, and they join when it is their turn.
5. If the game gives plaintext players the full game (`plaintextFullPlayers`), the server holds its place for 30
   seconds: Dot Tag comes back as the same player, in the same spot. Players who are away are grey, and the bottom
   line says whether you are host.

## Saved progress (secure builds with a saved-data game)

Once it is in a room, Dot Tag loads the player's `progress` with `ludport_data_update`: `visits` goes up by one and
the dot returns to where it was left. The bottom line shows `Visits: N`. It saves at milestones - launch, quit
(START) and every 60 seconds online - never every frame, and shows `Saving progress...` while the HTTPS call runs.
A failed load shows the error and saves nothing that run, so stored progress is never replaced with defaults.

Loading and saving are jobs for the session's thread (`ludport_session_run`), so the dot keeps moving and the screen keeps
drawing while a save or its retries run. START waits up to 3 seconds for the final save. See [DATA.md](../DATA.md),
"Keeping the game responsive on a PSP".

The player file is shared by every Ludport app on the Memory Stick: `ms0:/PSP/GAME/ludport/player-<hash>.txt`, one
per game (hash of the public key), the same file Ludport Codes uses. So the player moved in Ludport Codes is the
player Dot Tag plays as, and unrelated games never mix. An older `ludport_player.txt` next to `EBOOT.PBP` is
moved there on first launch (kept as `.migrated`). It is written safely and verified; the Memory Stick is not
encrypted, so tell players their recovery code is the way back if the card is lost or copied (cleared up in
[DATA.md](../DATA.md)).

## Kept worlds (rooms that keep their world, ADR 0044)

A game with `worlds: "keep"` (needs saved data) keeps each named room's shared state on Ludport. The library needs
nothing new on the wire: the world comes in the `welcome` message's `shared` field, `ludport_set_shared(&c, patch)`
writes it, `ludport_secure_connect` retries a `WORLD_UNAVAILABLE` join after 1, 2 and 3 seconds (then reports the
server's error once), `NODE_UNAVAILABLE` tells the game the room lost its world so the reconnect reaches the room
that holds it, and `WORLD_LIMIT_REACHED` is shown and not retried. The session tries again by itself in both cases. Dot Tag itself does not use shared state; the rules are in [DATA.md](../DATA.md), "Kept worlds", and the
contract in the repository's docs/WORLDS.md.

## Test on a real PSP

Build both samples and copy them to the Memory Stick:

1. Library (in the library folder): `sh third_party/fetch.sh && make -f Makefile.secure PSP=1`.
2. Dot Tag (in `psp/`): `make SECURE=1` -> `EBOOT.PBP`. Ludport Codes (in `psp/codes/`): `make` -> `EBOOT.PBP`.
3. On the Memory Stick: `ms0:/PSP/GAME/DOTTAG/` with Dot Tag's `EBOOT.PBP` and `ludport.cfg` (`connection=secure`,
   `host`, `port=8790`, `key`; add `api=...` and `api_ca=...` only for your own test server); `ms0:/PSP/GAME/LUDCODES/`
   with Codes' `EBOOT.PBP` and its `ludport.cfg` (`key`, optional `api`/`api_ca`). The game needs saved data switched
   on (`savedData: true`); for the kept-world check also `worlds: "keep"`. The PSP needs Wi-Fi saved in Network
   Settings (or USB networking).
4. Dot Tag: it says it is connecting (the first time after a launch about 11 s longer on a PSP), then shows the room
   and, a moment later, `Visits: 1`. The screen must keep drawing all the time. Move, press START: "Saving
   progress...", then it quits (never after more than 3 s). Start again:
   `Visits: 2`, the dot where you left it. Leave it online a minute: a second save happens in the background
   (no input needed).
5. Ludport Codes: make a move code, enter it on another device (browser/Swift/Android or a second PSP); show a
   recovery code and confirm it; list devices and remove the original device. Check that `Dot Tag` in
   `PSP/GAME/DOTTAG` and `Ludport Codes` in `PSP/GAME/LUDCODES` share ONE player (same player id in both) through
   `ms0:/PSP/GAME/ludport/player-<hash>.txt`; an old `ludport_player.txt` next to Dot Tag's `EBOOT.PBP` becomes
   `ludport_player.txt.migrated` on first launch. Copy the shared player file off the card with a card reader,
   delete it, restore it: same player and Visits come back (also shows why the card is a credential).
6. Moved/revoked: a player moved here with a code joins the secure room as that player (seen moving in the room).
   Remove this device with Ludport Codes on another device -> the next join shows the PLAYER_AUTH_FAILED message
   and its fix and the saved file is kept. Also note whether SQUARE ("start as a new player") was offered: a
   saved-data game should answer `newPlayerAllowed:false` (today's backend sends that on HTTPS /v1/join but not yet
   on the TCP key-hello error; noted in the report). Do not press SQUARE with a player you want to keep.
7. Kept world: a game with `worlds: "keep"` and a room name in `ludport.cfg` (`room=WORLD1`): join, leave (START),
   come back: the room is the same kept world (on a game that uses shared state; Dot Tag does not).
8. Lost connections (plaintext or secure), in a room: switch WLAN off for a few seconds and on again; put the PSP to
   sleep and wake it; walk out of range and come back. Each time Dot Tag must say it is reconnecting, keep drawing,
   and come back by itself. Then start it again and quit with HOME while it is still joining Wi-Fi: it must quit at once.
9. What to collect: model and firmware, whether secure init takes about the same 11 s, how long connecting
   and "Saving progress..." take, whether the screen keeps
   animating while saving, whether `Visits` survives restarts and a card copy, the two samples' player ids (must
   match), the code flows' results, the kept-world rejoin, and any error text shown (its `code`, `message` and `fix`
   are printed on screen and to the log). The secure test build (`securetest/`) still covers timings and randomness.

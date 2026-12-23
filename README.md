# Ludport for PSP

Online multiplayer for PSP homebrew: join a room, move, see the other players, send events. Players on a PSP can share a
room with players in a browser game built on the [Ludport JavaScript SDK](https://docs.ludport.com/sdk/room-api/).
Plain C99 with no allocation; the same code also builds on Linux and macOS for testing. Documentation:
[docs.ludport.com](https://docs.ludport.com/sdk/devices/).

**Status: works today, 0.13.0.** Version 0.3.0 was tested on a real PSP, and an earlier build of the session (0.7.0) too.
The messages in bytes and the [helpers](#helpers) for movement, sending and time ran on a real PSP over Wi-Fi as well. The
waiting line, the lobby, the turns and `ludport_ahead.h` have only been played on a computer or in the PPSSPP emulator. The sample
game runs in PPSSPP (1.20.4) next to a browser player, through a local Ludport server. One real PSP has joined a live
Ludport server over Wi-Fi and over the USB cable with the [secure connection](#secure-connection), and there the sample
game Dot Tag kept a player's progress between launches. The code screens ran on it too, except typing a code, which is
tested in the emulator only (see [DATA.md](DATA.md) and [Testing](#testing)).

**Coming from 0.8.0 or older?** Room messages are no longer JSON text, so the callback and the sending calls have changed,
and Ludport no longer accepts the old ones. [What to change](CHANGELOG.md#090) is a short list.

| | |
| --- | --- |
| Toolchain | [pspdev](https://pspdev.github.io) (psp-gcc 15); any C99 compiler on Linux or macOS |
| Size | five source files; no dynamic memory (the [session](#use) is about 35 KB of code and data, 18 KB of buffers and a 16 KB thread stack; without it the library is about 26 KB of code. The optional secure connection adds about 280 KB, saved data and leaderboards about 34 KB of code more when used) |
| PSP libraries | `pspwlan`, plus the network libraries the pspsdk build links already |
| Connection | protocol version 2 over plaintext TCP, or TLS 1.3 with the optional secure connection; IPv4 |
| License | Free for games on Ludport, or the GPL for GPL games: [License](#license) |

## Before you start: plaintext TCP

The PSP's own system software can't do modern TLS, so by default this library talks to Ludport over **plaintext TCP**, a
restricted compatibility mode.
It is off by default, in two places:

- **Your game** must allow it. Ask your AI agent to turn on plaintext TCP for the game, or call
  `PATCH /v1/games/me/settings` with `{"allowPlaintextTcp": true}` and your secret key.
- **The game server** must offer a plaintext port. The game's status (`get_game_status` in the Ludport MCP server)
  shows the host and the plaintext port to use once one is available.

Every plaintext connection joins as an **ephemeral guest**: a new player each time, with no player secret, saved
identity or reusable ticket. It can change its own state, send events to the whole room and write shared state in
rooms open to everyone. It is never the room host, can't send or receive messages to one player and can't write
host-only shared state, unless your game gives these players [the full
game](#the-full-game-on-a-plaintext-connection-new-in-060). Limits: 2 KB for one message (a bigger world arrives in many of them, up to
128 KB), 30 messages and 16 KB per second (60 messages and 32 KB for games with fast updates on Basic and Pro). The secure
connection below has the same limits for what you send, and receives up to 16 KB per message. These are ceilings, not
targets: most games are fine with 10 small updates a second.

The rates are token buckets, so a player who was quiet can send 4 seconds of messages and data at once.
After a longer Wi-Fi hang the server merges the state changes that arrive in one go, so everyone still ends with the
same values. Events beyond those 4 seconds are refused, each with a `RATE_LIMITED` error: send again what matters.
The whole message counts, without the 4-byte length and the TCP or TLS overhead; what a device receives doesn't count.
The monthly data of a plan counts a message once when it is sent and once for every player it is delivered to.

### Secure connection

`ludport_secure.h` adds a TLS 1.3 connection with a player identity that lasts between launches, and HTTPS requests to
the Ludport API. It is a separate library that you build and link yourself. It adds about 11 seconds of start-up on a
PSP, once per launch, and does not run in stock PPSSPP. See [SECURE.md](SECURE.md).

### Saved data and player codes (new in 0.3.0)

`ludport_data.h` adds Ludport's saved game data and player codes on top of the secure connection: private player
progress (get, update, set, undo, delete, delete all), the creator's public game configuration, and moving a player
between devices with move codes, recovery codes and a device list. All of it is HTTPS only (TLS 1.3): plaintext TCP
guests never carry credentials, codes or saves of their own. The player lives in the same file
the secure connection uses: `ludport_store_player_for_game("ms0:/PSP/GAME/ludport", public_key, "ludport_player.txt",
path, size)` gives one shared file per game, `ms0:/PSP/GAME/ludport/player-<hash>.txt`, so Dot Tag and Ludport Codes
share one player for the same game and unrelated games never mix; an older `ludport_player.txt` next to `EBOOT.PBP`
is moved there on first launch. The file is written safely and verified. The Memory Stick is plain storage: the file
is not encrypted and anyone who copies the card can act as the player until the device is removed from another
device. Kept worlds (rooms that keep their shared state between sessions, ADR 0044) work on both kinds of connection and need no new API: the world comes
in the `welcome` message's `shared` field, `ludport_set_shared` writes it, and the library retries
`WORLD_UNAVAILABLE` joins. The full API, threading pattern, storage rules, limits and threat notes are in
[DATA.md](DATA.md).

### Leaderboards (new in 0.4.0)

`ludport_data.h` also has global leaderboards: `ludport_leaderboard_submit`, `ludport_leaderboard_top` and
`ludport_leaderboard_remove_mine`. They need the secure library but no room, so a single-player game can use them, and a
PSP player ranks next to browser and phone players of the same game. Scores are sent by the game and are not
cheat-proof. See [DATA.md](DATA.md#leaderboards).

### Helpers

Optional parts for what most games need. Each is one header with an example at the top and one `.c` file. They use no
memory beyond the struct you give them, never wait, and a game only gets what it uses.

| Your game needs | Helper | Memory |
| --- | --- | --- |
| To send positions and values without going over the limits | `ludport_sender.h` | 672 bytes, 24 more per value |
| Many small values in one message | `ludport_pack.h` | 24 bytes |
| Other players that move smoothly | `ludport_smooth.h` | 328 bytes per player |
| The same time on every device, and a common start | `ludport_clock.h` | 144 bytes |
| Fast cars drawn where they are now | `ludport_ahead.h` | 68 bytes per player |
| A big world that players build: blocks, tiles, terrain | `ludport_map.h` | 19 KB, and 16 KB for each area you see (25 or 49 of them) |
| Who is in the room, in which place, and who leads | `ludport_room.h` | 1,168 bytes |
| Rooms to list, create and join, ready, countdown, rounds | `ludport_lobby.h` | 1,156 bytes |
| Turns with a timer | `ludport_turns.h` | 1,012 bytes |
| To test with a bad network, and to see what you send | `ludport_nettest.h` | nothing in a release build |

An action game usually takes the sender, smoothing and the clock; a racing game `ludport_ahead.h` instead of smoothing; a
board or card game the lobby and turns; a building game `ludport_map.h`, for worlds of up to 4 MB. [Racing games and shooters](https://docs.ludport.com/sdk/racing-and-shooting/) has a
whole race and a whole shooter in C. On a real PSP at 222 MHz with 8 players all helpers of 0.10.0 together took 0.09 ms in an average frame and 0.47 ms in the worst one.
Two devices agree on the time within about 10 ms on a normal connection and were at most 58 ms apart on a bad one.

## Install

Get the source of a release:

```sh
git clone --branch 0.13.0 https://github.com/Baboon-Labs/ludport-psp.git
```

Then pick one of these:

**1. Install into the toolchain (Makefile projects).**

```sh
cd ludport-psp
make -f Makefile.psp install      # libludport.a into $PSPDEV/psp/lib, headers into $PSPDEV/psp/include
```

In your game's Makefile:

```make
LIBS = -lludport -lpspwlan
```

**2. CMake.** `psp-cmake -B build && cmake --build build && cmake --install build` installs the same files. Or add the
folder to your own CMake project, which also links the PSP libraries it needs:

```cmake
add_subdirectory(ludport-psp)
target_link_libraries(your_game PRIVATE ludport)
```

**3. Copy the files.** Add `ludport_session.c`, `ludport_client.c`, `ludport_values.c` and `ludport_psp.c` (with the `.h` files)
to your project and `-lpspwlan` to `LIBS`. `ludport_json.c` is only for saved data.

Whichever you choose: **don't add `pspnet`, `pspnet_inet`, `pspnet_apctl`, `pspnet_resolver` or `psputility` to
`LIBS`.** The pspsdk build and psp-gcc link them already. Listing them twice puts their import stubs out of order (the
build prints `could not fixup imports, stubs out of order`) and every network call then fails on the device.

## Use

Use the **session** (`ludport_session.h`). Joining Wi-Fi can take 20 seconds, and connecting and sending can wait too.
The session does all of that on its own thread, so your picture never freezes. You call it from your main loop, and you
never need a lock.

```c
#include "ludport_session.h"

/* Runs on your own thread, from ludport_session_update. */
static void on_message(const ludport_message *m, void *user) {
    ludport_player p = {0};
    if (strcmp(m->type, "welcome") == 0) {
        forget_other_players();          /* you just joined, or came back: the players below are everyone here now */
        send_my_position_again();
    }
    /* Everyone in a "welcome", and every player whose state changed in a "state" message. */
    while (ludport_next_player(m, &p)) {
        float x, y;
        if (ludport_as_float(ludport_get(p.state, "x"), &x) == 0) others[p.number].x = x;
        if (ludport_as_float(ludport_get(p.state, "y"), &y) == 0) others[p.number].y = y;
    }
}

void play(void) {
    ludport_session_options o;
    ludport_session_options_init(&o);
    o.public_key = "pk_YOUR_GAME_PUBLIC_KEY";
    o.name = "PSP Player";
    o.servers[0].host = "192.168.1.20";
    o.servers[0].port = 8789;
    ludport_session_start(&o);                        /* returns at once, also without Wi-Fi */

    while (running) {
        ludport_session_update(on_message, NULL);     /* once per frame */
        if (ludport_session_state() == LUDPORT_SESSION_ONLINE) {
            if (player_moved()) {
                ludport_values v;
                unsigned char buf[32];
                ludport_values_start(&v, buf, sizeof(buf));
                ludport_put_int(&v, "x", my_x);
                ludport_put_int(&v, "y", my_y);
                ludport_session_set_me(&v);           /* only when it changed, at most 15 times a second */
            }
        } else {
            show_text(ludport_session_problem(), ludport_session_fix());   /* both are "" while all is well */
        }
        draw_frame();
    }
    ludport_session_shutdown();                       /* when quitting: half a second at most */
}
```

Use your game's **public key** (`pk_...`). Never put the secret key in a game. For a complete game, see
[Dot Tag](#sample-game-dot-tag).

**One line for every PSP game:** call `pspSdkDisableFPUExceptions();` (`#include <pspsdk.h>`) first in `main`, and in each
thread of your own that calculates with floats. Otherwise a PSP ends the game at a division by zero or a result that is
too large, and the values other players send take part in your calculations. The library refuses numbers that don't fit a
`float`, but it can't know what you do with the rest, so check that a position is inside your level before you use it.

### Values

You write values into a small buffer of your own and read them straight from the message (`ludport_values.h`). There is no
text to build or to take apart: a position is about 10 bytes, and reading one takes a PSP very little work.

| Write | Read |
| --- | --- |
| `ludport_put_int(&v, "hp", 80)` | `ludport_as_int(value, &out)` |
| `ludport_put_float(&v, "x", x, 1)`: with one decimal | `ludport_as_float(value, &out)` |
| `ludport_put_text`, `ludport_put_bool` | `ludport_as_text(value, out, sizeof(out))`, `ludport_as_bool` |
| `ludport_put_bytes(&v, "map", cells, n)` | `ludport_as_bytes(value, &bytes, &n)` |
| `ludport_put_null(&v, "flag")`: deletes the key | `ludport_is_null(value)` |
| `ludport_put_object(&v, "gun")` or `ludport_put_list(&v, "bag")`, its values, `ludport_put_end(&v)` | `ludport_get(value, "key")`, or `ludport_next` to walk through it |

- The `ludport_as_...` calls return 0 when the value is there. Otherwise they leave your variable alone, so you can nest
  `ludport_get` without checks.
- Values in the same patch merge into the state: keys you leave out stay as they are.
- If your buffer is too small, nothing is sent and the call that sends returns an error.
- A message is valid until your callback returns. Copy what you keep.
- `p.number` (1 to 128) stays the same while a player is in the room: use it as the index of your own array.
- `ludport_message_text(m, out, sizeof(out))` writes a message as readable text, for your logs only.

Players in browsers and on phones read the same values: numbers, text, lists, objects and bytes.

**Raw bytes** are for data that is already packed, such as a grid of cells or a struct. A whole event can be bytes:

```c
ludport_session_send_event_bytes("cells", cells, sizeof(cells));

/* in on_message */
const void *bytes; size_t n;
if (strcmp(m->type, "msg") == 0 && strcmp(m->name, "cells") == 0 && ludport_as_bytes(m->data, &bytes, &n) == 0) draw_cells(bytes, n);
```

About 2,000 bytes fit in one plaintext message. Mind the limit on bytes per second: 1,400 bytes ten times a second is
14 KB a second. A browser gets a `Uint8Array`. Use one byte order for numbers in it; the PSP, PCs and phones all store the
low byte first.

**A new version of your game** that sends something an old one can't read: raise `o.format`. The server then only puts
players with the same number together.

### What the session tells you

| `ludport_session_state()` | What to do |
| --- | --- |
| `LUDPORT_SESSION_OFF` | Not started, or stopped. |
| `LUDPORT_SESSION_JOINING_WIFI`, `_CONNECTING`, `_JOINING_ROOM` | Show that you are connecting. Keep drawing. |
| `LUDPORT_SESSION_ONLINE` | In a room. |
| `LUDPORT_SESSION_RECONNECTING` | The connection was lost. The session is trying again; you don't have to do anything. |
| `LUDPORT_SESSION_FULL` | The room or the game is full. Offer "try again", which calls `ludport_session_start`. |
| `LUDPORT_SESSION_FAILED` | It gave up. Show the problem and the fix, and offer "try again". |
| `LUDPORT_SESSION_WAITING`, `LUDPORT_SESSION_YOUR_TURN` | Only if you set `wait_in_line`: the player is [in line for a full game](#waiting-in-line-for-a-full-game), or a place is held for them. |

### Sending

`ludport_session_set_me`, `_set_shared`, `_send_event` and `_send_to` queue a message and return at once. A message that
isn't queued is always reported, never dropped silently:

- `LUDPORT_SESSION_QUEUE_FULL`: the network is slower than your game. Keep the newest state and send it next frame.
- `LUDPORT_SESSION_NOT_ONLINE`: not in a room right now.
- `LUDPORT_SESSION_TOO_BIG`: larger than one message may be.

Messages still waiting when a connection is lost for good are counted in `ludport_session_unsent()`.

### When the connection drops

A PSP that walks out of range, goes to sleep or has its WLAN switch turned off doesn't close its connection. The session
notices anyway:

- It looks at the PSP's Wi-Fi and its WLAN switch four times a second. When you walk out of range, the PSP itself needs
  a few seconds before it says so.
- After 8 seconds without a message it sends a ping. A quiet room answers and stays online. After 25 seconds of silence
  the connection counts as lost. With a
  [held place](#the-full-game-on-a-plaintext-connection-new-in-060) it takes about 13. After sleep it asks the server at once and
  waits 5 seconds.

It then reconnects by itself, to the same room:

- **Wi-Fi is gone:** it joins again at once, then about every second, and as soon as the switch is back on. Joining takes a
  PSP about five seconds. After about two minutes without Wi-Fi the state is `LUDPORT_SESSION_FAILED`.
- **The server can't be reached:** it tries after about 1 second, then 2, 4, 8 and so on up to 30, a little random so that
  players don't all return in the same moment. After 8 tries (about two minutes) the state is `LUDPORT_SESSION_FAILED`.

`max_tries` in the options changes both limits. Each time you are back in, your callback gets a new `welcome`.

### Stopping

`ludport_session_stop()` returns at once in every state, also in the middle of joining Wi-Fi, and you may call
`ludport_session_start` right after it. `ludport_session_shutdown()` is for quitting the game. In a HOME-button callback
only set your own flag, and call it from the main loop.

### Saving and other slow work

`ludport_session_run(job, done, user)` runs your own slow function on the session's thread, and then `done` on yours. Use
it for saves, leaderboards and anything else from `ludport_data.h`. See
[DATA.md](DATA.md#keeping-the-game-responsive-on-a-psp).

### The thread and its memory

On a PSP the thread has priority 0x28, lower than a game's main thread (0x20), so it runs while your game waits for the
next frame. Keep your main thread's number below it, and make sure your main loop waits for vblank. Its stack is 16 KB, or
32 KB with the secure connection. `thread_priority` and `thread_stack` in the options change both. Messages are never
allocated: they wait in two buffers of 8 KB. The longest call took 0.33 ms on a real PSP-3000.

### Secure connection

```c
o.secure = ludport_session_use_secure();     /* ludport_secure.h: TLS 1.3 and a lasting player */
o.player_file = player_file;
o.servers[0].port = 8790;
```

This is optional. The first secure connection after a launch takes about 11 seconds longer on a PSP, because the library
prepares its random numbers. The session does that on its own thread too, while its state is `LUDPORT_SESSION_CONNECTING`.
See [SECURE.md](SECURE.md).

## Without the session

The functions the session is built on are there too. Use them if your game already has its own network
thread, or on a device without threads. **They wait for the network**: `ludport_psp_wifi_connect_any` up to its timeout,
`ludport_connect` and `ludport_wait_challenge` for seconds, and sending when the connection is slow. In a main loop that
freezes the picture. `ludport_poll` returns 0 both in a quiet room and on a dead connection, so you also have to notice
lost Wi-Fi yourself.

```c
#include "ludport_client.h"
#include "ludport_psp.h"

int play(void) {   /* on_message is the same as above */
    ludport_client c;
    int err = ludport_psp_wifi_connect_any(20000, &running, NULL);   /* first saved connection that works */
    if (err != LUDPORT_PSP_OK) return show_error(ludport_psp_error_message(err), ludport_psp_error_fix(err));

    if (ludport_connect(&c, "192.168.1.20", 8789) != 0 || ludport_wait_challenge(&c, 5000) != 0) return -1;
    ludport_register(&c, "pk_YOUR_GAME_PUBLIC_KEY", "PSP Player", NULL);  /* NULL: any open room */

    while (running) {
        if (player_moved()) {
            ludport_values v;
            unsigned char buf[32];
            ludport_values_start(&v, buf, sizeof(buf));
            ludport_put_int(&v, "x", my_x);
            ludport_put_int(&v, "y", my_y);
            ludport_set_me(&c, &v);                 /* only when it changed, at most 15 times a second */
        }
        if (ludport_poll(&c, on_message, NULL, 0) < 0) break;   /* connection lost: reconnect */
        draw_frame();
    }
    ludport_close(&c);
    return 0;
}
```

`ludport_poll` also keeps the connection alive: the server closes a TCP connection that is silent for 60 seconds, so
when nothing was sent for 20 seconds it sends a ping for you.

## API

`ludport_session.h`, all described in the header:

| Function | What it does |
| --- | --- |
| `ludport_session_options_init(&o)`, `ludport_session_start(&o)` | Set the options and start. Returns at once. |
| `ludport_session_update(callback, user)` | Once per frame: calls `callback(message, user)` for each message that arrived. |
| `ludport_session_state()` | Where it stands, see the table above. |
| `ludport_session_problem()`, `ludport_session_fix()`, `ludport_session_problem_code()` | Text to show the player, and the code for your own decisions. |
| `ludport_session_set_me(&v)`, `ludport_session_set_shared(&v)`, `ludport_session_send_event(name, &v)`, `ludport_session_send_event_bytes(name, bytes, n)`, `ludport_session_send_to(to, name, &v)` | Queue a message. |
| `ludport_session_line_place()`, `ludport_session_take_seat()` | [Waiting in line](#waiting-in-line-for-a-full-game): the player's place, and "yes, join now". |
| `ludport_session_is_host()` | 1 while this player is the room's host. |
| `ludport_session_unsent()` | How many queued messages were given up after a lost connection. |
| `ludport_session_stop()`, `ludport_session_shutdown()` | Leave at once; or leave and wait for the thread when quitting. |
| `ludport_session_run(job, done, user)`, `ludport_session_breathe(NULL)` | Your own slow work on the session's thread. |

`ludport_client.h`, which the session uses for you:

| Function | What it does |
| --- | --- |
| `ludport_connect(&c, host, port)` | Opens the TCP connection. `host` is an IPv4 address or a host name. |
| `ludport_wait_challenge(&c, timeout_ms)` | Waits for the server's first message. 0 when it arrived. |
| `ludport_register(&c, public_key, name, room)` | Joins as a guest. `room` is a room code, or `NULL` for any open room. |
| `ludport_stay_here(&c)` | Optional, before `ludport_register`: your game chose this server, so don't send the player to a closer one ([Regions](#regions)). |
| `ludport_set_format(&c, number)` | Optional, the same place: the version of your game's own messages. |
| `ludport_set_me(&c, &v)`, `ludport_set_shared(&c, &v)` | Merges values into your player's state, or into the room's. |
| `ludport_send_event(&c, name, &v)`, `ludport_send_event_bytes(&c, name, bytes, n)` | Sends an event to everyone else in the room. `&v` may be `NULL`. |
| `ludport_send_to(&c, to, name, &v)` | The same to one player: an id, or `LUDPORT_TO_HOST`. Needs the [full game](#the-full-game-on-a-plaintext-connection-new-in-060) when one of the two is a plaintext guest. |
| `ludport_is_host(&c)` | 1 while this player is the room's host. |
| `ludport_hold_seat(&c)`, `ludport_reconnect(&c)`, `ludport_leave(&c)` | Keep the player's place after a dropout, take it back, and leave for good ([full game](#the-full-game-on-a-plaintext-connection-new-in-060)). |
| `ludport_rejoin_token(&c)`, `ludport_rejoin(&c, token)` | The two halves of `ludport_reconnect`, for a game that connects by itself. |
| `ludport_poll(&c, callback, user, timeout_ms)` | Reads messages and calls `callback(message, user)` for each. Sends keepalive pings. Returns < 0 when the connection closed. Call it every frame with timeout 0. |
| `ludport_close(&c)` | Closes the connection. |
| `ludport_ask_rooms(&c, public_key)`, `ludport_ping(&c)` | Ask for the list of open rooms, or send a ping. |
| `ludport_error_route(m, host, ..., &port, region, ...)` | Reads where to retry from a `ROOM_ON_OTHER_SERVER` or `REGION_NOT_ALLOWED` error. `ludport_error_route_tls` gives the TLS port, for the secure connection. |

Messages your callback gets, by `m->type`:

| Type | What is in it |
| --- | --- |
| `welcome` | You joined. The players with their `name` and `state` (`ludport_next_player`), `m->shared`, and in `m->data` your id (`you`), `room` and `host` |
| `state` | What changed: players (`ludport_next_player`) or `m->shared`. `m->from` is who changed it |
| `msg` | An event: `m->name`, `m->data`, `m->from` and `m->from_number` |
| `joined`, `left` | In `m->data`: `player`, an object with `id` and `name` for `joined`, the id for `left`. `ludport_player_number` gives the number |
| `error` | In `m->data`: `code`, `message`, `fix`, and `fatal` when the connection closes |
| `host`, `away`, `back` | With the full game, in `m->data`: `host` (the new host's id) or `player` |

Ignore types you don't know: later servers may add some.

`ludport_psp.h` (PSP only): `ludport_psp_wifi_connect_any(timeout_ms, &keep_going, &used)` starts the network modules
and connects with the first saved connection that works, trying USB networking
([pspkit-usbnet](https://github.com/chriopter/pspkit-usbnet)) first when its gateway answers;
`ludport_psp_wifi_connect(connection, timeout_ms, &keep_going)` uses one saved connection;
`ludport_psp_wifi_last_attempt(&state, &error)` tells you how far a failed attempt got; `ludport_psp_error_message` and
`ludport_psp_error_fix` give the player a plain explanation when it fails; `ludport_psp_wifi_switch_on()` reads the WLAN
switch; `ludport_psp_wifi_disconnect()` leaves the network and `ludport_psp_wifi_wait_disconnected(timeout_ms,
&keep_going)` waits until that is done; `ludport_psp_net_term` stops the network.

### Waiting in line for a full game

By default a player gets an error when the game is full. Turn on "Let players wait in line when the game is full" in the
game's settings (`waitingLine`), and they can wait for a place instead. When a place comes free it is held for 15
seconds. With the session that is one option:

```c
o.wait_in_line = 1;                                     /* before ludport_session_start */
```

While there is a line the state is `LUDPORT_SESSION_WAITING`. `ludport_session_problem()` says "The game is full. You are
number 3 in line.", so a game that shows it needs nothing more; `ludport_session_line_place()` is the number for a text of
your own. When it is the player's turn, the session joins and the state becomes `LUDPORT_SESSION_ONLINE`. A lost
connection keeps the place for 30 seconds, and the session comes back to it by itself.

- To ask first ("It's your turn. Press X to join"), also set `o.confirm_turn = 1`. The state is then
  `LUDPORT_SESSION_YOUR_TURN` until you call `ludport_session_take_seat()`. Without it in time the state is
  `LUDPORT_SESSION_FAILED`, with the code `TURN_MISSED`.
- Give the player a button to stop waiting: `ludport_session_stop()`. The next one in line then moves up at once.

Without the session:

```c
ludport_wait_in_line(&c, NULL);                         /* before ludport_register */
ludport_register(&c, "pk_...", "PSP Player", NULL);

/* every frame, together with ludport_poll */
if (ludport_line_place(&c)) show("You're number %d in line", ludport_line_place(&c));
if (ludport_is_my_turn(&c)) ludport_take_seat(&c);      /* then "welcome", as in any join */
```

Take the place at once as above, or let the player press a button first; the "turn" message has the number of `seconds`.
Later than that, the player gets the error `TURN_MISSED` and joins again at
the back.

- Keep calling `ludport_poll` while waiting. It pings by itself. The usual errors still come when the game has no waiting
  line or when the line is full.
- `ludport_leave(&c)` gives the place up. When the connection drops it is kept for 30 seconds: copy
  `ludport_line_ticket(&c)`, connect again and pass the copy to `ludport_wait_in_line`. Do the same when
  `ROOM_ON_OTHER_SERVER` sends the player to another server.
- With the secure connection set `wait_in_line` in the options. `ludport_secure_connect` then returns
  `LUDPORT_SECURE_WAITING` instead of `LUDPORT_SECURE_OK` when there is a line; go on with the calls above.

### The full game on a plaintext connection (new in 0.6.0)

Many homebrew games handle nothing private. Turn on "Give these players the full game" in the game's settings
(`plaintextFullPlayers`, next to `allowPlaintextTcp`), and plaintext players can be host, send to one player and keep
their place after a dropout. **The trade-off:** the traffic isn't encrypted, so someone on the same network could read or
change it, act as that player, or take over the place of a player who dropped out. Don't use it for anything private or
valuable. Saved data, leaderboards and a lasting player still need the secure connection.

The [session](#use) does the dropouts below by itself: a player who returns in time gets the same place back. For the host
role and messages to one player use `ludport_session_is_host()` and `ludport_session_send_to()`. The rest of this section is
for games without the session.

**Host.** The player who has been connected longest is host. When the host leaves or drops out, the next one takes over
at once and your callback gets `host`; `ludport_is_host(&c)` is already up to date then.

```c
if (ludport_is_host(&c)) move_the_enemies();
else ludport_send_to(&c, LUDPORT_TO_HOST, "hit", &v);   /* no need to know who the host is */
```

The errors `UNKNOWN_PLAYER` (nobody there) and `PLAYER_AWAY` (connection lost for now) don't close the connection.

**Dropouts.** Call `ludport_hold_seat(&c)` before `ludport_register`. When the connection drops, the server keeps this
player's id, name and state for 30 seconds:

```c
if (ludport_poll(&c, on_message, NULL, 0) < 0) {
    int r = ludport_reconnect(&c);          /* same server; waits up to 3 seconds */
    if (r == LUDPORT_NO_SEAT) join_again(); /* ludport_connect and ludport_register: a new player */
    else if (r < 0) retry_at = now + 2000;  /* not reachable: the place may still be there, try again */
}                                           /* 0: a new "welcome" follows, for the same player */
```

If the 30 seconds are over, the answer is the error `REJOIN_FAILED`, the connection closes and the next
`ludport_reconnect` returns `LUDPORT_NO_SEAT`. The others get `away`, and then `back` or `left`: show that player greyed
out in between. `ludport_leave(&c)`, or `ludport_close(&c)` while the connection works, gives the place up at once.

- With a held place `ludport_poll` pings every 5 seconds and returns -1 when the server doesn't answer for 8. Keep
  calling it, also in menus and while loading: after 15 seconds of silence the server takes the player for lost.
- The place opens with a token that works once, on that server and for that player only. The library keeps it and blanks
  it in the `welcome` your callback gets. If you use `ludport_rejoin_token` yourself, never print or log it.
- Without `ludport_hold_seat`, with the setting off, or with an older server, a dropped player leaves at once, as before.

### Regions

Your game needs the address of one Ludport server, not a list. When a player joins without a room code and that server
is on another continent, it can answer with the error `ROOM_ON_OTHER_SERVER` and the `route` of a closer one. It only
does so when your game's regions are automatic or several, and the closer server has space and the same kind of port.
The session follows it by itself (set `stay_here = 1` in its options if your game picks the server). Without the session,
follow the route once:

```c
static char next_host[64];
static unsigned short next_port;   /* set: close this connection and join there */
static int redirected;             /* 0 at the start of every join; one redirect is enough */

/* in on_message */
if (strcmp(m->type, "error") == 0 && !redirected &&
    ludport_error_route(m, next_host, sizeof(next_host), &next_port, NULL, 0) == 0) {
    redirected = 1;                /* not a failure: nothing to show the player */
    return;
}
```

Then `ludport_close`, and `ludport_connect`, `ludport_wait_challenge` and `ludport_register` again with `next_host` and
`next_port`. That server accepts the player.

Players stay on the first server when it is on their continent, when no closer server can take them or when their
location isn't known. With a room code they go to that room's server.

**Your game picks the server itself?** Call `ludport_stay_here(&c)` between `ludport_connect` and `ludport_register`
(for the secure connection, set `stay_here = 1` in `ludport_secure_options`). It adds `"region": "here"` to the hello,
and the player isn't sent to a closer server. A server that can't take the player at all still answers with an error.
Servers that don't know the field ignore it.

### Errors

Every error from the server has a `code`, a plain `message` and a `fix`. Show the message and the fix to the player.
Some you can retry, others need a change to the game's settings:

- `RATE_LIMITED`, `DATA_RATE_LIMITED`: you sent too much; send less often.
- `TRANSPORT_NOT_ALLOWED`: the game doesn't allow plaintext TCP (see [Before you start](#before-you-start-plaintext-tcp)).
- `GAME_NOT_FOUND`: wrong public key.
- `ROOM_ON_OTHER_SERVER`, `REGION_NOT_ALLOWED`: if `ludport_error_route` finds a route, reconnect once to that host and
  port (see [Regions](#regions)). Without a route, show the message and the fix.
- `UNSUPPORTED_VERSION`: this library is too old for the server; update it.

The session retries and follows routes by itself, and gives you the texts in `ludport_session_problem()` and
`ludport_session_fix()`.

Without the session: when the connection drops, reconnect after a short wait that grows with each failure (for example 2, 4, 8 seconds, up
to 30). Each reconnect is a new guest, unless the server [holds the place](#the-full-game-on-a-plaintext-connection-new-in-060).

## Sample game: Dot Tag

`psp/` is a complete game: every player is a dot, and PSP and browser players see each other move.

```sh
make -C psp        # psp/EBOOT.PBP
```

Copy `psp/ludport.cfg.example` to `ludport.cfg` next to `EBOOT.PBP` and set `host`, `port` and `key` (your game's
public key). Then:

- **PSP:** copy `EBOOT.PBP` and `ludport.cfg` to `ms0:/PSP/GAME/DOTTAG/`. Needs custom firmware for homebrew and a
  connection saved in Settings > Network Settings.
- **PPSSPP:** put the same two files in `memstick/PSP/GAME/DOTTAG/`, turn on Settings > Networking > Enable
  networking/WLAN, then open the game from the Games tab.

D-pad or analog stick to move, START to quit. Dot Tag sends its position at most 20 times a second and only when it
moves. It uses the session, so it has one thread and no locks: copy its shape. In a game that gives plaintext players
[the full game](#the-full-game-on-a-plaintext-connection-new-in-060) it takes its place back after a dropout, shows who is away in
grey and whether you are host, and X waves at the host.

With `connection=secure` and a saved-data game, Dot Tag also keeps persistent progress with Ludport: "Visits" (how
many launches this player has had) and where the dot was last left. It loads them once it is in a room, with
`ludport_data_update` in a session job (a failed load is shown and never overwritten with defaults) and saves at milestones - launch,
quit (START) and every 60 seconds online - never every frame. A save message appears while the HTTPS call runs.

### Sample: Ludport Codes (`psp/codes/`)

A second small sample shows the code screens on a PSP: make a move code to type on another device, enter a move or
recovery code with the PSP's on-screen keyboard (`SceUtilityOsk`), create and confirm a new recovery code, and list
and remove devices. It shares the player with Dot Tag (`ms0:/PSP/GAME/ludport/player-<hash>.txt`) and the same `ludport.cfg` (only `key`, `api` and
`api_ca` are used). Build it after the secure library: `cd psp/codes && make`. See [psp/codes/README.md](psp/codes/README.md).

## Testing

`make test` builds the library on Linux or macOS and runs its tests against a fake server: reading and writing values (with
damaged and random messages), the guest
join (no player secret, proof or token is ever sent or kept), error routes, keepalive pings, and held places with their
rejoin token. The session is tested against servers that connect slowly, never answer, go silent, restart, are full, redirect
or stop reading, with stops in every state. `make` also builds
`build/ludport_demo`, which joins a game from a computer:

```sh
make && ./build/ludport_demo <host> <plaintext port> <public key> [seconds] [room]
```

Dot Tag and the session are also checked in PPSSPP on a local Ludport server. An earlier build of the session ran on one real PSP (PSP-3000, plaintext, 22 Dec 2026): it noticed lost Wi-Fi, came back by itself, and no call took longer than 0.33 ms. That build came
back slowly; the faster reconnect in 0.7.0 has only run on a computer and in the emulator, where Wi-Fi was lost ten times in
a row. Dot Tag's secure build and Ludport Codes have run on one real PSP so far; reports are welcome.

The secure library and saved data have their own host tests (after `sh third_party/fetch.sh`):

```sh
make -f Makefile.secure test                  # test_secure + test_data (store, storage failures, input checks)
make -f Makefile.secure build/test_data_net build/test_data_live
# then the repository's saved-data test driver (tests/native-devices/psp-data/run.ts in the source repo):
# 30 scripted HTTPS scenarios + a live local Ludport stack
```

## License

Your game can use this library free of charge, whether you sell the game or give it away, as long as the library connects
it to Ludport. You may change the library for your game. Using it with another service, building a competing service from it
or publishing it as your own library is not allowed.

Games released under the GPL can use it too: take it under the GPL (version 2 or later) instead.

[LICENSE](LICENSE) has the full text of the Ludport Library License 1.0, and [LICENSE-GPL](LICENSE-GPL) that of the GPL.
Samples and code examples are yours to copy, without conditions.

The optional [secure connection](SECURE.md) is built with two libraries by others, which `third_party/fetch.sh` downloads:
Mbed TLS (Apache-2.0 or GPL-2.0-or-later) and jitterentropy (BSD-3-Clause or GPL-2.0). Both can be used in either kind of
game. A game that contains them has to include their notices: `third_party/mbedtls/LICENSE` and
`third_party/jitterentropy/LICENSE`.

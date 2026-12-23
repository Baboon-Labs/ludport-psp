# Ludport Codes for PSP

A small sample for the saved-data identity calls in `ludport_data.h`: moving a player between
devices and keeping it safe. It shares the player and the `ludport.cfg` format with Dot Tag: both use
`ludport_store_player_for_game("ms0:/PSP/GAME/ludport", key, "ludport_player.txt", ...)`, which gives one file per
game, `ms0:/PSP/GAME/ludport/player-<hash>.txt` - the same file from `PSP/GAME/DOTTAG` and `PSP/GAME/LUDCODES` for
the same game, so a player moved here is the same player Dot Tag plays as. Another game's file is never mixed or
overwritten, and an old `ludport_player.txt` next to `EBOOT.PBP` is moved into the shared folder on first launch.

| Status | What |
| --- | --- |
| Host-tested | the calls it uses are covered by the library's mock and live suites (the screens themselves are built, not run on hardware yet) |
| Verified in PPSSPP (test-only build, `EMULATOR_TEST=1`) | boots, resolves the shared player file and signs in as the same player Dot Tag created in another game folder |
| Not yet verified | the on-screen keyboard and the screens on a real PSP |

## Build

Build the secure library first (in the library folder: `sh third_party/fetch.sh && make -f Makefile.secure PSP=1`), then:

```sh
make    # EBOOT.PBP (Ludport Codes)
```

Copy `EBOOT.PBP` and a `ludport.cfg` to `ms0:/PSP/GAME/LUDCODES/` (or `memstick/PSP/GAME/LUDCODES/` in PPSSPP):

```
key=pk_YOUR_GAME_PUBLIC_KEY
# optional, for your own test server:
# api=localhost:8443
# api_ca=test-cert.pem
```

The game needs saved data switched on (`savedData: true`). Keep `api` empty for `api.ludport.com:443`; `api_ca` (or
`ca`) replaces the built-in roots for a local test server, with the same strict checks.

## Screens and controls

- **Move to another device:** makes a short code (`ABCD-EFGH`, 15 minutes, single use) to type on the other device.
- **Enter a code:** opens the PSP's on-screen keyboard (`SceUtilityOsk`) for a move or recovery code. A redemption
  shows the player's new recovery code when the old one was used up.
- **New recovery code:** makes a 12-symbol code (`ABCD-EFGH-JKLM`), shows it once, and confirms it (it replaces the previous one) only
  after you press X to say you have kept it.
- **Devices:** lists this player's devices, marks this one with `*`, and removes the one you pick with X
  after asking once more.

D-pad up/down to choose, X (CROSS) to pick, O (CIRCLE) to go back, START to quit. Every error shows its message and
fix from the library; codes are never written to the Memory Stick (only a random request id for an unfinished
redemption) and the player file itself is not encrypted - see [DATA.md](../DATA.md).

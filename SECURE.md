# Secure connection for PSP (TLS 1.3)

`ludport_secure.h` adds an encrypted connection to the PSP library. It is TLS 1.3 to a game server's TLS port (8790),
with strict certificate checks and a player identity that lasts between launches. It also adds HTTPS requests to the
Ludport HTTP API for data calls (used by `ludport_data.h`: saved data, game configuration and player codes - see
[DATA.md](DATA.md)). Plaintext guests (`ludport_connect`, port 8789) do not change, and the library never falls back
to them on its own.

**Status: verified on one real PSP.** On 21 Dec 2026 one real PSP passed the randomness assessment and
the crypto self-tests, and made 6 of 6 secure connections over Wi-Fi to a live Ludport game server.

| | State |
| --- | --- |
| Implemented | TLS 1.3 client (Mbed TLS 4.1.2), jitterentropy 3.7.0 randomness with its health tests, strict certificate checks, `PSP_CLOCK_WRONG`, saved player with HMAC proof, session resumption, HTTPS requests, emulator handling |
| Tested on a computer | 8 host tests against a local Ludport server, and `build/test_secure` |
| Tested in PPSSPP 1.20.4 | A normal secure build refuses to connect in stock PPSSPP, and joins in a PPSSPP with the proposed host-randomness change. It comes back as the saved player and refuses a wrong root |
| Verified on a real PSP (21 Dec 2026) | Randomness start and health tests, SP 800-90B on 1,000,000 samples, crypto timings at 222 and 333 MHz, the four Let's Encrypt chains, RTC in UTC (`time()` there shows 1970), 6 of 6 secure connections and joins over Wi-Fi to a live game server (TLS 1.3, ChaCha20-Poly1305, resumption), and 6 of 6 over a USB cable with the pspkit-usbnet plugin (a test build that picks the connection the same way) |
| Not yet verified | Other PSP models, HTTPS data calls from a PSP on hardware (host- and PPSSPP-tested only so far), the longer Wi-Fi wait in `ludport_psp_wifi_connect` on hardware |

## Build

```sh
sh third_party/fetch.sh                 # once: Mbed TLS 4.1.2 and jitterentropy 3.7.0, pinned and checked
make -f Makefile.secure                 # computer: build/libludport_secure.a, test_secure, ludport_secure_demo
make -f Makefile.secure PSP=1           # PSP: build-psp/libludport_secure.a (pspdev toolchain)
make -C psp SECURE=1                    # Dot Tag with connection=secure
```

A game links `libludport_secure.a` before the plaintext library sources and adds `-lpsprtc`. Never list the pspnet
libraries in a PSP Makefile's `LIBS` (see the main README). `fetch.sh` checks the Mbed TLS release archive's SHA-256
and jitterentropy's tag commit. The downloaded sources stay out of git. A game that contains them has to include their
notices: see [License](README.md#license).

Size and memory, measured on builds (not on a PSP):

| | |
| --- | --- |
| Dot Tag EBOOT | 232 KB plaintext, 553 KB with the secure connection |
| Mbed TLS heap | 39 KB peak during a handshake (PPSSPP, counted by the library) |
| Receive buffer | 64 KB while connected (welcome snapshots can be 64 KiB) |

## Use

The game connection is described in the comment at the top of `ludport_secure.h`. The HTTPS client:

```c
char body[4096];
ludport_https_request rq;
ludport_https_response rs = {0};
ludport_https_request_init(&rq);
rq.host = "api.ludport.com";
rq.path = "/v1/...";
rs.body = body;
rs.body_size = sizeof(body);
if (ludport_https_send(&rq, &rs) == LUDPORT_SECURE_OK) { /* rs.status, rs.body */ }
```

Every error has a code, a message and a fix (`ludport_secure_error_code`, `_message`, `_fix`), ready to show to the
player.

## What it guarantees

- **Encrypted or nothing.** TLS 1.3 only, with ChaCha20-Poly1305 or AES-128-GCM and X25519, P-256 or P-384. If the
  randomness, the clock, the certificate or the handshake fails, the call returns an error. It never retries over
  plaintext, and it never offers TLS 1.2.
- **The server proves its name.** The chain must reach a built-in root, with the requested host name, and be valid
  now. Game servers are checked against Let's Encrypt (ISRG Root X1, X2, YE and YR). The API also accepts Google Trust
  Services R1 and R4 and the SSL.com roots, because Cloudflare uses them. There is no "accept anyway". `ca_pem`
  replaces the roots for local test servers, and the checks stay just as strict.
- **A wrong clock is named.** A device date before the library's build date, or a chain that fails only on its dates,
  returns `PSP_CLOCK_WRONG` along with the date the PSP shows. UTC comes from the RTC (`sceRtcGetCurrentTick`),
  because `time()` on a PSP follows the local time setting.
- **The player secret is sent once.** The server sends it once and the library saves it to `player_file`. It never
  goes back over the network: later joins prove it with HMAC-SHA256 over the server's one-time challenge. If the
  server rejects a saved player, the file stays as it is. The game is told whether starting a new player is allowed
  (`newPlayerAllowed`), and `ludport_secure_start_new_player` keeps the old file as `.old`. The file is plain text on
  the Memory Stick (see DATA.md, "What the storage protects and what it does not"). Writes go to `player_file.tmp`,
  are read back and compared, the old file moves to `.bak`, the new one is renamed in and read back; a damaged or
  missing file is repaired from a verified `.bak`/`.tmp` when possible. The saved-data module uses the same file and
  the same store (`ludport_store.c`).
- **HTTPS requests** (`ludport_https_send`, `ludport_https_request`) take an `idempotency_key` (sent as
  `Idempotency-Key`) for retry-safe writes, and may reuse `res.body` as the request body: the request is sent before
  the answer is read into it.
- **Threading:** the secure library's TLS state and random source are not thread-safe. Call it from one thread at a
  time. The session (`ludport_session.h`, `options.secure = ludport_session_use_secure()`) does that for you: it connects on
  its own thread, and runs your saves there with `ludport_session_run` (DATA.md, "Keeping the game responsive on a PSP").

## Randomness on a PSP

User-mode PSP homebrew has no good random source. pspsdk's `getentropy()` is a Mersenne Twister seeded from the
current second, so this library never uses it. Keys come from **jitterentropy** instead. It measures timing noise
in memory and SHA-3 loops on the CPU and conditions it into full-entropy output, in an SP 800-90B design.
`ludport_entropy.c` feeds that output to Mbed TLS's random generator (CTR_DRBG, AES-256).

- The FIPS mode of jitterentropy is forced on. Its start-up and continuous health tests (repetition count,
  adaptive proportion) are enforced, and any failure fails the connection with `SECURE_NO_RANDOMNESS`.
- The timer is `sceKernelGetSystemTimeWide`, which counts microseconds. The oversampling rate is 8 on a PSP and 3
  (the default) on computers, until hardware data shows what a PSP needs.
- Seeding takes two jitterentropy collections, not eight. The entropy module polls 32 bytes at a time
  (`secure/ludport_entropy_gather.c`) into a SHA-256 accumulator.
- jitterentropy is built with `-O0`, except its SHA-3, which is built with `-O2` in both the library and the recorder.
- Start-up cost on a real PSP: 6.2 s of self-test plus 5.3 s of first seed, once per launch, behind a "Preparing a
  secure connection..." screen. With osr 3 it would be about 2.5 times shorter (see the decision rule below).

### Emulators

PPSSPP's PSP clock counts emulated CPU cycles, so the noise is largely predictable there. On 1,000,000 PPSSPP samples
the NIST assessment gives **0.16 bits per sample**, with repeating 704-bit sequences, while jitterentropy's own health
tests still pass. So in an emulator the library does not use jitterentropy at all:

- **PPSSPP with host randomness** (`kemulator:` request `GET_RANDOM`, 0x40): keys come from the host computer's
  secure random generator. This is a proposed PPSSPP change, drafted with the library, and not in any PPSSPP release
  yet. The request returns the number of bytes it filled. Older PPSSPP versions return 0 without writing anything, so
  only a full answer counts, and two reads must differ.
- **Any other PPSSPP**: `ludport_secure_init` returns `SECURE_EMULATOR_UNSUPPORTED`. The player can still join as a
  plaintext guest if the game allows it.
- A real PSP has no `kemulator:` device. Other emulators can't be detected this way.

Automated emulator tests on a stock PPSSPP link a separate library built with
`make -f Makefile.secure PSP=1 EMULATOR_TEST=1` (`LUDPORT_TEST_ONLY_INSECURE_EMULATOR`). Dot Tag shows "TEST BUILD"
on that build. Never give that EBOOT to players. Our automated tests cover all three cases: refused on a stock PPSSPP,
joined on a PPSSPP with the change, and the test-only build.

### Randomness evidence

The method is NIST SP 800-90B (`ea_non_iid` and `ea_restart` from
<https://github.com/usnistgov/SP800-90B_EntropyAssessment>). It runs on raw time deltas before any conditioning, reduced to
their lowest 8 bits with jitterentropy's `extractlsb`. jitterentropy needs at least `1/osr` bits per sample.

| Where | Samples | Min-entropy per sample | Verdict |
| --- | --- | --- | --- |
| Computer, x86-64 (measured) | 1,000,000 | 4.28 bits (non-IID). Restart test 1,000 x 1,000 passed, H_r 5.36, H_c 6.22 | Passes for osr 3 (needs 0.33) |
| PPSSPP 1.20.4 headless (emulator) | 1,000,000 | 0.16 bits | Not used: host randomness or refusal (see Emulators) |
| Real PSP (measured 21 Dec 2026, model not recorded) | 1,000 x 1,000 restart set | **1.42 bits** (non-IID on the whole set). Restart test passed, H_r 1.86, H_c 2.00 | Passes osr 8 (needs 0.125) and osr 3 (needs 0.33) |
| Other PSP models | not yet | not yet | One more model before lowering osr |

To record and assess on a PSP:

```sh
# On the PSP: securetest, SQUARE (jent-raw.txt) and CIRCLE (jent-restart.txt). Then, on a computer:
third_party/jitterentropy/tests/raw-entropy/validation-runtime/extractlsb jent-raw.txt raw.data 1000000 FF
ea_non_iid -i -a -v raw.data 8
extractlsb jent-restart.txt restart.data 1000000 FF
ea_restart -n -v restart.data 8 <min-entropy from ea_non_iid>
```

The decision rule: keep osr 8 if a PSP gives at least 0.125 bits, with margin. Lower it to 3 (a start-up about 2.5
times faster) only if every PSP model tested gives at least 0.5 bits. If a model gives less than 0.125 bits, the
secure connection is refused on that model.

## Measurements

| What | Value | Kind |
| --- | --- | --- |
| Full handshake, 222 MHz (RSA-2048 intermediate, P-256 server key) | 560 ms; 670 ms with the join | PPSSPP, emulated time |
| Resumed handshake, 222 / 333 MHz | 175 / 125 ms | PPSSPP, emulated time |
| Chain check E7 / R12 / YE1 / YR1 at 222 MHz | 511 / 132 / 507 / 125 ms | PPSSPP, emulated time |
| X25519, P-256 verify at 222 MHz | 72 ms, 327 ms | PPSSPP, emulated time |
| Randomness start at 222 MHz | 11.3 s (7.0 s self-test, 4.3 s seed) | PPSSPP, emulated time |
| Randomness start (once per launch) | 11.4 s (6.2 s self-test, 5.3 s seed) | Real PSP |
| X25519, P-256 verify at 222 / 333 MHz | 116 / 77 ms, 497 / 329 ms | Real PSP |
| Chain check E7 / R12 at 222 MHz (YE1 / YR1 the same) | 742 / 205 ms; 492 / 136 ms at 333 MHz | Real PSP |
| ChaCha20-Poly1305 1 KB at 222 / 333 MHz | 697 / 463 us | Real PSP |
| Full handshake to a live game server, 222 MHz | 2.3 s; 4.3 s with TCP connect and join | Real PSP over Wi-Fi |
| Resumed handshake, 222 / 333 MHz | 470 / 390 ms; about 1.5 s with connect and join | Real PSP over Wi-Fi |
| TLS heap peak | 44 KB | Real PSP |

PPSSPP counts about one cycle per instruction, and a real Allegrex stalls on cache misses: the real PSP measured about
1.45 times slower than the emulated figures, except the randomness start, which took the same time.

## Hardware test (PSP)

`psp/securetest` builds "Ludport Secure Test" (`make -C psp/securetest` after the PSP library build). Copy its
`EBOOT.PBP` to `ms0:/PSP/GAME/SECTEST/`. Add a `ludport.cfg` with `host`, `port=8790` and `key` for the connection
tests. Results go to the screen and to `results.txt`:

- **X:** start-up, CPU timings and chain checks at 222 and 333 MHz, then 3 secure connections at each speed (the 2nd
  and 3rd are resumed).
- **SQUARE:** 1,000,000 raw samples to `jent-raw.txt` (about 10 minutes, keep the PSP plugged in).
- **CIRCLE:** the restart test to `jent-restart.txt` (about as long again).
- **TRIANGLE:** RTC in UTC next to `time()`, which shows whether `time()` is local time.

## Known limits

- The limits are a browser player's: 30 messages and 16 KB per second, up to 60 messages and 32 KB for games with fast
  updates. The library sends messages of up to 2 KB, as on plaintext, and receives up to 16 KB (a welcome up to 64 KB;
  what a room holds beyond that follows in messages of up to 16 KB).
- Connecting blocks the game loop for the handshake (2.3 s for the first one on a real PSP, about 0.5 s resumed).
  Start-up blocks for the randomness self-test once per launch.
- The roots are built in: ISRG X1 expires in 2035 and the others between 2036 and 2046. A root change needs a new
  library build in each game.
- No revocation checks. Let's Encrypt has ended OCSP, and its certificates last 90 days or less.
- One resumable session per server kind (a game server and the API), kept in memory only.
- HTTPS: one request per connection, HTTP/1.1, and the response must fit in the caller's buffer.

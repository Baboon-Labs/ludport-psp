/*
 * Dot Tag for PSP (free to copy: see LICENSE, section 5): a complete sample game for the Ludport C client. Players on a PSP and in a browser game
 * (or another PSP) share a room and see each other move.
 *
 * It uses the session (ludport_session.h): joining Wi-Fi, connecting, reconnecting and saving all happen on the
 * library's own thread. This file has one thread, the main loop, and no locks. Copy its shape:
 *
 *   start -> every frame: update, read the pad, send what changed, draw -> shutdown
 *
 * Settings come from ludport.cfg next to EBOOT.PBP (see ludport.cfg.example). Two ways to connect, chosen there:
 * - connection=plaintext (the default): plaintext TCP to the server's guest port (8789). The game must allow
 *   plaintext TCP (allowPlaintextTcp). Each launch joins as a new guest; no player secret ever crosses plaintext.
 * - connection=secure (builds made with `make SECURE=1`): TLS 1.3 to the server's TLS port (8790). The player is
 *   saved in the shared player file (see below) and comes back on the next launch. With a saved-data game it also
 *   keeps progress with Ludport (ludport_data.h): "Visits" (how many times this player launched the game) and where
 *   the dot was last left, loaded after joining and saved at milestones (every 60 seconds online, and on START),
 *   never every frame.
 * One never falls back to the other.
 *
 * Saves are jobs for the session's thread (ludport_session_run), because the secure library allows one thread at a
 * time and a save can take seconds. A job gets a copy of what it needs and hands back its result; only then, in
 * update(), does the game look at it.
 *
 * The player file is shared per game on the Memory Stick: ms0:/PSP/GAME/ludport/player-<hash of the public key>.txt,
 * so Dot Tag and Ludport Codes (and any other Ludport app) on the same card and game use ONE player. A player file
 * next to EBOOT.PBP from an older version is moved into that folder on first launch.
 *
 * In a game with plaintextFullPlayers on, a plaintext player gets their place back when they return within 30 seconds of a
 * dropout (the session does that by itself), can be the room's host, and waves at the host with X.
 *
 * Controls: D-pad or analog stick to move, X to wave at the host or to try again after an error, START to quit.
 */
#include <pspctrl.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspkernel.h>
#include <pspsdk.h>
#include <psputility.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_session.h"
#ifdef LUDPORT_SECURE
#include "ludport_data.h"
#include "ludport_json.h" /* for the saved progress */
#include "ludport_secure.h"
#include "ludport_store.h"
#define PLAYER_DIR "ms0:/PSP/GAME/ludport" /* shared by Ludport apps on this Memory Stick, one file per game */
#define PLAYER_FILE "ludport_player.txt"   /* older location next to EBOOT.PBP: moved into PLAYER_DIR on first run */
#define PERIODIC_SAVE_US 60000000LL        /* while online: one save a minute at most */
#define FINAL_SAVE_US 3000000LL            /* how long START waits for the final save */
#endif

PSP_MODULE_INFO("DotTag", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define CONFIG_FILE "ludport.cfg"

/* The browser game's world is 640x400; it is scaled to fit the PSP's 480x272 screen. */
#define WORLD_W 640
#define WORLD_H 400
#define SCREEN_W 480
#define SCREEN_H 272
#define FB_STRIDE 512
#define SCALE_NUM 68 /* 272 / 400 = 0.68 */
#define SCALE_DEN 100
#define FIELD_X ((SCREEN_W - WORLD_W * SCALE_NUM / SCALE_DEN) / 2)
#define SEND_INTERVAL_US 50000 /* 20 updates per second; the server allows 30 */
#define MAX_OTHERS 16

/* Colours are 0xAABBGGRR, matching the browser game's palette. */
#define COL_PAGE 0xFF181410
#define COL_FIELD 0xFF2B231B
#define COL_ME 0xFFF0C85E
#define COL_OTHER 0xFF5EA3F0
#define COL_TEXT 0xFFF3EEE8
#define COL_DIM 0xFFBFB09F
#define COL_ERROR 0xFF6B6BFF

typedef struct {
    char id[40];
    char name[24];
    int x, y, has_pos;
    int away; /* connection lost; the server holds the seat */
} other_t;

typedef struct {
    char host[64];
    int port;
    char key[80];
    char name[24];
    char room[24];
    int secure; /* connection=secure */
    char ca[48]; /* ca=FILE: trust this PEM file instead of the built-in roots (your own test server only) */
    char api[96]; /* api=HOST[:PORT] for saved data; empty uses api.ludport.com */
    char api_ca[48]; /* api_ca=FILE: PEM roots for the saved-data API; empty uses ca (or the built-in roots) */
} config_t;

static config_t cfg;
static volatile int running = 1; /* the only thing another thread touches: the HOME button's callback clears it */

/* The game. Only the main loop reads and writes it. */
static other_t others[MAX_OTHERS];
static int other_count = 0;
static char room_code[16] = "";
static char my_id[40] = "";
static int my_x = 320, my_y = 200;
static int must_send = 0;          /* our position changed since we last sent it */
static int full_game = 0;          /* the game gives plaintext players the full game (plaintextFullPlayers) */
static char waved[64] = "";        /* "Ana waves at you, the host." */
static const char *own_problem = "", *own_fix = ""; /* ours, before or instead of the session's */
static char progress_line[48] = ""; /* "Visits: N" once progress is loaded (secure builds) */
static u32 *vram;
static int draw_index = 0;

/* HOME > Quit. The main loop never waits for the network, so it sees this on its next frame and quits properly. */
static int exit_callback(int arg1, int arg2, void *common) {
    (void)arg1;
    (void)arg2;
    (void)common;
    running = 0;
    return 0;
}

static int callback_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    sceKernelRegisterExitCallback(sceKernelCreateCallback("Exit Callback", exit_callback, NULL));
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void) {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

static void show_own_problem(const char *problem, const char *fix) {
    own_problem = problem;
    own_fix = fix;
    printf("[ludport] %s %s\n", problem, fix);
}

/* ---------- settings ---------- */

static void trim(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ')) s[--n] = '\0';
}

static int load_config(void) {
    char line[160];
    FILE *f = fopen(CONFIG_FILE, "r");
    memset(&cfg, 0, sizeof(cfg));
    cfg.port = 8789;
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        trim(line);
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        trim(line);
        trim(eq + 1);
        if (strcmp(line, "host") == 0) snprintf(cfg.host, sizeof(cfg.host), "%s", eq + 1);
        else if (strcmp(line, "port") == 0) cfg.port = atoi(eq + 1);
        else if (strcmp(line, "key") == 0) snprintf(cfg.key, sizeof(cfg.key), "%s", eq + 1);
        else if (strcmp(line, "name") == 0) snprintf(cfg.name, sizeof(cfg.name), "%s", eq + 1);
        else if (strcmp(line, "room") == 0) snprintf(cfg.room, sizeof(cfg.room), "%s", eq + 1);
        else if (strcmp(line, "connection") == 0) cfg.secure = strcmp(eq + 1, "secure") == 0;
        else if (strcmp(line, "ca") == 0) snprintf(cfg.ca, sizeof(cfg.ca), "%s", eq + 1);
        else if (strcmp(line, "api") == 0) snprintf(cfg.api, sizeof(cfg.api), "%s", eq + 1);
        else if (strcmp(line, "api_ca") == 0) snprintf(cfg.api_ca, sizeof(cfg.api_ca), "%s", eq + 1);
    }
    fclose(f);
    if (!cfg.name[0] && sceUtilityGetSystemParamString(PSP_SYSTEMPARAM_ID_STRING_NICKNAME, cfg.name, sizeof(cfg.name)) != 0)
        snprintf(cfg.name, sizeof(cfg.name), "PSP");
    return cfg.host[0] && cfg.key[0] && cfg.port > 0 ? 0 : -1;
}

/* ---------- drawing ---------- */

static u32 *draw_buffer(void) { return vram + draw_index * FB_STRIDE * SCREEN_H; }

static void fill_rect(u32 *fb, int x0, int y0, int w, int h, u32 color) {
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y0 + h && y < SCREEN_H; y++)
        for (x = x0 < 0 ? 0 : x0; x < x0 + w && x < SCREEN_W; x++) fb[y * FB_STRIDE + x] = color;
}

static void to_screen(int wx, int wy, int *sx, int *sy) {
    *sx = FIELD_X + wx * SCALE_NUM / SCALE_DEN;
    *sy = wy * SCALE_NUM / SCALE_DEN;
}

static void draw_dot(u32 *fb, int wx, int wy, u32 color) {
    int cx, cy, x, y, r = 7;
    to_screen(wx, wy, &cx, &cy);
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++)
            if (x * x + y * y <= r * r && cx + x >= 0 && cx + x < SCREEN_W && cy + y >= 0 && cy + y < SCREEN_H)
                fb[(cy + y) * FB_STRIDE + cx + x] = color;
}

/* Draws ASCII text at a pixel position with the 8x8 debug font; other characters show as '?'. */
static void draw_text(int x, int y, u32 color, const char *s) {
    for (; *s && x < SCREEN_W - 8; s++, x += 8) {
        unsigned char ch = (unsigned char)*s;
        pspDebugScreenPutChar(x, y, color, ch >= 32 && ch < 127 ? ch : '?');
    }
}

/* Long texts (error fixes) take up to three lines. */
static void draw_wrapped(int x, int y, u32 color, const char *p) {
    char line[64];
    int row;
    for (row = 0; row < 3 && *p; row++) {
        int n = (int)strlen(p) > 52 ? 52 : (int)strlen(p);
        if (n == 52)
            while (n > 30 && p[n] != ' ') n--;
        snprintf(line, sizeof(line), "%.*s", n, p);
        draw_text(x, y + row * 10, color, line);
        p += n;
        while (*p == ' ') p++;
    }
}

#ifdef LUDPORT_SECURE
static int new_player_offered(void);
#endif

/* The two texts at the top: what is happening, and what the player can do. Returns 1 for the error colour. */
static int describe(char *text, size_t text_size, char *more, size_t more_size) {
    ludport_session_status state = ludport_session_state();
    const char *now = "";
    snprintf(more, more_size, "%s%s%s", state < LUDPORT_SESSION_ONLINE ? ludport_session_problem() : "",
             state < LUDPORT_SESSION_ONLINE && ludport_session_problem()[0] ? " " : "", ludport_session_fix());
    if (own_problem[0]) {
        snprintf(text, text_size, "%s", own_problem);
        snprintf(more, more_size, "%s", own_fix);
        return 1;
    }
    switch (state) {
    case LUDPORT_SESSION_ONLINE:
        if (other_count == 0) snprintf(text, text_size, "Online in room %s. Waiting for another player.", room_code);
        else snprintf(text, text_size, "Online in room %s. %d players.%s", room_code, other_count + 1,
                      ludport_session_is_host() ? " You are host." : "");
        snprintf(more, more_size, "%s", waved);
        return 0;
    case LUDPORT_SESSION_RECONNECTING:
    case LUDPORT_SESSION_FULL:
    case LUDPORT_SESSION_FAILED:
        snprintf(text, text_size, "%s", ludport_session_problem());
#ifdef LUDPORT_SECURE
        if (state == LUDPORT_SESSION_FAILED && strcmp(ludport_session_problem_code(), "PSP_CLOCK_WRONG") == 0)
            snprintf(more, more_size, "This PSP shows %s. %s", ludport_secure_device_date(), ludport_session_fix());
        else if (new_player_offered())
            snprintf(more, more_size, "Your saved player is kept. Press SQUARE to start as a new player instead.");
#endif
        return 1;
    case LUDPORT_SESSION_JOINING_WIFI: now = "Joining Wi-Fi..."; break;
    case LUDPORT_SESSION_CONNECTING:
        now = "Connecting...";
#ifdef LUDPORT_SECURE
        if (cfg.secure) now = "Connecting securely...";
        if (cfg.secure && !more[0]) snprintf(more, more_size, "The first time after starting the game takes about 15 seconds.");
#endif
        break;
    case LUDPORT_SESSION_JOINING_ROOM: now = "Joining a room..."; break;
    case LUDPORT_SESSION_WAITING:
    case LUDPORT_SESSION_YOUR_TURN: now = ludport_session_problem(); break;
    case LUDPORT_SESSION_OFF: break;
    }
    snprintf(text, text_size, "%s", now);
    return 0;
}

static int can_wave(void) { return full_game && !ludport_session_is_host(); }

static void render(const char *notice) {
    static char last[96] = "";
    u32 *fb = draw_buffer();
    char text[96], more[320];
    ludport_session_status state = ludport_session_state();
    int i, sx, sy, bad = describe(text, sizeof(text), more, sizeof(more));
    if (notice) {
        snprintf(text, sizeof(text), "%s", notice);
        more[0] = '\0';
        bad = 0;
    }
    if (strcmp(text, last) != 0) {
        const char *code = ludport_session_problem_code();
        snprintf(last, sizeof(last), "%s", text);
        printf("[ludport] %s%s%s%s%s\n", text, more[0] ? " " : "", more, code[0] ? " " : "", code);
    }
    fill_rect(fb, 0, 0, SCREEN_W, SCREEN_H, COL_PAGE);
    fill_rect(fb, FIELD_X, 0, WORLD_W * SCALE_NUM / SCALE_DEN, SCREEN_H, COL_FIELD);
    pspDebugScreenSetBase(fb);
    for (i = 0; i < other_count; i++) {
        if (!others[i].has_pos) continue;
        /* A player whose connection dropped stays where they were, greyed out, until they are back or gone. */
        draw_dot(fb, others[i].x, others[i].y, others[i].away ? COL_DIM : COL_OTHER);
        to_screen(others[i].x, others[i].y, &sx, &sy);
        draw_text(sx + 10, sy - 4, others[i].away ? COL_DIM : COL_OTHER, others[i].name);
    }
    if (room_code[0]) draw_dot(fb, my_x, my_y, COL_ME);
    draw_text(FIELD_X + 6, 6, bad ? COL_ERROR : COL_TEXT, text);
    draw_wrapped(FIELD_X + 6, 18, COL_DIM, more);
    if (state == LUDPORT_SESSION_FULL || state == LUDPORT_SESSION_FAILED)
        draw_text(FIELD_X + 6, SCREEN_H - 12, COL_DIM, "X: try again   START: quit");
    else
        draw_text(FIELD_X + 6, SCREEN_H - 12, COL_DIM, !room_code[0] ? "START: quit"
                  : can_wave() ? "D-pad or stick: move   X: wave at host   START: quit"
                               : "D-pad or stick: move   START: quit");
    if (progress_line[0]) draw_text(FIELD_X + 6, SCREEN_H - 24, COL_DIM, progress_line);
#ifdef LUDPORT_EMULATOR_TEST_BUILD
    draw_text(FIELD_X + 6, SCREEN_H - 36, COL_ERROR, "TEST BUILD: not secure, emulator tests only");
#endif
    sceKernelDcacheWritebackAll();
    sceDisplayWaitVblankStart();
    sceDisplaySetFrameBuf(fb, FB_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
    draw_index ^= 1;
}

/* ---------- players ---------- */

static other_t *find_other(const char *id, int create) {
    int i;
    if (strcmp(id, my_id) == 0) return NULL;
    for (i = 0; i < other_count; i++)
        if (strcmp(others[i].id, id) == 0) return &others[i];
    if (!create || other_count >= MAX_OTHERS) return NULL;
    memset(&others[other_count], 0, sizeof(other_t));
    snprintf(others[other_count].id, sizeof(others[0].id), "%s", id);
    snprintf(others[other_count].name, sizeof(others[0].name), "Player");
    return &others[other_count++];
}

static void apply_position(other_t *o, ludport_value state) {
    long x, y;
    if (!o) return;
    if (ludport_as_int(ludport_get(state, "x"), &x) == 0 && ludport_as_int(ludport_get(state, "y"), &y) == 0) {
        o->x = (int)x;
        o->y = (int)y;
        o->has_pos = 1;
    }
}

/* ---------- messages from the server; ludport_session_update() calls this on the main thread ---------- */

static void on_message(const ludport_message *m, void *user) {
    static SceInt64 last_state_log = 0;
    const char *type = m->type;
    char id[40];
    ludport_player p = {0};
    (void)user;
    if (strcmp(type, "welcome") == 0) {
        /* We just joined, for the first time or again after a lost connection: this is the whole room as it is now. */
        ludport_as_text(ludport_get(m->data, "you"), my_id, sizeof(my_id));
        ludport_as_text(ludport_get(m->data, "room"), room_code, sizeof(room_code));
        other_count = 0;
        while (ludport_next_player(m, &p)) {
            other_t *o = find_other(p.id, 1);
            if (!o) continue;
            ludport_as_text(p.name, o->name, sizeof(o->name));
            apply_position(o, p.state);
        }
        must_send = 1; /* the others don't know where we are yet */
        waved[0] = '\0';
        full_game = !cfg.secure && ludport_get(m->data, "rejoin").p != NULL; /* only then does a guest get a held place */
        printf("[ludport] joined room %s as %s with %d other player(s)\n", room_code, my_id, other_count);
    } else if (strcmp(type, "joined") == 0) {
        ludport_value player = ludport_get(m->data, "player");
        if (ludport_as_text(ludport_get(player, "id"), id, sizeof(id)) == 0) {
            other_t *o = find_other(id, 1);
            if (o) ludport_as_text(ludport_get(player, "name"), o->name, sizeof(o->name));
            printf("[ludport] %s joined (%s)\n", o ? o->name : id, id);
        }
    } else if (strcmp(type, "left") == 0) {
        if (ludport_as_text(ludport_get(m->data, "player"), id, sizeof(id)) == 0) {
            other_t *o = find_other(id, 0);
            if (o) {
                printf("[ludport] %s left\n", o->name);
                *o = others[--other_count];
            }
        }
    } else if (strcmp(type, "away") == 0 || strcmp(type, "back") == 0) {
        if (ludport_as_text(ludport_get(m->data, "player"), id, sizeof(id)) == 0) {
            other_t *o = find_other(id, 0);
            if (o) {
                o->away = type[0] == 'a';
                printf("[ludport] %s is %s\n", o->name, type);
            }
        }
    } else if (strcmp(type, "host") == 0) {
        printf("[ludport] %s\n", ludport_session_is_host() ? "this player is host now" : "another player is host now");
    } else if (strcmp(type, "msg") == 0) {
        /* A wave goes to the host only: ludport_session_send_to with LUDPORT_TO_HOST. */
        if (strcmp(m->name, "wave") == 0) {
            other_t *o = find_other(m->from, 0);
            if (o) {
                snprintf(waved, sizeof(waved), "%s waves at you, the host.", o->name);
                printf("[ludport] %s waves\n", o->name);
            }
        }
    } else if (strcmp(type, "state") == 0) {
        SceInt64 now = sceKernelGetSystemTimeWide();
        while (ludport_next_player(m, &p)) {
            other_t *o = find_other(p.id, 1);
            apply_position(o, p.state);
            /* Log at most twice a second so the emulator log stays readable. */
            if (o && o->has_pos && now - last_state_log > 500000) {
                printf("[ludport] %s is at (%d, %d)\n", o->name, o->x, o->y);
                last_state_log = now;
            }
        }
    } else if (strcmp(type, "error") == 0) {
        /* For the log only. When an error ends the connection, the session reconnects or shows it as its problem. */
        char code[40] = "", message[96] = "";
        ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
        ludport_as_text(ludport_get(m->data, "message"), message, sizeof(message));
        printf("[ludport] error %s: %s\n", code, message);
    }
}

/* ---------- going online ---------- */

#ifdef LUDPORT_SECURE
static char *ca_pem = NULL; /* contents of cfg.ca */
static char player_path[128];

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    char *buf = NULL;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && n < 65536 && fseek(f, 0, SEEK_SET) == 0) {
        buf = (char *)malloc((size_t)n + 1);
        if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) buf[n] = '\0';
        else {
            free(buf);
            buf = NULL;
        }
    }
    fclose(f);
    return buf;
}

/* One player file per game in a folder shared by every Ludport app on the Memory Stick; an old file next to
 * EBOOT.PBP is moved there (see ludport_store.h). */
static void resolve_player_path(void) {
    if (ludport_store_player_for_game(PLAYER_DIR, cfg.key, PLAYER_FILE, player_path, sizeof(player_path)) != 0)
        snprintf(player_path, sizeof(player_path), "%s", PLAYER_FILE);
    printf("[ludport] player file: %s\n", player_path);
}

/* The server refused this Memory Stick's saved player, and allows starting over with a new one. */
static int new_player_offered(void) {
    return ludport_session_state() == LUDPORT_SESSION_FAILED &&
           strcmp(ludport_session_problem_code(), "PLAYER_AUTH_FAILED") == 0 && ludport_secure_new_player_allowed();
}
#endif

static void go_online(void) {
    ludport_session_options o;
    int err;
    ludport_session_options_init(&o);
    o.public_key = cfg.key;
    o.name = cfg.name;
    o.room = cfg.room;
    o.servers[0].host = cfg.host;
    o.servers[0].port = (unsigned short)cfg.port;
    o.wait_in_line = 1; /* when the game is full, if its waitingLine setting is on */
#ifdef LUDPORT_SECURE
    if (cfg.secure) {
        o.secure = ludport_session_use_secure();
        o.player_file = player_path;
        o.ca_pem = ca_pem;
    }
#endif
    err = ludport_session_start(&o);
    if (err != LUDPORT_SESSION_OK) {
        printf("[ludport] session start: %d\n", err);
        show_own_problem("Could not start playing online.", "Quit and start the game again.");
    }
}

#ifdef LUDPORT_SECURE
/* ---------- saved progress ----------
 * progress_job runs on the session's thread and touches only this struct; the main loop fills it in before the job
 * and reads it after it, in progress_done. */

static struct {
    int busy;     /* a job is running: hands off the rest */
    int ready;    /* loaded this launch; 0 after a failed load or save */
    int loading;  /* this job loads and counts the visit; otherwise it saves */
    int last;     /* this job is the final save: the only one worth many tries */
    int x, y;     /* in: where the dot is. out, when loading: where it was left */
    int visits;
    int result;   /* LUDPORT_DATA_... */
    SceInt64 saved_at;
    ludport_data data;
    char work[4096];
} progress;

static const char *api_ca_file(void) { return cfg.api_ca[0] ? cfg.api_ca : (cfg.ca[0] ? cfg.ca : NULL); }

static int parse_api(char *host, size_t hn, unsigned short *port) {
    const char *colon;
    size_t i = 0, max = hn ? hn - 1 : 0;
    const char *src = cfg.api;
    *port = 443;
    if (!cfg.api[0]) {
        src = LUDPORT_DATA_DEFAULT_HOST;
    } else if ((colon = strchr(cfg.api, ':')) != NULL) {
        if ((size_t)(colon - cfg.api) < max) max = (size_t)(colon - cfg.api);
        *port = (unsigned short)atoi(colon + 1);
    }
    for (; src[i] && i < max; i++) host[i] = src[i];
    host[i] = '\0';
    return host[0] && *port ? 0 : -1;
}

/* Works out the new value from the stored one, so nothing another device saved is overwritten with defaults. */
static int progress_change(const char *current, char *next, size_t n, void *user) {
    double visits = 0, x = progress.x, y = progress.y;
    (void)user;
    if (current) {
        const char *pv = ludport_json_get(current, "visits"), *px = ludport_json_get(current, "x");
        const char *py = ludport_json_get(current, "y");
        if (pv) ludport_json_as_number(pv, &visits);
        if (progress.loading && px) ludport_json_as_number(px, &x);
        if (progress.loading && py) ludport_json_as_number(py, &y);
    }
    progress.visits = (int)visits + (progress.loading ? 1 : 0);
    progress.x = (int)x;
    progress.y = (int)y;
    snprintf(next, n, "{\"visits\":%d,\"x\":%d,\"y\":%d}", progress.visits, progress.x, progress.y);
    return 0;
}

static void progress_job(void *user) {
    char value[160], next[200];
    ludport_saved saved;
    (void)user;
    if (progress.loading) {
        ludport_secure_info info;
        ludport_secure_last_info(&info);
        printf("[ludport] secure connection: %s %s, handshake %lu ms, resumed %d\n", info.tls_version, info.cipher_suite,
               info.handshake_ms, info.resumed);
    }
    /* The minute save gives up after two attempts (it runs again next minute); the others use all five. */
    progress.data.opt.max_attempts = progress.loading || progress.last ? 0 : 2;
    progress.result = ludport_data_update(&progress.data, "progress", progress_change, NULL, value, sizeof(value), next,
                                          sizeof(next), &saved);
}

static void progress_done(void *user) {
    const char *code = ludport_data_error_code(&progress.data);
    (void)user;
    progress.busy = 0;
    progress.saved_at = sceKernelGetSystemTimeWide();
    if (progress.result != LUDPORT_DATA_OK) {
        printf("[ludport] progress %s failed: %s\n", progress.loading ? "load" : "save", code);
        /* Ludport's API didn't answer this minute: nothing is assumed saved, and the next minute tries again. */
        if (!progress.loading && strcmp(code, "SAVED_DATA_UNREACHABLE") == 0) return;
        /* Play on without saving. A failed load must never be followed by saving defaults over stored progress. */
        progress.ready = 0;
        snprintf(progress_line, sizeof(progress_line), "Progress not saved (%.24s)", code);
        return;
    }
    if (progress.loading) {
        progress.ready = 1;
        if (progress.x >= 10 && progress.x <= WORLD_W - 10 && progress.y >= 10 && progress.y <= WORLD_H - 10) {
            my_x = progress.x;
            my_y = progress.y;
            must_send = 1;
        }
        printf("[ludport] progress loaded: visits %d, player %s\n", progress.visits, ludport_data_player_id(&progress.data));
    } else {
        printf("[ludport] progress saved: visits %d\n", progress.visits);
    }
    snprintf(progress_line, sizeof(progress_line), "Visits: %d", progress.visits);
}

/* Returns 1 when the job is on its way. */
static int progress_start(int loading, int last) {
    if (progress.busy) return 0;
    progress.loading = loading;
    progress.last = last;
    progress.x = my_x;
    progress.y = my_y;
    progress.busy = ludport_session_run(progress_job, progress_done, NULL) == LUDPORT_SESSION_OK;
    return progress.busy;
}

/* Returns 0 when saving is set up (nothing is loaded yet). */
static int progress_prepare(void) {
    static char host[80];
    unsigned short port;
    ludport_data_options o;
    char *api_ca = NULL;
    if (parse_api(host, sizeof(host), &port) != 0) return -1;
    if (api_ca_file() && !(api_ca = read_text_file(api_ca_file()))) return -1;
    ludport_data_options_init(&o);
    o.public_key = cfg.key;
    o.host = host;
    o.port = port;
    o.ca_pem = api_ca;
    o.player_file = player_path; /* the same player as in the room */
    o.work = progress.work;
    o.work_size = sizeof(progress.work);
    o.on_wait = ludport_session_breathe; /* keeps the room going while a save waits for its next attempt */
    return ludport_data_init(&progress.data, &o) == LUDPORT_DATA_OK ? 0 : -1;
}

/* Called every frame while online. */
static void progress_frame(void) {
    static int asked = 0;
    if (!asked) asked = progress_start(1, 0);
    else if (progress.ready && sceKernelGetSystemTimeWide() - progress.saved_at >= PERIODIC_SAVE_US) progress_start(0, 0);
}

/* START: saves once more, but never holds the player up for long. */
static void progress_finish(void) {
    SceInt64 deadline = sceKernelGetSystemTimeWide() + FINAL_SAVE_US;
    int asked = 0;
    while (running && progress.ready && !(asked && !progress.busy) && sceKernelGetSystemTimeWide() < deadline) {
        if (!asked) asked = progress_start(0, 1);
        ludport_session_update(on_message, NULL);
        render("Saving progress...");
    }
    if (progress.busy) printf("[ludport] the final save did not finish in time; the earlier one stays\n");
}
#endif

/* Reads the settings and prepares what needs the Memory Stick. Returns 0 when we can go online. */
static int prepare(void) {
    if (load_config() != 0) {
        show_own_problem("Dot Tag needs settings.", "Copy ludport.cfg.example to ludport.cfg next to EBOOT.PBP and set host and key.");
        return -1;
    }
    if (!cfg.secure) return 0;
#ifdef LUDPORT_SECURE
    resolve_player_path();
    if ((cfg.ca[0] && !(ca_pem = read_text_file(cfg.ca))) || progress_prepare() != 0) {
        show_own_problem("Could not use the ca, api or api_ca line in ludport.cfg.",
                         "Remove those lines, or copy the files they name next to EBOOT.PBP.");
        return -1;
    }
    return 0;
#else
    show_own_problem("This build has no secure connection.", "Build Dot Tag with make SECURE=1, or set connection=plaintext.");
    return -1;
#endif
}

/* ---------- main loop ---------- */

static void move_me(const SceCtrlData *pad) {
    int dx = 0, dy = 0, x, y;
    if (pad->Buttons & PSP_CTRL_LEFT) dx -= 4;
    if (pad->Buttons & PSP_CTRL_RIGHT) dx += 4;
    if (pad->Buttons & PSP_CTRL_UP) dy -= 4;
    if (pad->Buttons & PSP_CTRL_DOWN) dy += 4;
    if (pad->Lx < 96 || pad->Lx > 160) dx += (pad->Lx - 128) / 24;
    if (pad->Ly < 96 || pad->Ly > 160) dy += (pad->Ly - 128) / 24;
    x = my_x + dx;
    y = my_y + dy;
    if (x < 10) x = 10;
    if (x > WORLD_W - 10) x = WORLD_W - 10;
    if (y < 10) y = 10;
    if (y > WORLD_H - 10) y = WORLD_H - 10;
    if (x != my_x || y != my_y) must_send = 1;
    my_x = x;
    my_y = y;
}

int main(void) {
    SceCtrlData pad;
    SceInt64 last_sent = 0, last_wave = 0;
    int can_play;

    pspSdkDisableFPUExceptions(); /* or a division by zero, or a number that is too large, ends the game */
    setup_callbacks();
    vram = (u32 *)(0x40000000 | (u32)sceGeEdramGetAddr());
    sceDisplaySetMode(0, SCREEN_W, SCREEN_H);
    pspDebugScreenInitEx(vram, PSP_DISPLAY_PIXEL_FORMAT_8888, 0);
    pspDebugScreenEnableBackColor(0); /* draw text over the playfield */
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    my_x = 100 + (int)(sceKernelGetSystemTimeLow() % 440);
    my_y = 100 + (int)((sceKernelGetSystemTimeLow() >> 8) % 200);

    can_play = prepare() == 0;
    if (can_play) go_online();

    while (running) {
        ludport_session_status state;
        SceInt64 now;
        ludport_session_update(on_message, NULL);
        state = ludport_session_state();
        now = sceKernelGetSystemTimeWide();

        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & PSP_CTRL_START) break;
        if (can_play && (state == LUDPORT_SESSION_FULL || state == LUDPORT_SESSION_FAILED)) {
#ifdef LUDPORT_SECURE
            /* Only when the player asks for it: the old file is renamed, never deleted. The session has ended, so
             * this thread may call the secure library. */
            if (new_player_offered() && (pad.Buttons & PSP_CTRL_SQUARE)) {
                ludport_secure_start_new_player(player_path);
                go_online();
            } else
#endif
            if (pad.Buttons & PSP_CTRL_CROSS) go_online();
        }

        if (state == LUDPORT_SESSION_ONLINE) {
            move_me(&pad);
            if (must_send && now - last_sent >= SEND_INTERVAL_US) {
                unsigned char buf[32];
                ludport_values v;
                ludport_values_start(&v, buf, sizeof(buf));
                ludport_put_int(&v, "x", my_x);
                ludport_put_int(&v, "y", my_y);
                /* When it can't be queued right now, must_send stays set and the next frame tries again. */
                if (ludport_session_set_me(&v) == LUDPORT_SESSION_OK) {
                    must_send = 0;
                    last_sent = now;
                }
            }
            if (can_wave() && (pad.Buttons & PSP_CTRL_CROSS) && now - last_wave >= 1000000 &&
                ludport_session_send_to(LUDPORT_TO_HOST, "wave", NULL) == LUDPORT_SESSION_OK)
                last_wave = now;
#ifdef LUDPORT_SECURE
            if (cfg.secure) progress_frame();
#endif
        } else {
            room_code[0] = '\0';
            other_count = 0;
        }
        render(NULL);
    }

#ifdef LUDPORT_SECURE
    if (cfg.secure && running) progress_finish();
#endif
    ludport_session_shutdown();
    sceKernelExitGame();
    return 0;
}

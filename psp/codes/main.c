/*
 * Ludport Codes for PSP (free to copy: see LICENSE, section 5): a small sample for moving a player between devices and keeping it safe.
 *
 * It shows the three helpers from ludport_data.h that need a screen of their own:
 * - Move to another device: makes a short code to type on the other device (15 minutes, single use).
 * - Enter a code: the PSP's on-screen keyboard (SceUtilityOsk) types a move or recovery code; redeeming a recovery
 *   code shows the player's new recovery code, which replaces the old one.
 * - New recovery code: makes a 12-symbol code, shows it, and confirms it only after the player says they saved it.
 * - Devices: lists this player's devices and removes one the player chooses.
 *
 * Settings come from ludport.cfg next to EBOOT.PBP: key (the game's public key), api (API host, default
 * api.ludport.com), api_ca (PEM roots for a local test server) and ca (used for the API too when api_ca is empty).
 * The player is kept in ms0:/PSP/GAME/ludport/player-<hash>.txt, one file per game (key). Dot Tag uses the same one, so both
 * samples share one player on the Memory Stick. Remember: the Memory Stick is not encrypted (see DATA.md).
 *
 * Controls: D-pad up/down to choose, CROSS to pick, CIRCLE to go back, START to quit.
 */
#include <pspctrl.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>
#include <psputility.h>
#include <psputility_osk.h>
#include <psputility_sysparam.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ludport_data.h"
#include "ludport_json.h"
#include "ludport_psp.h"
#include "ludport_secure.h"
#include "ludport_store.h"

PSP_MODULE_INFO("LudportCodes", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define CONFIG_FILE "ludport.cfg"
#define PLAYER_DIR "ms0:/PSP/GAME/ludport" /* shared with Dot Tag and every Ludport app on this card, one file per game */
#define PLAYER_FILE "ludport_player.txt"   /* older location next to EBOOT.PBP: moved into PLAYER_DIR on first run */
#define SCREEN_W 480
#define SCREEN_H 272
#define FB_STRIDE 512
#define MAX_DEVICES 8

#define COL_PAGE 0xFF181410
#define COL_TEXT 0xFFF3EEE8
#define COL_DIM 0xFFBFB09F
#define COL_PICK 0xFFF0C85E
#define COL_ERROR 0xFF6B6BFF
#define COL_OK 0xFF6BD46B

#define FRAME_BYTES (FB_STRIDE * SCREEN_H * 4)

static u32 *vram;
static int draw_index = 0; /* which of the two frame buffers is drawn next; the other one is on screen */
static volatile int running = 1;
static char key[80], api_host[80], api_ca_file[64], ca_file[64];
static unsigned short api_port = 443;
static char ca_pem[8192];
static char work[4096];
static ludport_data data;
static char player_path[128];
static int have_data = 0;

typedef enum { SCR_MENU, SCR_MSG, SCR_CODE, SCR_DEVICES, SCR_BUSY } screen_t;
static screen_t screen = SCR_MENU;
static int menu_index = 0;
static char msg_title[96], msg_line1[200], msg_line2[200];
static int msg_is_error = 0;
static char code_text[80], code_note[200], code_pending[80], code_kind[24]; /* kind: move, new-recovery, redeemed */
static int have_code_pending = 0;

typedef struct {
    char id[48];
    char label[24];
    int current;
} device_row;
static device_row devices[MAX_DEVICES];
static int device_count = 0, device_index = 0;
static int remove_asked = 0; /* X was pressed once on the picked device: the next X removes it */
static int device_has_recovery = 0;

static int exit_callback(int arg1, int arg2, void *common) {
    (void)arg1;
    (void)arg2;
    (void)common;
    running = 0;
    sceKernelExitGame();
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

/* ---------- drawing ---------- */

/* Never the buffer on screen: a real PSP shows a picture while it is being cleared and redrawn, so with one buffer
 * only a few flickering dots of text were visible (PPSSPP shows finished frames only and hid this). */
static u32 *draw_buffer(void) { return vram + draw_index * FB_STRIDE * SCREEN_H; }

static void fill_rect(u32 *fb, int x0, int y0, int w, int h, u32 color) {
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y0 + h && y < SCREEN_H; y++)
        for (x = x0 < 0 ? 0 : x0; x < x0 + w && x < SCREEN_W; x++) fb[y * FB_STRIDE + x] = color;
}

static void draw_text(int x, int y, u32 color, const char *s) {
    for (; *s && x < SCREEN_W - 8; s++, x += 8) {
        unsigned char ch = (unsigned char)*s;
        pspDebugScreenPutChar(x, y, color, ch >= 32 && ch < 127 ? ch : '?');
    }
}

static void draw_wrapped(int x, int y, u32 color, const char *s, int width_chars, int max_lines) {
    char line[64];
    int row = 0;
    while (s && *s && row < max_lines) {
        int n = (int)strlen(s) > width_chars ? width_chars : (int)strlen(s);
        if (n == width_chars)
            while (n > width_chars / 2 && s[n] != ' ') n--;
        snprintf(line, sizeof(line), "%.*s", n, s);
        draw_text(x, y + row * 10, color, line);
        s += n;
        while (*s == ' ') s++;
        row++;
    }
}

static void render(void) {
    u32 *fb = draw_buffer();
    char header[96];
    fill_rect(fb, 0, 0, SCREEN_W, SCREEN_H, COL_PAGE);
    pspDebugScreenSetBase(fb);
    if (have_data && ludport_data_player_id(&data)[0])
        snprintf(header, sizeof(header), "Ludport Codes   Player: %.20s", ludport_data_player_id(&data));
    else
        snprintf(header, sizeof(header), "Ludport Codes   No player on this PSP yet");
    draw_text(10, 8, COL_TEXT, header);
#ifdef LUDPORT_EMULATOR_TEST_BUILD
    draw_text(SCREEN_W - 216, 8, COL_ERROR, "TEST BUILD (emulator only)");
#endif

    if (screen == SCR_MENU) {
        static const char *items[] = {"Move to another device (make a code)",
                                      "Enter a code (move or recover a player)",
                                      "New recovery code (keep it safe)",
                                      "Devices (remove one)"};
        int i;
        for (i = 0; i < 4; i++) {
            char row[80];
            snprintf(row, sizeof(row), "%c %s", i == menu_index ? '>' : ' ', items[i]);
            draw_text(16, 60 + i * 20, i == menu_index ? COL_PICK : COL_TEXT, row);
        }
        draw_text(10, SCREEN_H - 14, COL_DIM, "Up/Down: choose   X: pick   START: quit");
#ifdef LUDPORT_EMULATOR_TEST_BUILD
        {
            static int logged; /* the emulator check reads only the log, so say once that the menu was drawn */
            if (have_data && !logged) printf("[ludport] TEST BUILD: menu shown\n");
            if (have_data) logged = 1;
        }
#endif
    } else if (screen == SCR_MSG) {
        draw_text(10, 50, msg_is_error ? COL_ERROR : COL_OK, msg_title);
        draw_wrapped(10, 74, COL_TEXT, msg_line1, 56, 4);
        draw_wrapped(10, 122, COL_DIM, msg_line2, 56, 6);
        draw_text(10, SCREEN_H - 14, COL_DIM, "X: back");
    } else if (screen == SCR_CODE) {
        draw_wrapped(10, 44, COL_TEXT, code_note, 56, 3);
        draw_text(24, 110, COL_PICK, code_text);
        if (have_code_pending)
            draw_text(10, SCREEN_H - 30, COL_DIM, strcmp(code_kind, "new-recovery") == 0
                                                    ? "X: I saved it (confirm it)"
                                                    : "X: I saved it (continue)");
        else
            draw_text(10, SCREEN_H - 30, COL_DIM, "X: continue");
    } else if (screen == SCR_DEVICES) {
        int i;
        char line[96];
        snprintf(line, sizeof(line), "Recovery code: %s", device_has_recovery ? "yes" : "none");
        draw_text(10, 36, COL_DIM, line);
        if (device_count == 0) draw_text(16, 60, COL_DIM, "(no devices listed)");
        for (i = 0; i < device_count; i++) {
            snprintf(line, sizeof(line), "%c %.28s  %s%.12s", i == device_index ? '>' : ' ', devices[i].label,
                     devices[i].current ? "* " : "  ", devices[i].id);
            draw_text(16, 60 + i * 18, i == device_index ? COL_PICK : COL_TEXT, line);
        }
        if (remove_asked) {
            draw_wrapped(10, SCREEN_H - 44, COL_ERROR,
                         devices[device_index].current
                             ? "Remove THIS PSP? Only your recovery code can bring the player back."
                             : "Remove this device? It can no longer play as this player.",
                         56, 2);
            draw_text(10, SCREEN_H - 14, COL_DIM, "X: yes, remove it   O: keep it");
        } else {
            draw_text(10, SCREEN_H - 14, COL_DIM, "Up/Down: choose   X: remove   O: back");
        }
    } else if (screen == SCR_BUSY) {
        draw_text(10, 60, COL_TEXT, msg_title);
        draw_text(10, 74, COL_DIM, msg_line1);
    }
    sceKernelDcacheWritebackAll();
    /* Shown from the next vertical blank on; only after it is the other buffer free to draw in. */
    sceDisplaySetFrameBuf(fb, FB_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
    draw_index ^= 1;
}

static void show_msg(int is_error, const char *title, const char *line1, const char *line2) {
    msg_is_error = is_error;
    snprintf(msg_title, sizeof(msg_title), "%s", title);
    snprintf(msg_line1, sizeof(msg_line1), "%s", line1 ? line1 : "");
    snprintf(msg_line2, sizeof(msg_line2), "%s", line2 ? line2 : "");
    screen = SCR_MSG;
}

static void show_data_error(const char *what) {
    show_msg(1, what, ludport_data_error_message(&data), ludport_data_error_fix(&data));
}

static void show_busy(const char *title, const char *line) {
    snprintf(msg_title, sizeof(msg_title), "%s", title);
    snprintf(msg_line1, sizeof(msg_line1), "%s", line ? line : "");
    screen = SCR_BUSY;
    render();
}

/* ---------- settings and startup ---------- */

static void trim(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ')) s[--n] = '\0';
}

static int load_config(void) {
    char line[160];
    FILE *f = fopen(CONFIG_FILE, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        trim(line);
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        if (strcmp(line, "key") == 0) snprintf(key, sizeof(key), "%s", eq + 1);
        else if (strcmp(line, "api") == 0) {
            char *colon = strchr(eq + 1, ':');
            if (colon) {
                snprintf(api_host, sizeof(api_host), "%.*s", (int)(colon - eq - 1), eq + 1);
                api_port = (unsigned short)atoi(colon + 1);
            } else {
                snprintf(api_host, sizeof(api_host), "%s", eq + 1);
            }
        } else if (strcmp(line, "api_ca") == 0) snprintf(api_ca_file, sizeof(api_ca_file), "%s", eq + 1);
        else if (strcmp(line, "ca") == 0) snprintf(ca_file, sizeof(ca_file), "%s", eq + 1);
    }
    fclose(f);
    if (!api_host[0]) snprintf(api_host, sizeof(api_host), "%s", LUDPORT_DATA_DEFAULT_HOST);
    return key[0] && api_port ? 0 : -1;
}

static int read_ca(const char *path) {
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return -1;
    n = fread(ca_pem, 1, sizeof(ca_pem) - 1, f);
    fclose(f);
    ca_pem[n] = '\0';
    return n > 0 ? 0 : -1;
}

static int setup_data(void) {
    ludport_data_options o;
    const char *ca = api_ca_file[0] ? api_ca_file : ca_file;
    if (ludport_store_player_for_game(PLAYER_DIR, key, PLAYER_FILE, player_path, sizeof(player_path)) != 0)
        snprintf(player_path, sizeof(player_path), "%s", PLAYER_FILE);
    printf("[ludport] player file: %s\n", player_path);
    if (ca[0] && read_ca(ca) != 0) {
        show_msg(1, "Could not read the ca file in ludport.cfg.", "Remove the api_ca (or ca) line, or copy that file next to EBOOT.PBP.", "");
        return -1;
    }
    ludport_data_options_init(&o);
    o.public_key = key;
    o.host = api_host;
    o.port = api_port;
    o.ca_pem = ca[0] ? ca_pem : NULL;
    o.player_file = player_path;
    o.work = work;
    o.work_size = sizeof(work);
    if (ludport_data_init(&data, &o) != LUDPORT_DATA_OK) {
        show_msg(1, "Ludport settings are incomplete.", "Set key (the game's public key) in ludport.cfg, then start again.", "");
        return -1;
    }
    have_data = 1;
    return 0;
}

/* ---------- on-screen keyboard (SceUtilityOsk) ---------- */

static unsigned short osk16[96];
static unsigned int __attribute__((aligned(16))) gu_list[4096];

/* The keyboard draws itself with the graphics engine into the GU's draw buffer, so the GU has to run while it is open. */
static void osk_gu_start(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, gu_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, FB_STRIDE);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, (void *)FRAME_BYTES, FB_STRIDE);
    sceGuDepthBuffer((void *)(FRAME_BYTES * 2), FB_STRIDE);
    sceGuOffset(2048 - SCREEN_W / 2, 2048 - SCREEN_H / 2);
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuDepthRange(0xc350, 0x2710);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_CLIP_PLANES);
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

/* 0 when the player confirmed a text (in out16), -1 when they cancelled or the keyboard could not open. */
static int osk_line(const char *label, unsigned short *out16, int max_chars) {
    static unsigned short in16[96];
    SceUtilityOskData data_;
    SceUtilityOskParams params;
    int done = 0, i;
    memset(&data_, 0, sizeof(data_));
    data_.language = PSP_UTILITY_OSK_LANGUAGE_DEFAULT;
    data_.lines = 1;
    data_.unk_24 = 1;
    data_.inputtype = PSP_UTILITY_OSK_INPUTTYPE_ALL;
    for (i = 0; label[i] && i < 63; i++) osk16[i] = (unsigned short)(unsigned char)label[i];
    osk16[i] = 0;
    data_.desc = osk16;
    data_.intext = in16; /* starts empty */
    data_.outtextlength = 80;
    data_.outtextlimit = (u32)max_chars;
    data_.outtext = out16;
    memset(&params, 0, sizeof(params));
    params.base.size = sizeof(params);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &params.base.language);
    sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_BUTTON_SWAP, &params.base.buttonSwap);
    params.base.graphicsThread = 17;
    params.base.accessThread = 19;
    params.base.fontThread = 18;
    params.base.soundThread = 16;
    params.datacount = 1;
    params.data = &data_;
    if (sceUtilityOskInitStart(&params) < 0) return -1;
    osk_gu_start();
    while (!done) {
        sceGuStart(GU_DIRECT, gu_list);
        sceGuClearColor(COL_PAGE);
        sceGuClearDepth(0);
        sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
        sceGuFinish();
        sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
        switch (sceUtilityOskGetStatus()) {
        case PSP_UTILITY_DIALOG_VISIBLE: sceUtilityOskUpdate(1); break;
        case PSP_UTILITY_DIALOG_QUIT: sceUtilityOskShutdownStart(); break;
        case PSP_UTILITY_DIALOG_FINISHED: break;
        case PSP_UTILITY_DIALOG_NONE: done = 1; break;
        default: break;
        }
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }
    sceGuTerm(); /* render() shows its own buffer again from the next frame on */
    {
        /* START or X closes the keyboard, and START also quits this app: wait until the player lets go. */
        SceCtrlData pad;
        do {
            sceDisplayWaitVblankStart();
            sceCtrlPeekBufferPositive(&pad, 1);
        } while (running && (pad.Buttons & (PSP_CTRL_START | PSP_CTRL_CROSS | PSP_CTRL_CIRCLE)));
    }
    if (data_.result == PSP_UTILITY_OSK_RESULT_CANCELLED) return -1;
    return 0;
}

/* Asks for one code with the PSP's keyboard. Keeps only letters, digits and the dash, upper-cased. 0 or -1. */
static int ask_code(char *out, size_t out_size) {
    unsigned short text16[96];
    int i;
    size_t o = 0;
    memset(text16, 0, sizeof(text16));
    if (osk_line("Type the code from your other device", text16, 40) != 0) return -1;
    for (i = 0; text16[i] && o + 1 < out_size; i++) {
        unsigned c = text16[i];
        if (c == ' ' || c == '\n' || c == '\r') continue;
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') out[o++] = (char)c;
    }
    out[o] = '\0';
    return o > 0 ? 0 : -1;
}

/* ---------- actions ---------- */

static void do_move_code(void) {
    char code[32];
    int rc;
    show_busy("Making a move code...", "This takes a second.");
    rc = ludport_data_move_code(&data, code, sizeof(code), NULL, 0);
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("Could not make a move code.");
        return;
    }
    snprintf(code_text, sizeof(code_text), "%s", code);
    snprintf(code_note, sizeof(code_note), "Type this on the other device within 15 minutes (single use):");
    code_kind[0] = '\0';
    have_code_pending = 0;
    screen = SCR_CODE;
}

static void do_recovery_code(void) {
    char code[80];
    int rc;
    show_busy("Making a recovery code...", "This takes a second.");
    rc = ludport_data_recovery_code(&data, code, sizeof(code));
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("Could not make a recovery code.");
        return;
    }
    snprintf(code_text, sizeof(code_text), "%s", code);
    snprintf(code_note, sizeof(code_note), "Keep this code somewhere safe outside this PSP. It is shown once; after you confirm it, the old one stops working.");
    snprintf(code_pending, sizeof(code_pending), "%s", code);
    snprintf(code_kind, sizeof(code_kind), "new-recovery");
    have_code_pending = 1;
    screen = SCR_CODE;
}

static void confirm_pending_code(void) {
    int rc;
    show_busy("Confirming your recovery code...", "This takes a second.");
    rc = ludport_data_confirm_recovery_code(&data, code_pending);
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("Could not confirm the recovery code.");
        return;
    }
    have_code_pending = 0;
    show_msg(0, "Recovery code active.", "If you lose this PSP, enter the code on another device to recover your player.", "");
}

static void do_enter_code(void) {
    char typed[48];
    ludport_redeemed r;
    int rc;
    if (ask_code(typed, sizeof(typed)) != 0) return;
    show_busy("Checking the code...", "This takes a second or two.");
    rc = ludport_data_redeem(&data, typed, &r);
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("The code could not be used.");
        return;
    }
    if (r.is_recovery && r.has_recovery_code) {
        snprintf(code_text, sizeof(code_text), "%s", r.recovery_code);
        snprintf(code_note, sizeof(code_note), "A recovery code was used, so here is your NEW recovery code. The old one no longer works. Keep this one somewhere safe:");
        code_kind[0] = '\0';
        have_code_pending = 0;
        screen = SCR_CODE;
        return;
    }
    {
        char line[96];
        snprintf(line, sizeof(line), "This PSP is now the same player: %.20s", ludport_data_player_id(&data));
        show_msg(0, "Moved.", line, "Your saved progress loads here.");
    }
}

static void load_devices(void) {
    static char json[2048];
    const char *arr, *p;
    int rc;
    device_count = 0;
    device_index = 0;
    remove_asked = 0;
    device_has_recovery = 0;
    show_busy("Loading devices...", NULL);
    rc = ludport_data_devices(&data, json, sizeof(json));
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("Could not list devices.");
        return;
    }
    {
        const char *hr = ludport_json_get(json, "hasRecoveryCode");
        device_has_recovery = hr && strncmp(hr, "true", 4) == 0;
    }
    arr = ludport_json_get(json, "devices");
    if (arr) {
        p = arr;
        while (*p == ' ' || *p == '[' || *p == ',') p++;
        while (*p == '{' && device_count < MAX_DEVICES) {
            const char *next, *v;
            device_row *d = &devices[device_count];
            memset(d, 0, sizeof(*d));
            v = ludport_json_get(p, "id");
            if (v) ludport_json_as_string(v, d->id, sizeof(d->id));
            v = ludport_json_get(p, "label");
            if (v) ludport_json_as_string(v, d->label, sizeof(d->label));
            v = ludport_json_get(p, "current");
            d->current = v && strncmp(v, "true", 4) == 0;
            snprintf(d->label, sizeof(d->label), "%.18s", strcmp(d->id, "original") == 0 ? "First device" : d->label[0] ? d->label : "Device");
            device_count++;
            next = ludport_json_skip(p);
            if (!next) break;
            p = next;
            while (*p == ' ' || *p == ',') p++;
        }
    }
    screen = SCR_DEVICES;
}

static void do_revoke(void) {
    int was_current, rc;
    if (device_count == 0) return;
    was_current = devices[device_index].current;
    show_busy("Removing the device...", NULL);
    rc = ludport_data_revoke_device(&data, devices[device_index].id);
    if (rc != LUDPORT_DATA_OK) {
        show_data_error("The device could not be removed.");
        return;
    }
    if (was_current) {
        show_msg(0, "This device was removed.", "The player was forgotten on this PSP. A new player starts next time; enter your recovery code to bring the old one back.", "");
    } else {
        show_msg(0, "Device removed.", "It can no longer load or save this player's data.", "");
    }
}

static void activate_menu(void) {
    if (!have_data) return;
    switch (menu_index) {
    case 0: do_move_code(); break;
    case 1: do_enter_code(); break;
    case 2: do_recovery_code(); break;
    case 3: load_devices(); break;
    default: break;
    }
}

int main(void) {
    SceCtrlData pad;
    int prev_buttons = 0;

    setup_callbacks();
#ifdef LUDPORT_EMULATOR_TEST_BUILD
    printf("[ludport] TEST BUILD: emulator tests only\n");
#endif
    /* Two frame buffers at the start of video memory, 512 pixels wide each. */
    vram = (u32 *)(0x40000000 | (u32)sceGeEdramGetAddr());
    sceDisplaySetMode(0, SCREEN_W, SCREEN_H);
    pspDebugScreenInitEx(vram, PSP_DISPLAY_PIXEL_FORMAT_8888, 0);
    pspDebugScreenEnableBackColor(0);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    if (load_config() != 0) {
        show_msg(1, "Ludport Codes needs settings.", "Copy ludport.cfg.example to ludport.cfg next to EBOOT.PBP and set key.", "");
    } else if (ludport_psp_wifi_connect_any(20000, &running, NULL) != LUDPORT_PSP_OK) {
        show_msg(1, "Could not connect the network.", "Check Wi-Fi or USB networking, then start again.", "");
    } else {
        int secure_ok = 1;
        show_busy("Preparing a secure connection...", "This takes a few seconds on a PSP.");
        {
            int init = ludport_secure_init();
            if (init != LUDPORT_SECURE_OK) {
                show_msg(1, ludport_secure_error_message(init), ludport_secure_error_fix(init), "");
                secure_ok = 0;
            }
        }
        if (secure_ok && setup_data() == 0) {
            int rc = ludport_data_ready(&data); /* loads the saved player, or registers one on first use */
            if (rc != LUDPORT_DATA_OK) {
                have_data = 0;
                show_data_error("Could not load this PSP's player.");
                printf("[ludport] player not ready: %s\n", ludport_data_error_code(&data));
            } else {
                printf("[ludport] ready: player %s\n", ludport_data_player_id(&data));
                screen = SCR_MENU; /* the "Preparing" screen was the last one shown */
            }
        }
    }

    while (running) {
        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & PSP_CTRL_START) break;
        if (screen == SCR_MENU) {
            if ((pad.Buttons & PSP_CTRL_DOWN) && !(prev_buttons & PSP_CTRL_DOWN)) menu_index = (menu_index + 1) % 4;
            if ((pad.Buttons & PSP_CTRL_UP) && !(prev_buttons & PSP_CTRL_UP)) menu_index = (menu_index + 3) % 4;
            if ((pad.Buttons & PSP_CTRL_CROSS) && !(prev_buttons & PSP_CTRL_CROSS)) activate_menu();
        } else if (screen == SCR_MSG) {
            if ((pad.Buttons & PSP_CTRL_CROSS) && !(prev_buttons & PSP_CTRL_CROSS) && have_data) screen = SCR_MENU;
        } else if (screen == SCR_CODE) {
            if ((pad.Buttons & PSP_CTRL_CROSS) && !(prev_buttons & PSP_CTRL_CROSS)) {
                if (have_code_pending) confirm_pending_code();
                else screen = SCR_MENU;
            }
        } else if (screen == SCR_DEVICES) {
            if ((pad.Buttons & PSP_CTRL_DOWN) && !(prev_buttons & PSP_CTRL_DOWN) && device_count && !remove_asked)
                device_index = (device_index + 1) % device_count;
            if ((pad.Buttons & PSP_CTRL_UP) && !(prev_buttons & PSP_CTRL_UP) && device_count && !remove_asked)
                device_index = (device_index + device_count - 1) % device_count;
            if ((pad.Buttons & PSP_CTRL_CROSS) && !(prev_buttons & PSP_CTRL_CROSS) && device_count) {
                if (remove_asked) {
                    remove_asked = 0;
                    do_revoke();
                } else {
                    remove_asked = 1;
                }
            }
            if ((pad.Buttons & PSP_CTRL_CIRCLE) && !(prev_buttons & PSP_CTRL_CIRCLE)) {
                if (remove_asked) remove_asked = 0;
                else screen = SCR_MENU;
            }
        }
        prev_buttons = pad.Buttons;
        render();
    }
    if (have_data) ludport_data_clear(&data);
    sceKernelExitGame();
    return 0;
}

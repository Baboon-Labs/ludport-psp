/*
 * Ludport Secure Test for PSP (see LICENSE): measures what the secure connection costs on this PSP and records the
 * randomness evidence. Not a game. Results go to the screen and to results.txt next to EBOOT.PBP.
 *
 * Settings: ludport.cfg next to EBOOT.PBP, as for Dot Tag (host = a server name such as your-server.ludport.com,
 * port = 8790, key = the game's public key).
 *
 *   X         self-test and CPU timings, then 3 secure connections at 222 MHz and 3 at 333 MHz
 *   SQUARE    record 1,000,000 raw randomness samples to jent-raw.txt (a few minutes; keep the PSP plugged in)
 *   CIRCLE    record the restart test: 1,000 fresh starts x 1,000 samples to jent-restart.txt (as long again)
 *   TRIANGLE  clocks: the RTC in UTC and what time() says (is time() local time?)
 *   START     quit
 *
 * Optional ludport.cfg lines:
 *   ca=test-ca.crt   trust this root certificate file instead of the built-in roots (local test servers only)
 *   samples=N        how many randomness samples SQUARE records (default 1000000)
 *   auto=tcer        run without buttons: t = X, c = TRIANGLE, e = SQUARE, r = CIRCLE, in that order, then quit
 */
#include <pspctrl.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspkernel.h>
#include <psppower.h>
#include <psputility.h>
#include <psputility_netparam.h>
#include <pspiofilemgr.h>
#include <psprtc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bench.h"
#include "entropy_record.h"
#include "ludport_client.h"
#include "ludport_entropy.h"
#include "ludport_psp.h"
#include "ludport_secure.h"

PSP_MODULE_INFO("LudportSecureTest", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

static volatile int running = 1;
static FILE *results = NULL;
static char host[96] = "", key[96] = "", ca[96] = "", autorun[16] = "";
static int port = 8790;
static unsigned long samples = 1000000UL;
static char *ca_pem = NULL;

static int exit_callback(int a, int b, void *c) {
    (void)a;
    (void)b;
    (void)c;
    running = 0;
    /* Quit now: waiting for the main thread could hang HOME > Quit on "Please wait" while it is blocked in Wi-Fi, a
     * connection or a recording. */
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

/* Prints to the screen, the PPSSPP log and results.txt. */
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    pspDebugScreenPrintf("%s\n", line);
    printf("[securetest] %s\n", line);
    if (results) {
        fprintf(results, "%s\n", line);
        fflush(results);
    }
}

static void load_config(void) {
    char line[160];
    FILE *f = fopen("ludport.cfg", "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = '\0';
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        if (strcmp(line, "host") == 0) snprintf(host, sizeof(host), "%s", eq + 1);
        else if (strcmp(line, "key") == 0) snprintf(key, sizeof(key), "%s", eq + 1);
        else if (strcmp(line, "port") == 0) port = atoi(eq + 1);
        else if (strcmp(line, "ca") == 0) snprintf(ca, sizeof(ca), "%s", eq + 1);
        else if (strcmp(line, "auto") == 0) snprintf(autorun, sizeof(autorun), "%s", eq + 1);
        else if (strcmp(line, "samples") == 0 && strtoul(eq + 1, NULL, 10) > 0) samples = strtoul(eq + 1, NULL, 10);
    }
    fclose(f);
    if (port == 8789) port = 8790; /* a Dot Tag file set up for plaintext: use the TLS port */
}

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

static void show_clocks(void) {
    u64 tick = 0;
    ScePspDateTime utc;
    time_t t = time(NULL);
    struct tm *tm = gmtime(&t);
    sceRtcGetCurrentTick(&tick);
    sceRtcSetTick(&utc, &tick);
    out("RTC (UTC):   %04d-%02d-%02d %02d:%02d:%02d", utc.year, utc.month, utc.day, utc.hour, utc.minute, utc.second);
    if (tm)
        out("time():      %04d-%02d-%02d %02d:%02d:%02d (if this differs from UTC, time() is local time)",
            tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
}

/* Uses the library's choice: a "Hi-Speed USB" connection when the USB gateway answers, then each saved connection. */
static int wifi_connect_any(void) {
    int used = 0, state = 0, code = 0, i, usb = -1;
    unsigned int ms = 6000;
    /* Only the kind of each saved connection: their names go into results.txt, which gets shared. */
    for (i = 1; i <= 10; i++) {
        netData ssid;
        if (sceUtilityCheckNetParam(i) != 0) continue;
        memset(&ssid, 0, sizeof(ssid));
        sceUtilityGetNetParam(i, PSP_NETPARAM_SSID, &ssid);
        out("saved connection %d: %s", i, strcmp(ssid.asString, "Hi-Speed USB") == 0 ? "USB" : "Wi-Fi");
    }
    usb = sceIoDevctl("usbnet:", 3, &ms, sizeof(ms), NULL, 0);
    out("USB network plugin: %s (0x%08x)", usb == 1 ? "gateway answers" : usb == 0 ? "gateway not found" :
        usb < -4 ? "not installed" : "can't look", (unsigned)usb);
    i = ludport_psp_wifi_connect_any(20000, &running, &used);
    if (i == LUDPORT_PSP_OK) {
        out("network: connected with saved connection %d", used);
        return 1;
    }
    ludport_psp_wifi_last_attempt(&state, &code);
    out("network: no connection worked: %s (last try: furthest state %d, error 0x%08x)", ludport_psp_error_message(i),
        state, (unsigned)code);
    return 0;
}

static void connect_round(int mhz) {
    int i;
    scePowerSetClockFrequency(mhz, mhz, mhz / 2);
    out("-- %d MHz: 3 secure connections to %s:%d --", scePowerGetCpuClockFrequency(), host, port);
    for (i = 0; i < 3 && running; i++) {
        ludport_client c;
        ludport_secure_options o;
        ludport_secure_info info;
        unsigned long t0 = (unsigned long)sceKernelGetSystemTimeWide();
        int err;
        ludport_secure_options_init(&o);
        o.host = host;
        o.port = (unsigned short)port;
        o.public_key = key;
        o.name = "Secure Test";
        o.player_file = "ludport_player.txt";
        o.ca_pem = ca_pem;
        err = ludport_secure_connect(&c, &o, NULL, NULL);
        ludport_secure_last_info(&info);
        out("connect %d: %s, handshake %lu ms, connect+join %lu ms, resumed %d, %s, heap peak %lu B",
            i + 1, ludport_secure_error_code(err), info.handshake_ms,
            ((unsigned long)sceKernelGetSystemTimeWide() - t0) / 1000, info.resumed, info.cipher_suite, info.heap_peak);
        if (err != LUDPORT_SECURE_OK) {
            out("  %s %s", ludport_secure_error_message(err), ludport_secure_error_fix(err));
            if (err == LUDPORT_SECURE_CLOCK_WRONG) out("  device date %s", ludport_secure_device_date());
            out("  mbedtls -0x%04x, verify flags 0x%x", (unsigned)-info.mbedtls_error, info.verify_flags);
            break;
        }
        ludport_close(&c);
    }
}

static void run_tests(void) {
    ludport_bench b;
    int i, mhz;
    unsigned long t0 = (unsigned long)sceKernelGetSystemTimeWide(), t1;
    int init;
    out("== Ludport secure test, library %s ==", LUDPORT_CLIENT_VERSION);
    ludport_entropy_init();
    t1 = (unsigned long)sceKernelGetSystemTimeWide();
    init = ludport_secure_init();
    out("randomness start: %s (jitterentropy status %d): self-test %lu ms, first seed %lu ms", ludport_secure_error_code(init),
        ludport_entropy_init_status(), (t1 - t0) / 1000, ((unsigned long)sceKernelGetSystemTimeWide() - t1) / 1000);
    if (init != LUDPORT_SECURE_OK) return;
    for (mhz = 222; mhz <= 333; mhz += 111) {
        scePowerSetClockFrequency(mhz, mhz, mhz / 2);
        ludport_secure_bench(&b);
        out("-- CPU at %d MHz (self-test %s) --", scePowerGetCpuClockFrequency(), b.ok ? "passed" : "FAILED");
        out("X25519 key exchange %lu ms, P-256 verify %lu ms, P-256 sign %lu ms", b.x25519_us / 1000, b.p256_verify_us / 1000,
            b.p256_sign_us / 1000);
        for (i = 0; i < 4; i++)
            out("chain %s <- %s: %s in %lu ms (flags 0x%x)", b.chain[i].name, b.chain[i].root, b.chain[i].ok ? "ok" : "FAILED",
                b.chain[i].us / 1000, b.chain[i].flags);
        out("ChaCha20-Poly1305 1 KB %lu us, root parse %lu ms", b.chacha_1k_us, b.roots_parse_us / 1000);
    }
    if (ca[0] && !ca_pem && !(ca_pem = read_text_file(ca))) {
        out("Could not read the ca file %s: skipping the connection tests.", ca);
        return;
    }
    if (!host[0] || !key[0]) {
        out("No host or key in ludport.cfg: skipping the connection tests.");
        return;
    }
    scePowerSetClockFrequency(222, 222, 111);
    if (!wifi_connect_any()) return;
    connect_round(222);
    connect_round(333);
    scePowerSetClockFrequency(222, 222, 111);
}

static void progress(unsigned long done, unsigned long total, void *user) {
    (void)user;
    pspDebugScreenSetXY(0, 30);
    pspDebugScreenPrintf("recording %lu / %lu    ", done, total);
}

static void record_entropy(void) {
    ludport_record_result r;
    unsigned long t0 = (unsigned long)sceKernelGetSystemTimeWide();
    FILE *f = fopen("jent-raw.txt", "w");
    if (!f) {
        out("Cannot write jent-raw.txt (Memory Stick full or locked?)");
        return;
    }
    out("Recording %lu raw samples at %d MHz...", samples, scePowerGetCpuClockFrequency());
    if (ludport_entropy_record(f, samples, 3, progress, NULL, &r) != 0) out("Recording failed.");
    fclose(f);
    out("jent-raw.txt: %lu samples in %lu s, start-up verdict %d, health failures 0x%x, zero deltas %lu, step %llu",
        r.samples, ((unsigned long)sceKernelGetSystemTimeWide() - t0) / 1000000, r.init_result, r.health_failure,
        r.zero_deltas, r.gcd);
}

static void record_restarts(void) {
    ludport_record_result r;
    unsigned long t0 = (unsigned long)sceKernelGetSystemTimeWide();
    FILE *f = fopen("jent-restart.txt", "w");
    if (!f) {
        out("Cannot write jent-restart.txt (Memory Stick full or locked?)");
        return;
    }
    out("Recording the restart test: 1000 starts x 1000 samples at %d MHz...", scePowerGetCpuClockFrequency());
    if (ludport_entropy_record_restarts(f, 1000UL, 1000UL, 3, progress, NULL, &r) != 0) out("Recording failed.");
    fclose(f);
    out("jent-restart.txt: %lu samples in %lu s, start-up verdict %d, health failures 0x%x, zero deltas %lu, step %llu",
        r.samples, ((unsigned long)sceKernelGetSystemTimeWide() - t0) / 1000000, r.init_result, r.health_failure,
        r.zero_deltas, r.gcd);
}

int main(void) {
    SceCtrlData pad;
    unsigned int last = 0;
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
    pspDebugScreenInit();
    sceCtrlSetSamplingCycle(0);
    results = fopen("results.txt", "a");
    load_config();
    out("Ludport Secure Test. X: timings + connections  SQUARE: randomness samples  CIRCLE: restart test");
    out("TRIANGLE: clocks  START: quit");
    out("Server: %s:%d  key: %s", host[0] ? host : "(none)", port, key[0] ? "set" : "(none)");
    if (autorun[0]) {
        const char *a;
        for (a = autorun; *a && running; a++) {
            if (*a == 't') run_tests();
            else if (*a == 'c') show_clocks();
            else if (*a == 'e') record_entropy();
            else if (*a == 'r') record_restarts();
        }
        out("auto run done");
        running = 0;
    }
    while (running) {
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int pressed = pad.Buttons & ~last;
        last = pad.Buttons;
        if (pressed & PSP_CTRL_START) break;
        if (pressed & PSP_CTRL_CROSS) run_tests();
        if (pressed & PSP_CTRL_SQUARE) record_entropy();
        if (pressed & PSP_CTRL_TRIANGLE) show_clocks();
        if (pressed & PSP_CTRL_CIRCLE) record_restarts();
        sceDisplayWaitVblankStart();
    }
    if (results) fclose(results);
    sceKernelExitGame();
    return 0;
}

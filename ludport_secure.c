/* Ludport C client (see LICENSE): the secure connection. See ludport_secure.h for the API and SECURE.md for the design. */
/* Apple's headers hide MSG_NOSIGNAL and SO_NOSIGPIPE when only _POSIX_C_SOURCE is set (ludport_transport.h). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "ludport_secure.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "ludport_entropy.h"
#include "ludport_roots.h"
#include "ludport_store.h"
#include "ludport_transport.h"
#include "mbedtls/error.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#ifdef __PSP__
#include <psprtc.h>
#include <pspthreadman.h>
#endif

/* Welcome snapshots on secure connections can be up to 64 KiB; other frames up to 16 KiB (server limits). */
#define SECURE_RX_BYTES (64 * 1024 + 4)
#define SECURE_MAX_FRAME 16384
#define DEFAULT_TIMEOUT_MS 15000
/* A device clock more than a day before this library was built is wrong. */
#define CLOCK_SLACK_SECONDS (24L * 3600L)

typedef struct {
    struct ludport_transport t; /* first, so c->transport points at the whole struct */
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    int wait_ms;   /* how long the next socket read may wait */
    int certs_checked; /* certificates the verify callback saw in this handshake */
    int fd;
    /* join state */
    int welcomed, rejected, server_error, listed, list_only;
    int waiting;            /* the game is full: the player is in line, and the join goes on in ludport_poll */
    int world_unavailable;  /* the join answered WORLD_UNAVAILABLE before the welcome (kept worlds, ADR 0044) */
    int swallow_world;      /* an internal retry is coming: keep this WORLD_UNAVAILABLE away from the game */
    char player_id[48];
    char player_secret[160];
    /* Copies: a new player can arrive long after the connect returned, when the game had to wait in line. */
    char player_file[280];
    char public_key[160];
    ludport_secure_player *player; /* where to keep the player without a file; may be NULL */
    int player_file_failed;
    char host[128];
    unsigned short port;
    volatile int *keep_going; /* 0 here gives the connection up; NULL: nobody does */
} secure_conn;

static struct {
    int psa_ready;
    int new_player_allowed;
    char device_date[16];
    ludport_secure_info info;
    /* Resumable sessions for reconnecting: one slot for a game server and one for the API, chosen by host:port. */
    struct {
        int used;
        unsigned long stamp;
        mbedtls_ssl_session session;
        char host[128];
        unsigned short port;
    } sessions[2];
    unsigned long session_clock;
} g;

/* ---------- time ---------- */

static unsigned long now_ms(void) {
#ifdef __PSP__
    return (unsigned long)(sceKernelGetSystemTimeWide() / 1000);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000L);
    return (unsigned long)time(NULL) * 1000UL;
#endif
}

#ifdef __PSP__
mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)(sceKernelGetSystemTimeWide() / 1000); }
#endif

/* UTC seconds since 1970. On a PSP time() follows the local time setting, so the RTC's UTC tick is used. */
static mbedtls_time_t utc_now(mbedtls_time_t *out) {
    mbedtls_time_t t;
#ifdef __PSP__
    u64 tick = 0;
    /* Ticks are microseconds since 0001-01-01 UTC; 62135596800 s lie between that and 1970-01-01. */
    if (sceRtcGetCurrentTick(&tick) < 0) t = (mbedtls_time_t)time(NULL);
    else t = (mbedtls_time_t)(tick / 1000000ULL - 62135596800ULL);
#else
    t = (mbedtls_time_t)time(NULL);
#endif
    if (out) *out = t;
    return t;
}

static mbedtls_time_t (*clock_fn)(mbedtls_time_t *) = utc_now;

void ludport_secure_test_set_clock(mbedtls_time_t (*fn)(mbedtls_time_t *));
void ludport_secure_test_set_clock(mbedtls_time_t (*fn)(mbedtls_time_t *)) {
    clock_fn = fn ? fn : utc_now;
    mbedtls_platform_set_time(clock_fn);
}

/* Days from 1970-01-01 to a civil date (proleptic Gregorian). */
static long days_from_civil(int y, int m, int d) {
    long era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* The build date from __DATE__ ("Dec 21 2026"), as seconds since 1970. */
static long build_time(void) {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *date = __DATE__;
    const char *p = strstr(months, (char[]){date[0], date[1], date[2], 0});
    int m = p ? (int)(p - months) / 3 + 1 : 1;
    int d = atoi(date + 4), y = atoi(date + 7);
    return days_from_civil(y, m, d) * 86400L;
}

static void set_device_date(mbedtls_time_t t) {
    struct tm tm;
    time_t tt = (time_t)t;
    if (gmtime_r(&tt, &tm))
        snprintf(g.device_date, sizeof(g.device_date), "%04d-%02d-%02d", (tm.tm_year + 1900) % 10000,
                 (tm.tm_mon + 1) % 100, tm.tm_mday % 100);
}

/* ---------- heap accounting (Mbed TLS allocations only) ---------- */

static unsigned long heap_now = 0, heap_peak = 0;

/* Each block carries its size in front, so free can count it. 8 bytes keep the alignment Mbed TLS needs. */
static void *count_calloc(size_t n, size_t size) {
    size_t bytes;
    unsigned char *p;
    if (size && n > ((size_t)-1 - 8) / size) return NULL;
    bytes = n * size;
    p = (unsigned char *)calloc(1, bytes + 8);
    if (!p) return NULL;
    memcpy(p, &bytes, sizeof(bytes));
    heap_now += bytes;
    if (heap_now > heap_peak) heap_peak = heap_now;
    return p + 8;
}

static void count_free(void *ptr) {
    size_t bytes;
    unsigned char *p = (unsigned char *)ptr;
    if (!p) return;
    p -= 8;
    memcpy(&bytes, p, sizeof(bytes));
    heap_now -= bytes;
    free(p);
}

/* ---------- start-up ---------- */

int ludport_secure_init(void) {
    if (g.psa_ready) return LUDPORT_SECURE_OK;
    if (ludport_entropy_source() == LUDPORT_ENTROPY_NONE) return LUDPORT_SECURE_EMULATOR;
    mbedtls_platform_set_calloc_free(count_calloc, count_free);
    mbedtls_platform_set_time(clock_fn);
    if (ludport_entropy_init() != 0) return LUDPORT_SECURE_NO_RANDOMNESS;
    /* psa_crypto_init seeds the CTR_DRBG from mbedtls_platform_get_entropy (ludport_entropy.c). */
    if (psa_crypto_init() != PSA_SUCCESS) return LUDPORT_SECURE_NO_RANDOMNESS;
    g.psa_ready = 1;
    return LUDPORT_SECURE_OK;
}

void ludport_secure_options_init(ludport_secure_options *o) {
    memset(o, 0, sizeof(*o));
    o->port = LUDPORT_SECURE_DEFAULT_PORT;
    o->timeout_ms = DEFAULT_TIMEOUT_MS;
}

/* ---------- socket I/O for Mbed TLS ---------- */

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    secure_conn *s = (secure_conn *)ctx;
    ssize_t w = send(s->fd, (const char *)buf, len, LUDPORT_SEND_FLAGS);
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return ludport_socket_wait(s->fd, 1, 20) < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : MBEDTLS_ERR_SSL_WANT_WRITE;
    if (w < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return (int)w;
}

/* Waits at most s->wait_ms for data. "Nothing yet" is WANT_READ, which Mbed TLS resumes on the next call. */
static int bio_recv_timeout(void *ctx, unsigned char *buf, size_t len, uint32_t unused) {
    secure_conn *s = (secure_conn *)ctx;
    ssize_t r;
    int ready = ludport_socket_wait(s->fd, 0, s->wait_ms);
    (void)unused;
    if (ready < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    if (ready == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    r = recv(s->fd, (char *)buf, len, 0);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return MBEDTLS_ERR_SSL_WANT_READ;
    return r > 0 ? (int)r : r == 0 ? MBEDTLS_ERR_SSL_CONN_EOF : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int session_slot(const char *host, unsigned short port) {
    int i;
    for (i = 0; i < 2; i++)
        if (g.sessions[i].used && g.sessions[i].port == port && strcmp(g.sessions[i].host, host) == 0) return i;
    return -1;
}

/* Keeps the session the server just sent a ticket for: in the slot for this host:port, else the older slot. */
static void save_session(secure_conn *s) {
    int i = session_slot(s->host, s->port);
    if (i < 0) i = !g.sessions[0].used ? 0 : !g.sessions[1].used ? 1 : g.sessions[0].stamp <= g.sessions[1].stamp ? 0 : 1;
    if (g.sessions[i].used) mbedtls_ssl_session_free(&g.sessions[i].session);
    mbedtls_ssl_session_init(&g.sessions[i].session);
    g.sessions[i].used = mbedtls_ssl_get_session(&s->ssl, &g.sessions[i].session) == 0;
    if (g.sessions[i].used) {
        snprintf(g.sessions[i].host, sizeof(g.sessions[i].host), "%s", s->host);
        g.sessions[i].port = s->port;
        g.sessions[i].stamp = ++g.session_clock;
    }
}

/* ---------- transport hooks used by ludport_client.c ---------- */

static int t_send(ludport_client *c, const unsigned char *p, size_t n) {
    secure_conn *s = (secure_conn *)c->transport;
    unsigned long start = now_ms();
    while (n > 0) {
        int w = mbedtls_ssl_write(&s->ssl, p, n);
        if (w == MBEDTLS_ERR_SSL_WANT_WRITE || w == MBEDTLS_ERR_SSL_WANT_READ) {
            if (!LUDPORT_KEEP_GOING(s->keep_going) || now_ms() - start > LUDPORT_SEND_LIMIT_MS) return -1;
            continue;
        }
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int t_recv(ludport_client *c, unsigned char *p, size_t n, int timeout_ms) {
    secure_conn *s = (secure_conn *)c->transport;
    s->wait_ms = timeout_ms;
    for (;;) {
        int r = mbedtls_ssl_read(&s->ssl, p, n);
        if (r > 0) return r;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            save_session(s);
            s->wait_ms = 0;
            continue;
        }
        return -1; /* closed (0 or close notify) or failed */
    }
}

static int write_player_file(const secure_conn *s) {
    if (!s->player_file[0]) {
        if (s->player) {
            memcpy(s->player->id, s->player_id, sizeof(s->player->id));
            memcpy(s->player->secret, s->player_secret, sizeof(s->player->secret));
        }
        return 0;
    }
    /* Written to a .tmp file, verified, then swapped in: the previous file survives a full disk or a power cut. */
    return ludport_store_write_player(s->player_file, s->public_key, s->player_id, s->player_secret) == 0 ? 0 : -1;
}

/* Reads the saved player for this game. 1: found, 0: none (no file, or another game's), -1: unreadable. */
static int read_player_file(secure_conn *s) {
    int r;
    if (!s->player_file[0]) {
        if (!s->player || !s->player->id[0]) return 0;
        memcpy(s->player_id, s->player->id, sizeof(s->player_id));
        memcpy(s->player_secret, s->player->secret, sizeof(s->player_secret));
        return 1;
    }
    r = ludport_store_read_player(s->player_file, s->public_key, s->player_id, sizeof(s->player_id), s->player_secret,
                                  sizeof(s->player_secret));
    if (r == LUDPORT_STORE_FOUND) return 1;
    if (r == LUDPORT_STORE_NONE) {
        s->player_id[0] = s->player_secret[0] = '\0'; /* saved for another game, or none yet: left alone */
        return 0;
    }
    return -1;
}

static int t_capture(ludport_client *c, const ludport_message *m) {
    const char *type = m->type;
    secure_conn *s = (secure_conn *)c->transport;
    if (strcmp(type, "registered") == 0) {
        /* The one reply that carries a secret: keep it, save it, and never hand it to the game. */
        if (ludport_as_text(ludport_get(m->data, "playerId"), s->player_id, sizeof(s->player_id)) == 0 &&
            ludport_as_text(ludport_get(m->data, "playerSecret"), s->player_secret, sizeof(s->player_secret)) == 0) {
            if (write_player_file(s) != 0) s->player_file_failed = 1;
        }
        return 1;
    }
    if (strcmp(type, "welcome") == 0) s->welcomed = 1;
    else if (strcmp(type, "rooms") == 0) s->listed = 1;
    else if (strcmp(type, "waiting") == 0 || strcmp(type, "turn") == 0) {
        s->waiting = 1;
        s->swallow_world = 0; /* nothing retries for the game any more */
    }
    else if (strcmp(type, "error") == 0) {
        char code[48] = "";
        int fatal = 0, new_player_allowed = 1;
        ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
        ludport_as_bool(ludport_get(m->data, "fatal"), &fatal);
        ludport_as_bool(ludport_get(m->data, "newPlayerAllowed"), &new_player_allowed);
        if (strcmp(code, "PLAYER_AUTH_FAILED") == 0) {
            s->rejected = 1;
            /* Nobody can recover a player that was only in memory. A file is left alone. */
            if (!s->player_file[0] && s->player) mbedtls_platform_zeroize(s->player, sizeof(*s->player));
            g.new_player_allowed = new_player_allowed;
        } else if (!s->welcomed && strcmp(code, "WORLD_UNAVAILABLE") == 0) {
            /* The kept world can't open this moment: nothing was opened, the stored world is safe. The caller
             * retries the whole join; until the last try the game does not hear about it. */
            s->world_unavailable = 1;
            s->server_error = 1;
            if (s->swallow_world) return 1;
        } else if (fatal || s->list_only) {
            s->server_error = 1;
        }
    }
    return 0;
}

static void t_close(ludport_client *c) {
    secure_conn *s = (secure_conn *)c->transport;
    if (!s) return;
    mbedtls_ssl_close_notify(&s->ssl);
    if (s->fd >= 0) close(s->fd);
    c->fd = -1;
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    mbedtls_x509_crt_free(&s->ca);
    mbedtls_platform_zeroize(s->player_secret, sizeof(s->player_secret));
    free(s->t.rbuf);
    free(s);
}

/* ---------- connect ---------- */

/* Called for each certificate of the chain after Mbed TLS checked it. It only counts: it never clears a flag. */
static int on_verify(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags) {
    (void)crt;
    (void)depth;
    (void)flags;
    ((secure_conn *)ctx)->certs_checked++;
    return 0;
}

static int send_hello(ludport_client *c, secure_conn *s, const ludport_secure_options *o, int have_player) {
    unsigned char buf[600];
    ludport_values v;
    ludport_hello_start(c, &v, buf, sizeof(buf));
    ludport_put_text(&v, "publicKey", o->public_key);
    ludport_hello_name(&v, o->name);
    if (o->room && o->room[0]) ludport_put_text(&v, "room", o->room);
    if (have_player) {
        unsigned char mac[32];
        char proof[65];
        int i;
        size_t mac_len = 0;
        psa_key_id_t k = PSA_KEY_ID_NULL;
        psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
        psa_status_t st;
        psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
        psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));
        st = psa_import_key(&attr, (const uint8_t *)s->player_secret, strlen(s->player_secret), &k);
        if (st == PSA_SUCCESS)
            st = psa_mac_compute(k, PSA_ALG_HMAC(PSA_ALG_SHA_256), (const uint8_t *)c->nonce, strlen(c->nonce), mac,
                                 sizeof(mac), &mac_len);
        psa_destroy_key(k);
        if (st != PSA_SUCCESS || mac_len != sizeof(mac)) return -1;
        for (i = 0; i < 32; i++) snprintf(proof + i * 2, 3, "%02x", mac[i]);
        ludport_put_text(&v, "playerId", s->player_id);
        ludport_put_text(&v, "proof", proof);
        mbedtls_platform_zeroize(mac, sizeof(mac));
    } else {
        ludport_put_bool(&v, "register", 1);
    }
    if (ludport_send_whole(c, &v) != 0) return -1;
    c->hello_sent = 1;
    return 0;
}

static int fail(ludport_client *c, int err) {
    ludport_close(c);
    return err;
}

/* The caller doesn't want this connection any more (ludport_secure_options.keep_going). */
static int given_up(const secure_conn *s) { return !LUDPORT_KEEP_GOING(s->keep_going); }

static int handshake(secure_conn *s, unsigned long deadline) {
    int ret;
    unsigned long start = now_ms();
    unsigned int failures = ludport_entropy_failures();
    s->wait_ms = 100;
    while ((ret = mbedtls_ssl_handshake(&s->ssl)) != 0) {
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (now_ms() > deadline) return LUDPORT_SECURE_TIMEOUT;
            if (given_up(s)) return LUDPORT_SECURE_CLOSED;
            continue;
        }
        g.info.mbedtls_error = ret;
        g.info.verify_flags = mbedtls_ssl_get_verify_result(&s->ssl);
        if (ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            unsigned int f = g.info.verify_flags;
            unsigned int time_flags = MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE;
            /* A chain that is fine apart from its dates almost always means the device's clock is wrong. */
            if ((f & time_flags) && !(f & ~time_flags)) {
                set_device_date(clock_fn(NULL));
                return LUDPORT_SECURE_CLOCK_WRONG;
            }
            return LUDPORT_SECURE_UNTRUSTED;
        }
        if (ret == MBEDTLS_ERR_SSL_ALLOC_FAILED || ret == PSA_ERROR_INSUFFICIENT_MEMORY) return LUDPORT_SECURE_NO_MEMORY;
        if (ret == PSA_ERROR_INSUFFICIENT_ENTROPY || ludport_entropy_failures() != failures) return LUDPORT_SECURE_NO_RANDOMNESS;
        return LUDPORT_SECURE_HANDSHAKE_FAILED;
    }
    g.info.handshake_ms = now_ms() - start;
    g.info.resumed = s->certs_checked == 0; /* a resumed session skips the certificate checks */
    snprintf(g.info.tls_version, sizeof(g.info.tls_version), "%s", mbedtls_ssl_get_version(&s->ssl));
    snprintf(g.info.cipher_suite, sizeof(g.info.cipher_suite), "%s", mbedtls_ssl_get_ciphersuite(&s->ssl));
    return LUDPORT_SECURE_OK;
}

/* Opens the TLS 1.3 connection for s->host:s->port: trusts only roots_pem, requires a valid chain for that host name,
 * resumes a saved session for the same server, and completes the handshake before deadline. */
static int tls_open(secure_conn *s, const char *roots_pem, unsigned long deadline) {
    int ret, slot;
    long left;
    mbedtls_time_t now;
    now = clock_fn(NULL);
    if ((long)now < build_time() - CLOCK_SLACK_SECONDS) {
        set_device_date(now);
        return LUDPORT_SECURE_CLOCK_WRONG;
    }
    /* Every root must parse: a partly understood trust list is a configuration error, not a smaller list. */
    ret = mbedtls_x509_crt_parse(&s->ca, (const unsigned char *)roots_pem, strlen(roots_pem) + 1);
    if (ret != 0) {
        g.info.mbedtls_error = ret;
        return LUDPORT_SECURE_HANDSHAKE_FAILED;
    }
    ret = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        g.info.mbedtls_error = ret;
        return LUDPORT_SECURE_HANDSHAKE_FAILED;
    }
    mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&s->conf, &s->ca, NULL);
    mbedtls_ssl_conf_verify(&s->conf, on_verify, s);
    mbedtls_ssl_conf_read_timeout(&s->conf, 100);
    if (mbedtls_ssl_setup(&s->ssl, &s->conf) != 0) return LUDPORT_SECURE_NO_MEMORY;
    if (mbedtls_ssl_set_hostname(&s->ssl, s->host) != 0) return LUDPORT_SECURE_BAD_OPTIONS;
    slot = session_slot(s->host, s->port);
    if (slot >= 0) mbedtls_ssl_set_session(&s->ssl, &g.sessions[slot].session);

    left = (long)(deadline - now_ms());
    s->fd = left > 0 ? ludport_tcp_open_within(s->host, s->port, (int)left, s->keep_going) : -1;
    if (s->fd < 0) return LUDPORT_SECURE_UNREACHABLE;
    mbedtls_ssl_set_bio(&s->ssl, s, bio_send, NULL, bio_recv_timeout);
    return handshake(s, deadline);
}

/* Internal: this attempt hit WORLD_UNAVAILABLE and another try follows (never returned to games). */
#define SECURE_WORLD_RETRY (-98)

static void secure_sleep_ms(int ms) {
#ifdef __PSP__
    sceKernelDelayThread((SceUInt)(ms * 1000));
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* One whole join: fresh connection, TLS, challenge, hello (proof with the stored credential or registration), welcome. */
static int secure_connect_once(ludport_client *c, const ludport_secure_options *o, ludport_on_message cb, void *user,
                               int swallow_world) {
    secure_conn *s;
    unsigned long deadline;
    unsigned opened;
    int ret, have_player;

    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->opened = opened = ludport_next_connection();
    memset(&g.info, 0, sizeof(g.info));
    g.device_date[0] = '\0';
    g.new_player_allowed = 1;
    if (!o || !o->host || !o->host[0] || !o->port || !o->public_key || !o->public_key[0] ||
        strlen(o->public_key) >= sizeof(s->public_key) || (o->player_file && strlen(o->player_file) >= sizeof(s->player_file)))
        return LUDPORT_SECURE_BAD_OPTIONS;
    c->stay_here = o->stay_here;
    ludport_set_format(c, o->format);
    c->another_if_full = o->another_if_full;
    c->open_new = o->open_new;
    c->raw_numbers = o->keep_going != NULL;
    if (o->wait_in_line) ludport_wait_in_line(c, o->line_ticket);
    ret = ludport_secure_init();
    if (ret != LUDPORT_SECURE_OK) return ret;
    deadline = now_ms() + (unsigned long)(o->timeout_ms > 0 ? o->timeout_ms : DEFAULT_TIMEOUT_MS); /* the network's time only */

    s = (secure_conn *)calloc(1, sizeof(*s));
    if (!s) return LUDPORT_SECURE_NO_MEMORY;
    s->t.rbuf = (unsigned char *)malloc(SECURE_RX_BYTES);
    if (!s->t.rbuf) {
        free(s);
        return LUDPORT_SECURE_NO_MEMORY;
    }
    s->t.rcap = SECURE_RX_BYTES;
    s->t.max_frame = SECURE_MAX_FRAME;
    s->t.send = t_send;
    s->t.recv = t_recv;
    s->t.capture = t_capture;
    s->t.close = t_close;
    s->fd = -1;
    if (o->player_file) strcpy(s->player_file, o->player_file);
    strcpy(s->public_key, o->public_key);
    s->player = o->player;
    s->swallow_world = swallow_world;
    s->keep_going = o->keep_going;
    snprintf(s->host, sizeof(s->host), "%s", o->host);
    s->port = o->port;
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->ca);
    c->transport = &s->t;

    have_player = read_player_file(s);
    if (have_player < 0) return fail(c, LUDPORT_SECURE_PLAYER_FILE);

    ret = tls_open(s, o->ca_pem ? o->ca_pem : ludport_roots_game, deadline);
    if (ret != LUDPORT_SECURE_OK) return fail(c, ret);
    c->fd = s->fd;

    /* Join: the challenge nonce, then a proof of the saved player or a registration, then the welcome. */
    while (c->nonce[0] == '\0') {
        if (ludport_poll(c, NULL, NULL, 50) < 0) return fail(c, LUDPORT_SECURE_CLOSED);
        if (now_ms() > deadline) return fail(c, LUDPORT_SECURE_TIMEOUT);
        if (given_up(s)) return fail(c, LUDPORT_SECURE_CLOSED);
    }
    s->list_only = o->list_only;
    if ((o->list_only ? ludport_ask_rooms(c, o->public_key) : send_hello(c, s, o, have_player)) != 0)
        return fail(c, LUDPORT_SECURE_CLOSED);
    while (o->list_only ? !s->listed : !s->welcomed) {
        int r = ludport_poll(c, cb, user, 50);
        /* The callback opened another connection, say to the server a ROOM_ON_OTHER_SERVER named: s is gone, and what
         * became of that one is the answer. */
        if (c->opened != opened) {
            const secure_conn *other = (const secure_conn *)c->transport;
            return c->fd < 0 ? LUDPORT_SECURE_CLOSED : !other || other->welcomed || other->listed ? LUDPORT_SECURE_OK : LUDPORT_SECURE_WAITING;
        }
        if (!c->transport) return LUDPORT_SECURE_CLOSED; /* the callback closed the connection */
        if (s->rejected) return fail(c, LUDPORT_SECURE_PLAYER_REJECTED);
        if (s->server_error)
            return fail(c, s->world_unavailable && swallow_world ? SECURE_WORLD_RETRY : LUDPORT_SECURE_SERVER_ERROR);
        if (r < 0) return fail(c, LUDPORT_SECURE_CLOSED);
        if (s->waiting && !s->welcomed) return LUDPORT_SECURE_WAITING;
        if (now_ms() > deadline) return fail(c, LUDPORT_SECURE_TIMEOUT);
        if (given_up(s)) return fail(c, LUDPORT_SECURE_CLOSED);
    }
    if (s->player_file_failed) {
        /* Joined, but the new player could not be saved: the next launch would be a new player. Say so. */
        return fail(c, LUDPORT_SECURE_PLAYER_FILE);
    }
    return LUDPORT_SECURE_OK;
}

int ludport_secure_connect(ludport_client *c, const ludport_secure_options *o, ludport_on_message cb, void *user) {
    int attempt, r;
    /* A kept world (ADR 0044) that can't open this moment answers WORLD_UNAVAILABLE: the stored world is unchanged
     * and the room opens again shortly, so retry the whole join three more times after 1, 2 and 3 seconds, then
     * report the server's error to the game (same rule as the JS, Swift and Kotlin libraries). */
    for (attempt = 0; attempt < 4; attempt++) {
        r = secure_connect_once(c, o, cb, user, attempt < 3);
        if (r != SECURE_WORLD_RETRY) return r;
        if (o->keep_going) {
            int waited;
            for (waited = 0; waited < 1000 * (attempt + 1) && LUDPORT_KEEP_GOING(o->keep_going); waited += 50) secure_sleep_ms(50);
            if (!LUDPORT_KEEP_GOING(o->keep_going)) return LUDPORT_SECURE_CLOSED;
        } else {
            secure_sleep_ms(1000 * (attempt + 1));
        }
    }
    return LUDPORT_SECURE_SERVER_ERROR; /* not reached: the fourth attempt never asks for a retry */
}

int ludport_secure_player_saved(const ludport_client *c) {
    return !c->transport || !((const secure_conn *)c->transport)->player_file_failed;
}

int ludport_secure_new_player_allowed(void) { return g.new_player_allowed; }

int ludport_secure_start_new_player(const char *player_file) { return ludport_store_set_aside(player_file); }

const char *ludport_secure_device_date(void) { return g.device_date; }

/* ---------- HTTPS requests (the HTTP API, for data calls) ---------- */

void ludport_https_request_init(ludport_https_request *r) {
    memset(r, 0, sizeof(*r));
    r->method = "GET";
    r->port = 443;
    r->timeout_ms = DEFAULT_TIMEOUT_MS;
}

/* Header values and the path go into the request line or a header: no control characters, no spaces in the path. */
static int header_safe(const char *v, int allow_space) {
    for (; v && *v; v++)
        if ((unsigned char)*v < 0x20 || *v == 0x7f || (!allow_space && *v == ' ')) return 0;
    return 1;
}

static int tls_write_all(secure_conn *s, const char *p, size_t n, unsigned long deadline) {
    while (n > 0) {
        int w = mbedtls_ssl_write(&s->ssl, (const unsigned char *)p, n);
        if (w == MBEDTLS_ERR_SSL_WANT_WRITE || w == MBEDTLS_ERR_SSL_WANT_READ) {
            if (now_ms() > deadline) return LUDPORT_SECURE_TIMEOUT;
            continue;
        }
        if (w <= 0) return LUDPORT_SECURE_CLOSED;
        p += w;
        n -= (size_t)w;
    }
    return LUDPORT_SECURE_OK;
}

/* Reads what has arrived (waiting up to 100 ms). Returns bytes, 0 at the end of the response stream, or an error. */
static int tls_read_some(secure_conn *s, unsigned char *p, size_t n, unsigned long deadline) {
    s->wait_ms = 100;
    for (;;) {
        int r = mbedtls_ssl_read(&s->ssl, p, n);
        if (r > 0) return r;
        if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            save_session(s);
            continue;
        }
        if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) return LUDPORT_SECURE_CLOSED;
        if (now_ms() > deadline) return LUDPORT_SECURE_TIMEOUT;
    }
}

static int lower_eq(const char *a, const char *b, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

/* Parses the status line and the headers this client needs. Returns 0, or -1 for a response it can't read. */
static int parse_head(char *head, int *status, long *length, int *chunked) {
    char *line = head, *next;
    *status = 0;
    *length = -1;
    *chunked = 0;
    if (strncmp(head, "HTTP/1.", 7) != 0 || head[8] != ' ') return -1;
    *status = atoi(head + 9);
    if (*status < 100 || *status > 599) return -1;
    while ((next = strstr(line, "\r\n")) != NULL) {
        *next = '\0';
        if (lower_eq(line, "content-length:", 15)) {
            char *end;
            long v = strtol(line + 15, &end, 10);
            if (v < 0 || end == line + 15) return -1;
            *length = v;
        } else if (lower_eq(line, "transfer-encoding:", 18)) {
            const char *v = line + 18;
            while (*v == ' ') v++;
            if (!lower_eq(v, "chunked", 7)) return -1; /* no other transfer coding is asked for or understood */
            *chunked = 1;
        }
        line = next + 2;
    }
    return 0;
}

/* Decodes a chunked body in place. Returns the decoded length, or -1 if it is incomplete or malformed. */
static long dechunk(char *buf, size_t n) {
    size_t in = 0, out = 0;
    for (;;) {
        char *end;
        unsigned long size;
        char *crlf;
        if (in >= n) return -1;
        size = strtoul(buf + in, &end, 16);
        if (end == buf + in) return -1;
        crlf = strstr(end, "\r\n"); /* chunk extensions, if any, end at the line break */
        if (!crlf || (size_t)(crlf - buf) >= n) return -1;
        in = (size_t)(crlf - buf) + 2;
        if (size == 0) return (long)out; /* trailers are ignored */
        if (size > n - in || n - in - size < 2 || buf[in + size] != '\r' || buf[in + size + 1] != '\n') return -1;
        memmove(buf + out, buf + in, size);
        out += size;
        in += size + 2;
    }
}

int ludport_https_send(const ludport_https_request *r, ludport_https_response *res) {
    secure_conn *s;
    ludport_client c;
    unsigned long deadline;
    char head[1024];
    size_t used = 0, head_len = 0, body_start = 0;
    long length = -1;
    int ret, chunked = 0, n;
    char *buf;
    size_t cap;

    memset(&g.info, 0, sizeof(g.info));
    g.device_date[0] = '\0';
    if (!res || !res->body || res->body_size < 2) return LUDPORT_SECURE_BAD_OPTIONS;
    res->status = 0;
    res->body_len = 0;
    /* res->body is cleared only after the request is sent: callers may reuse that buffer for the request body. */
    if (!r || !r->host || !r->host[0] || !r->port || !r->path || r->path[0] != '/' || !r->method || !r->method[0] ||
        !header_safe(r->host, 0) || !header_safe(r->path, 0) || !header_safe(r->method, 0) ||
        !header_safe(r->authorization, 1) || !header_safe(r->idempotency_key, 0) || !header_safe(r->content_type, 0) ||
        (r->body_len && !r->body))
        return LUDPORT_SECURE_BAD_OPTIONS;
    ret = ludport_secure_init();
    if (ret != LUDPORT_SECURE_OK) return ret;
    deadline = now_ms() + (unsigned long)(r->timeout_ms > 0 ? r->timeout_ms : DEFAULT_TIMEOUT_MS); /* the network's time only */
    n = snprintf(head, sizeof(head),
                 "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: ludport-c/%s\r\nAccept: application/json\r\n"
                 "Connection: close\r\n%s%s%s%s%s%s%s%s%s",
                 r->method, r->path, r->host, LUDPORT_CLIENT_VERSION, r->authorization ? "Authorization: " : "",
                 r->authorization ? r->authorization : "", r->authorization ? "\r\n" : "",
                 r->idempotency_key ? "Idempotency-Key: " : "", r->idempotency_key ? r->idempotency_key : "",
                 r->idempotency_key ? "\r\n" : "",
                 r->body_len ? "Content-Type: " : "", r->body_len ? (r->content_type ? r->content_type : "application/json") : "",
                 r->body_len ? "\r\n" : "");
    if (n < 0 || (size_t)n >= sizeof(head) - 40) return LUDPORT_SECURE_BAD_OPTIONS;
    head_len = (size_t)n;
    if (r->body_len || strcmp(r->method, "POST") == 0 || strcmp(r->method, "PUT") == 0 || strcmp(r->method, "PATCH") == 0)
        head_len += (size_t)snprintf(head + head_len, sizeof(head) - head_len, "Content-Length: %lu\r\n", (unsigned long)r->body_len);
    head_len += (size_t)snprintf(head + head_len, sizeof(head) - head_len, "\r\n");

    s = (secure_conn *)calloc(1, sizeof(*s));
    if (!s) return LUDPORT_SECURE_NO_MEMORY;
    /* The response is read straight into the caller's buffer; headers land there first and are moved out. */
    buf = res->body;
    cap = res->body_size - 1;
    s->fd = -1;
    snprintf(s->host, sizeof(s->host), "%s", r->host);
    s->port = r->port;
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->ca);
    memset(&c, 0, sizeof(c));
    c.fd = -1;
    c.transport = &s->t;
    s->t.close = t_close;

    ret = tls_open(s, r->ca_pem ? r->ca_pem : ludport_roots_api, deadline);
    if (ret == LUDPORT_SECURE_OK) ret = tls_write_all(s, head, head_len, deadline);
    if (ret == LUDPORT_SECURE_OK && r->body_len) ret = tls_write_all(s, r->body, r->body_len, deadline);
    res->body[0] = '\0';

    /* Read the whole response (the server closes after it: Connection: close). */
    while (ret == LUDPORT_SECURE_OK) {
        if (used == cap) {
            ret = LUDPORT_SECURE_RESPONSE_TOO_LARGE;
            break;
        }
        n = tls_read_some(s, (unsigned char *)buf + used, cap - used, deadline);
        if (n < 0) {
            ret = n;
            break;
        }
        if (n == 0) break;
        used += (size_t)n;
        buf[used] = '\0';
        if (!body_start) {
            char *end = strstr(buf, "\r\n\r\n");
            if (end) {
                body_start = (size_t)(end - buf) + 4;
                end[2] = '\0';
                if (parse_head(buf, &res->status, &length, &chunked) != 0) ret = LUDPORT_SECURE_BAD_RESPONSE;
            } else if (used > 8192) {
                ret = LUDPORT_SECURE_BAD_RESPONSE;
            }
        }
        /* With a Content-Length, stop as soon as the body is complete. */
        if (ret == LUDPORT_SECURE_OK && body_start && !chunked && length >= 0 && used - body_start >= (size_t)length) break;
    }
    t_close(&c);

    if (ret == LUDPORT_SECURE_OK) {
        size_t got = body_start ? used - body_start : 0;
        long len;
        if (!body_start) ret = LUDPORT_SECURE_BAD_RESPONSE;
        else if (chunked) {
            memmove(buf, buf + body_start, got);
            buf[got] = '\0';
            len = dechunk(buf, got);
            if (len < 0) ret = LUDPORT_SECURE_BAD_RESPONSE;
            else res->body_len = (size_t)len;
        } else if (length >= 0) {
            if (got < (size_t)length) ret = LUDPORT_SECURE_BAD_RESPONSE; /* cut off */
            else {
                memmove(buf, buf + body_start, (size_t)length);
                res->body_len = (size_t)length;
            }
        } else {
            memmove(buf, buf + body_start, got);
            res->body_len = got;
        }
    }
    if (ret != LUDPORT_SECURE_OK) {
        res->body_len = 0;
        if (ret != LUDPORT_SECURE_BAD_RESPONSE || res->status == 0) res->status = 0;
    }
    buf[res->body_len] = '\0';
    return ret;
}

void ludport_secure_last_info(ludport_secure_info *out) {
    *out = g.info;
    out->heap_now = heap_now;
    out->heap_peak = heap_peak;
}

/* ---------- errors: code, message and fix ---------- */

typedef struct {
    int err;
    const char *code, *message, *fix;
} error_text;

static const error_text ERRORS[] = {
    {LUDPORT_SECURE_OK, "OK", "Connected securely.", ""},
    {LUDPORT_SECURE_BAD_OPTIONS, "SECURE_BAD_OPTIONS", "The game's connection settings are incomplete.",
     "Set host (a server name, not an IP address), port and the game's public key, then try again."},
    {LUDPORT_SECURE_NO_RANDOMNESS, "SECURE_NO_RANDOMNESS", "This device could not make secure random numbers.",
     "Restart the game. If it happens again, this device or emulator can't use secure connections."},
    {LUDPORT_SECURE_CLOCK_WRONG, "PSP_CLOCK_WRONG", "The date on this device is wrong, so the server can't be checked.",
     "Set today's date in Settings, System Settings, Date & Time Settings, then try again."},
    {LUDPORT_SECURE_UNREACHABLE, "SECURE_UNREACHABLE", "Could not reach the game server.",
     "Check the Wi-Fi connection and the server name, then try again."},
    {LUDPORT_SECURE_HANDSHAKE_FAILED, "SECURE_HANDSHAKE_FAILED", "The secure connection to the game server failed.",
     "Try again. If it keeps failing, check that the port is the server's TLS port (8790)."},
    {LUDPORT_SECURE_UNTRUSTED, "SECURE_UNTRUSTED", "The game server could not prove who it is.",
     "Check the server name in the game's settings. On public Wi-Fi, sign in to the network first. Never continue anyway."},
    {LUDPORT_SECURE_NO_MEMORY, "SECURE_NO_MEMORY", "Not enough memory for a secure connection.",
     "Close other connections or free memory in the game (it needs about 120 KB), then try again."},
    {LUDPORT_SECURE_TIMEOUT, "SECURE_TIMEOUT", "The game server took too long to answer.",
     "Check the Wi-Fi signal and try again."},
    {LUDPORT_SECURE_PLAYER_REJECTED, "PLAYER_AUTH_FAILED", "This device could not sign in as its saved player.",
     "The saved player is kept. Offer recovery, or start a new player only if the player chooses to."},
    {LUDPORT_SECURE_PLAYER_FILE, "PLAYER_FILE_FAILED", "The player could not be saved or read on this device.",
     "Check that the Memory Stick is in, not full and not write-protected, then try again."},
    {LUDPORT_SECURE_SERVER_ERROR, "SECURE_SERVER_ERROR", "The game server refused to join.",
     "Show the error the game received (its message and fix)."},
    {LUDPORT_SECURE_CLOSED, "SECURE_CLOSED", "The game server closed the connection.", "Try again in a moment."},
    {LUDPORT_SECURE_RESPONSE_TOO_LARGE, "SECURE_RESPONSE_TOO_LARGE", "The server's answer did not fit in the game's buffer.",
     "Give the request a bigger response buffer (body_size), or ask for less data at once."},
    {LUDPORT_SECURE_EMULATOR, "SECURE_EMULATOR_UNSUPPORTED", "Secure connections need a real PSP: this emulator can't make secure keys.",
     "Play on a real PSP. In an emulator, join as a guest if the game allows plaintext connections."},
    {LUDPORT_SECURE_BAD_RESPONSE, "SECURE_BAD_RESPONSE", "The server's answer was cut off or could not be read.",
     "Try again. If it keeps happening, check that host is the Ludport API (api.ludport.com)."},
    {LUDPORT_SECURE_WAITING, "WAITING", "The game is full. The player is waiting in line.", ""},
};

static const error_text *find_error(int err) {
    size_t i;
    for (i = 0; i < sizeof(ERRORS) / sizeof(ERRORS[0]); i++)
        if (ERRORS[i].err == err) return &ERRORS[i];
    return &ERRORS[5]; /* handshake failed */
}

const char *ludport_secure_error_code(int err) { return find_error(err)->code; }
const char *ludport_secure_error_message(int err) { return find_error(err)->message; }
const char *ludport_secure_error_fix(int err) { return find_error(err)->fix; }

const struct ludport_session_secure *ludport_session_use_secure(void) {
    static const struct ludport_session_secure secure = {ludport_secure_init, ludport_secure_connect,
                                                         ludport_secure_error_code, ludport_secure_error_message,
                                                         ludport_secure_error_fix, ludport_secure_player_saved};
    return &secure;
}

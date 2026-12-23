/*
 * Ludport C client (see LICENSE): the session. See ludport_session.h for the API.
 *
 * Two threads touch this file's data: the game's thread (every public function) and the session's own thread
 * (everything from "the session's thread" down). They share no lock, so the game's thread can never wait for the
 * other one:
 * - messages go through two rings with one writer and one reader each (ring_put, ring_peek);
 * - options (game to session) and the status (session to game) go through mailboxes that hold the newest value;
 * - `want` says which run the game wants. It counts up: odd means run, even means stopped. Everything that belongs to
 *   a run carries its number, so whatever is left over from an earlier run is recognised and thrown away.
 */
/* Apple's headers hide MSG_NOSIGNAL and others when only _POSIX_C_SOURCE is set (ludport_transport.h). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "ludport_session.h"
#include "ludport_secure.h"
#include "ludport_transport.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __PSP__
#include <pspsdk.h>
#include <pspthreadman.h>
#else
#include <pthread.h>
#endif
/* Tests on a computer can stand in for the Wi-Fi functions of ludport_psp.h. */
#if defined(__PSP__) || defined(LUDPORT_SESSION_FAKE_WIFI)
#define HAS_WIFI 1
#include "ludport_psp.h"
#endif

/* Times in milliseconds. The tests build with shorter ones. */
#ifndef LUDPORT_SESSION_PING_AFTER_MS
#define LUDPORT_SESSION_PING_AFTER_MS 8000 /* nothing arrived for this long: ask the server for an answer */
#endif
#ifndef LUDPORT_SESSION_LOST_AFTER_MS
#define LUDPORT_SESSION_LOST_AFTER_MS 25000 /* nothing arrived for this long, pings included: the connection is lost */
#endif
#ifndef LUDPORT_SESSION_CONNECT_MS
#define LUDPORT_SESSION_CONNECT_MS 8000 /* reaching a server */
#endif
#ifndef LUDPORT_SESSION_ANSWER_MS
#define LUDPORT_SESSION_ANSWER_MS 8000 /* each of the server's two answers while joining */
#endif
#ifndef LUDPORT_SESSION_SECURE_MS
#define LUDPORT_SESSION_SECURE_MS 20000 /* the whole secure join */
#endif
#ifndef LUDPORT_SESSION_RETRY_MS
#define LUDPORT_SESSION_RETRY_MS 1000 /* first wait before another try; it doubles each time */
#endif
#ifndef LUDPORT_SESSION_RETRY_MAX_MS
#define LUDPORT_SESSION_RETRY_MAX_MS 30000
#endif
#ifndef LUDPORT_SESSION_STABLE_MS
#define LUDPORT_SESSION_STABLE_MS 20000 /* online this long: the next loss starts counting tries from zero */
#endif
#define PING_AGAIN_MS (LUDPORT_SESSION_PING_AFTER_MS / 2)
/* Lost Wi-Fi has its own, short waits: joining it takes the PSP about five seconds anyway, and no server is troubled. */
#ifndef LUDPORT_SESSION_WIFI_AGAIN_MS
#define LUDPORT_SESSION_WIFI_AGAIN_MS 1000 /* after a join that failed; the first one starts at once */
#endif
#ifndef LUDPORT_SESSION_WIFI_TRY_MS
#define LUDPORT_SESSION_WIFI_TRY_MS 15000 /* times max_tries: how long to go on without Wi-Fi, two minutes */
#endif
#define CHECK_MS 1000        /* how often the clock is looked at */
#define WIFI_CHECK_MS 250    /* how often Wi-Fi and its switch are looked at */
#define AFTER_SLEEP_MS (LUDPORT_SESSION_LOST_AFTER_MS / 5) /* after a sleep: how long the server may take to answer */
#define WIFI_JOIN_MS 20000   /* each saved Wi-Fi connection */
#define WIFI_LEAVE_MS 5000   /* how long the PSP may take to leave Wi-Fi */
#define SHUTDOWN_MS 500
#define SWITCH_FIX "Turn on the WLAN switch on the side of the PSP. The game then reconnects by itself."
#define POLL_MS 8
#define DEFAULT_TRIES 8
#define FIRST_ROUNDS 3 /* rounds over the servers before the player has been online once */
#define DEFAULT_PRIORITY 0x28
#define STACK_PLAIN (16 * 1024)
#define STACK_SECURE (32 * 1024)

#define LOAD(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define SWAP(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)

static int compare_and_set(int *p, int expected, int value) {
    return __atomic_compare_exchange_n(p, &expected, value, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static unsigned long now_ms(void) {
#ifdef __PSP__
    return (unsigned long)(sceKernelGetSystemTimeWide() / 1000);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000L);
#endif
}

static void sleep_ms(int ms) {
#ifdef __PSP__
    sceKernelDelayThread((SceUInt)ms * 1000);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* ---------- a ring of entries: one thread puts, another takes ---------- */

typedef struct {
    unsigned short kind, tag, type_len, len;
} entry; /* 8 bytes, then the type with its NUL, and the data */

typedef struct {
    unsigned char *mem;
    unsigned size;
    unsigned head; /* next to take; written by the reader */
    unsigned tail; /* next to put; written by the writer */
} ring;

enum { ENTRY_WRAP = 0, ENTRY_MESSAGE, ENTRY_LOAN, ENTRY_ME, ENTRY_SHARED, ENTRY_EVENT, ENTRY_TO, ENTRY_PING, ENTRY_SHARED_NOW, ENTRY_MAP };

static unsigned entry_size(size_t type_len, size_t len) {
    return (unsigned)((sizeof(entry) + type_len + 1 + len + 7) & ~(size_t)7);
}

/* An entry is never split. One of at most half the ring always fits once the ring is empty, wherever its ends are. */
static int ring_can_hold(const ring *r, size_t type_len, size_t len) {
    return len < r->size && type_len < 256 && entry_size(type_len, len) < r->size / 2;
}

/* Returns 1 when the entry is in, 0 when there is no room right now. */
static int ring_put(ring *r, int kind, unsigned tag, const char *type, size_t type_len, const void *data, size_t len) {
    unsigned head = LOAD(&r->head), tail = r->tail, need = entry_size(type_len, len), next;
    entry *e;
    if (tail >= head) {
        /* Free: from tail to the end, and from the start to head. head == tail means empty, so tail never catches up. */
        if (r->size - tail < need + (head == 0 ? 8 : 0)) {
            if (head < need + 8) return 0;
            ((entry *)(void *)(r->mem + tail))->kind = ENTRY_WRAP;
            tail = 0;
        }
    } else if (head - tail < need + 8) {
        return 0;
    }
    e = (entry *)(void *)(r->mem + tail);
    e->kind = (unsigned short)kind;
    e->tag = (unsigned short)tag;
    e->type_len = (unsigned short)type_len;
    e->len = (unsigned short)len;
    memcpy(e + 1, type, type_len);
    ((char *)(e + 1))[type_len] = '\0';
    if (len > 0) memcpy((char *)(e + 1) + type_len + 1, data, len);
    next = tail + need;
    STORE(&r->tail, next == r->size ? 0 : next);
    return 1;
}

/* The oldest entry before `end`, or NULL. It stays in the ring until ring_drop. */
static entry *ring_peek(ring *r, unsigned end) {
    entry *e;
    if (r->head == end) return NULL;
    e = (entry *)(void *)(r->mem + r->head);
    if (e->kind == ENTRY_WRAP) {
        STORE(&r->head, 0);
        if (end == 0) return NULL;
        e = (entry *)(void *)r->mem;
    }
    return e;
}

static void ring_drop(ring *r, const entry *e) {
    unsigned next = r->head + entry_size(e->type_len, e->len);
    STORE(&r->head, next == r->size ? 0 : next);
}

static char *entry_type(entry *e) { return (char *)(e + 1); }
static const unsigned char *entry_data(const entry *e) { return (const unsigned char *)(e + 1) + e->type_len + 1; }

/* ---------- a mailbox with three slots: the writer fills one, the reader reads another, the newest waits in between */

#define MAIL_NEW 4
typedef struct {
    int between; /* slot number, plus MAIL_NEW when the reader hasn't seen it */
    int writer, reader;
} mailbox;

static void mail_send(mailbox *m) { m->writer = SWAP(&m->between, m->writer | MAIL_NEW) & 3; }
static void mail_receive(mailbox *m) {
    if (LOAD(&m->between) & MAIL_NEW) m->reader = SWAP(&m->between, m->reader) & 3;
}

/* ---------- shared data ---------- */

typedef struct {
    char public_key[96];
    char name[80];
    char room[40];
    char player_file[160];
    char host[LUDPORT_SESSION_SERVERS][72];
    unsigned short port[LUDPORT_SESSION_SERVERS];
    int servers;
    int max_tries;
    int stay_here, format, another_if_full, open_new, list_only;
    int wait_in_line, confirm_turn;
    const struct ludport_session_secure *secure;
    const char *ca_pem;
} settings;

typedef struct {
    int run; /* the run this is about */
    ludport_session_status state;
    int place; /* in line */
    char code[40];
    char problem[200];
    char fix[320];
} status;

/* Word-aligned memory for the rings. */
static unsigned long long out_mem[LUDPORT_SESSION_OUT_BYTES / 8], in_mem[LUDPORT_SESSION_IN_BYTES / 8];

static struct {
    int want;   /* odd: run; even: stopped (see the top) */
    int go;     /* 0 tells the current run to give up; only the session's thread sets it to 1 */
    int quit;   /* QUIT_...: shutdown() asked the thread to end */
    int joined; /* number of the current join while online, 0 otherwise; counts up over the program's life */
    int joined_run; /* the run that join belongs to */
    int unsent;
    int take;   /* the run whose player wants the place that is held for them */
    int job;    /* JOB_... */
    int loan;   /* LOAN_...: a message too big for the ring, lent to the game from the receive buffer */
    int thread; /* THREAD_... */
    /* Totals. The game's thread writes queued_*, the session's thread the rest. */
    unsigned queued_messages, queued_bytes, done_messages, done_bytes;
    unsigned sent_messages, sent_bytes, received_messages, received_bytes;

    ring out, in;
    settings options[3];
    mailbox options_mail;
    status states[3];
    mailbox status_mail;

    void (*job_run)(void *user);
    void (*job_done)(void *user);
    void *job_user;
    const unsigned char *loan_frame;
    size_t loan_size;

    /* only the game's thread */
    int in_update;
    int stack_size;
    int seen_run; /* the run that you and host are about */
    char you[40], host[40];
    ludport_players players; /* as of the messages update() has delivered */
    /* only the session's thread */
    ludport_client client;
} s = {.out = {.mem = (unsigned char *)out_mem, .size = sizeof(out_mem)},
       .in = {.mem = (unsigned char *)in_mem, .size = sizeof(in_mem)},
       .options_mail = {1, 0, 2},
       .status_mail = {1, 0, 2}};

enum { JOB_NONE = 0, JOB_WAITING, JOB_RUNNING, JOB_FINISHED };
enum { LOAN_NONE = 0, LOAN_OFFERED, LOAN_TAKEN };
enum { QUIT_NO = 0, QUIT_ASKED, QUIT_SURE }; /* sure: the thread is past its last look at start() */
enum { THREAD_NONE = 0, THREAD_ALIVE, THREAD_ENDED };

static void session_main(void);

/* ---------- the thread and its wake-up signal ---------- */

#ifdef __PSP__
static SceUID thread_id = -1, wake_id = -1;

static int thread_entry(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    pspSdkDisableFPUExceptions(); /* or a job that divides by zero, or meets a number that is too large, ends the game */
    session_main();
    return 0;
}

static void wake(void) {
    if (wake_id >= 0) sceKernelSignalSema(wake_id, 1);
}

/* Waits for wake(). Sleeps without using the CPU. */
static void wait_for_wake(void) { sceKernelWaitSema(wake_id, 1, NULL); }

static int thread_start(int priority, int stack) {
    if (wake_id < 0) wake_id = sceKernelCreateSema("ludport_wake", 0, 0, 1, NULL);
    if (wake_id < 0) return -1;
    thread_id = sceKernelCreateThread("ludport_session", thread_entry, priority, stack, PSP_THREAD_ATTR_USER, NULL);
    if (thread_id < 0) return -1;
    STORE(&s.thread, THREAD_ALIVE);
    if (sceKernelStartThread(thread_id, 0, NULL) < 0) {
        sceKernelDeleteThread(thread_id);
        STORE(&s.thread, THREAD_NONE);
        return -1;
    }
    return 0;
}

static void thread_clean_up(void) {
    sceKernelWaitThreadEnd(thread_id, NULL);
    sceKernelDeleteThread(thread_id);
    STORE(&s.thread, THREAD_NONE);
}
#else
static pthread_t thread_id;
static pthread_mutex_t wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake_cond = PTHREAD_COND_INITIALIZER;
static int wake_flag = 0;

static void *thread_entry(void *arg) {
    (void)arg;
    session_main();
    return NULL;
}

static void wake(void) {
    pthread_mutex_lock(&wake_lock);
    wake_flag = 1;
    pthread_cond_signal(&wake_cond);
    pthread_mutex_unlock(&wake_lock);
}

static void wait_for_wake(void) {
    pthread_mutex_lock(&wake_lock);
    while (!wake_flag) pthread_cond_wait(&wake_cond, &wake_lock);
    wake_flag = 0;
    pthread_mutex_unlock(&wake_lock);
}

static int thread_start(int priority, int stack) {
    (void)priority;
    (void)stack; /* the system's default is plenty on a computer */
    STORE(&s.thread, THREAD_ALIVE);
    if (pthread_create(&thread_id, NULL, thread_entry, NULL) != 0) {
        STORE(&s.thread, THREAD_NONE);
        return -1;
    }
    return 0;
}

static void thread_clean_up(void) {
    pthread_join(thread_id, NULL);
    STORE(&s.thread, THREAD_NONE);
}
#endif

/* ---------- the game's thread ---------- */

void ludport_session_options_init(ludport_session_options *o) { memset(o, 0, sizeof(*o)); }

/* Copies text, or returns 1 when it doesn't fit. */
static int copy_text(char *out, size_t size, const char *text) {
    size_t n = text ? strlen(text) : 0;
    if (n >= size) return 1;
    memcpy(out, text ? text : "", n);
    out[n] = '\0';
    return 0;
}

int ludport_session_start(const ludport_session_options *o) {
    settings *to = &s.options[s.options_mail.writer];
    int want = LOAD(&s.want), i, bad, stack;
    if (want & 1) {
        ludport_session_status now = ludport_session_state();
        if (now != LUDPORT_SESSION_FULL && now != LUDPORT_SESSION_FAILED && now != LUDPORT_SESSION_OFF) return LUDPORT_SESSION_RUNNING;
    }
    if (!o || !o->public_key || !o->public_key[0] || !o->servers[0].host) return LUDPORT_SESSION_BAD_OPTIONS;
    memset(to, 0, sizeof(*to));
    bad = copy_text(to->public_key, sizeof(to->public_key), o->public_key);
    bad |= copy_text(to->name, sizeof(to->name), o->name && o->name[0] ? o->name : "Player");
    bad |= copy_text(to->room, sizeof(to->room), o->room);
    bad |= copy_text(to->player_file, sizeof(to->player_file), o->player_file);
    for (i = 0; i < LUDPORT_SESSION_SERVERS && o->servers[i].host && o->servers[i].host[0]; i++) {
        bad |= copy_text(to->host[i], sizeof(to->host[i]), o->servers[i].host) || !o->servers[i].port;
        to->port[i] = o->servers[i].port;
    }
    to->servers = i;
    to->max_tries = o->max_tries > 0 ? o->max_tries : DEFAULT_TRIES;
    to->stay_here = o->stay_here;
    to->format = o->format;
    to->another_if_full = o->another_if_full;
    to->open_new = o->open_new;
    to->list_only = o->list_only;
    to->wait_in_line = o->wait_in_line;
    to->confirm_turn = o->confirm_turn;
    to->secure = o->secure;
    to->ca_pem = o->ca_pem;
    if (bad || i == 0) return LUDPORT_SESSION_BAD_OPTIONS;

    stack = o->thread_stack > 0 ? o->thread_stack : o->secure ? STACK_SECURE : STACK_PLAIN;
    if (!compare_and_set(&s.quit, QUIT_ASKED, QUIT_NO) && LOAD(&s.quit) == QUIT_SURE) {
        /* After a shutdown() that gave up waiting: the thread is on its very last instructions. */
        while (LOAD(&s.thread) == THREAD_ALIVE) sleep_ms(1);
        if (LOAD(&s.thread) == THREAD_ENDED) thread_clean_up();
        STORE(&s.quit, QUIT_NO);
    }
    if (LOAD(&s.thread) != THREAD_NONE && stack > s.stack_size) return LUDPORT_SESSION_BAD_OPTIONS;
    STORE(&s.unsent, 0);
    mail_send(&s.options_mail);
    if (LOAD(&s.thread) == THREAD_NONE) {
        if (thread_start(o->thread_priority > 0 ? o->thread_priority : DEFAULT_PRIORITY, stack) != 0)
            return LUDPORT_SESSION_NO_THREAD;
        s.stack_size = stack;
    }
    if (!compare_and_set(&s.want, want, want + (want & 1 ? 2 : 1))) return LUDPORT_SESSION_OK; /* stop() came first */
    wake();
    return LUDPORT_SESSION_OK;
}

void ludport_session_stop(void) {
    int want = LOAD(&s.want);
    while (want & 1) {
        if (compare_and_set(&s.want, want, want + 1)) {
            STORE(&s.go, 0);
            wake();
            return;
        }
        want = LOAD(&s.want);
    }
}

int ludport_session_shutdown(void) {
    unsigned long start = now_ms();
    ludport_session_stop();
    if (LOAD(&s.thread) == THREAD_NONE) return 0;
    compare_and_set(&s.quit, QUIT_NO, QUIT_ASKED);
    wake();
    while (LOAD(&s.thread) != THREAD_ENDED) {
        /* Not killed when it takes too long: it may hold the memory allocator, and quitting ends it anyway. */
        if (now_ms() - start >= SHUTDOWN_MS) return 1;
        sleep_ms(5);
    }
    thread_clean_up();
    STORE(&s.quit, QUIT_NO);
    return 0;
}

static const status *current_status(void) {
    static const status off = {0, LUDPORT_SESSION_OFF, 0, "", "", ""};
#ifdef HAS_WIFI
    static const status starting = {0, LUDPORT_SESSION_JOINING_WIFI, 0, "", "", ""};
#else
    static const status starting = {0, LUDPORT_SESSION_CONNECTING, 0, "", "", ""};
#endif
    int want = LOAD(&s.want);
    if (!(want & 1)) return &off;
    return s.states[s.status_mail.reader].run == want ? &s.states[s.status_mail.reader] : &starting;
}

ludport_session_status ludport_session_state(void) {
    mail_receive(&s.status_mail);
    return current_status()->state;
}

const char *ludport_session_problem(void) { return current_status()->problem; }
const char *ludport_session_fix(void) { return current_status()->fix; }
const char *ludport_session_problem_code(void) { return current_status()->code; }
int ludport_session_line_place(void) { return current_status()->place; }

int ludport_session_take_seat(void) {
    if (ludport_session_state() != LUDPORT_SESSION_YOUR_TURN) return LUDPORT_SESSION_NOT_YOUR_TURN;
    STORE(&s.take, current_status()->run);
    return LUDPORT_SESSION_OK;
}

unsigned long ludport_session_unsent(void) { return (unsigned long)LOAD(&s.unsent); }

/* Keeps up with who is host, from the messages on their way to the game. */
static void note_host(const ludport_message *m, int run) {
    int welcome = strcmp(m->type, "welcome") == 0;
    if (!welcome && strcmp(m->type, "host") != 0 && strcmp(m->type, "joined") != 0 && strcmp(m->type, "left") != 0) return;
    if (welcome) {
        s.seen_run = run;
        s.host[0] = '\0';
        if (ludport_as_text(ludport_get(m->data, "you"), s.you, sizeof(s.you)) != 0) s.you[0] = '\0';
    }
    ludport_as_text(ludport_get(m->data, "host"), s.host, sizeof(s.host));
}

/* One frame from the session's thread. Returns 1 when it was a message for the game. */
static int hand_over(const unsigned char *frame, size_t size, int run, ludport_on_message cb, void *user) {
    ludport_message m;
    if (!ludport_message_read(&m, &s.players, frame, size) || strcmp(m.type, "numbers") == 0) return 0;
    note_host(&m, run);
    if (cb) cb(&m, user);
    return 1;
}

int ludport_session_is_host(void) {
    return s.you[0] && strcmp(s.you, s.host) == 0 && s.seen_run == LOAD(&s.want) && ludport_session_state() == LUDPORT_SESSION_ONLINE;
}

int ludport_session_update(ludport_on_message cb, void *user) {
    unsigned end = LOAD(&s.in.tail);
    int count = 0;
    entry *e;
    if (s.in_update) return 0;
    s.in_update = 1;
    mail_receive(&s.status_mail);
    /* Only what is here now: a flood of messages can't keep the game from drawing its frame. */
    while ((e = ring_peek(&s.in, end)) != NULL) {
        int want = LOAD(&s.want), mine = (want & 1) && e->tag == (unsigned short)want;
        if (e->kind == ENTRY_LOAN) {
            if (mine && compare_and_set(&s.loan, LOAN_OFFERED, LOAN_TAKEN)) {
                count += hand_over(s.loan_frame, s.loan_size, want, cb, user);
                STORE(&s.loan, LOAN_NONE);
            }
        } else if (mine) {
            count += hand_over(entry_data(e), e->len, want, cb, user);
        }
        ring_drop(&s.in, e);
    }
    if (LOAD(&s.job) == JOB_FINISHED) {
        void (*done)(void *) = s.job_done;
        void *done_user = s.job_user;
        STORE(&s.job, JOB_NONE); /* first, so done() can start the next job */
        if (done) done(done_user);
    }
    s.in_update = 0;
    return count;
}

/* What a queued message counts for: its values, its type, and a few bytes around them. */
static unsigned queued_size(size_t type_len, size_t len) { return (unsigned)(type_len + len) + 4; }

void ludport_session_get_traffic(ludport_session_traffic *out) {
    /* What was sent leaves the queue after it is counted as sent, so reading in this order never misses a message. */
    out->waiting_messages = s.queued_messages - LOAD(&s.done_messages);
    out->waiting_bytes = s.queued_bytes - LOAD(&s.done_bytes);
    out->sent_messages = LOAD(&s.sent_messages);
    out->sent_bytes = LOAD(&s.sent_bytes);
    out->received_messages = LOAD(&s.received_messages);
    out->received_bytes = LOAD(&s.received_bytes);
}

static int queue(int kind, int frame_kind, const char *to, const char *type, const void *value, size_t len) {
    int joined = LOAD(&s.joined), want = LOAD(&s.want);
    size_t type_len = type ? strlen(type) : 0, to_len = to ? strlen(to) : 0;
    char both[2 * 65]; /* the receiver, its NUL and the type */
    if (type_len > 64 || to_len > 64 || (kind == ENTRY_TO && to_len == 0)) return LUDPORT_SESSION_TOO_BIG;
    if (len + ludport_packed_overhead(frame_kind, to, type) > LUDPORT_MAX_FRAME) return LUDPORT_SESSION_TOO_BIG;
    if (to) {
        memcpy(both, to, to_len + 1);
        memcpy(both + to_len + 1, type ? type : "", type_len + 1);
        type = both;
        type_len += to_len + 1;
    }
    if (!ring_can_hold(&s.out, type_len, len)) return LUDPORT_SESSION_TOO_BIG;
    if (!(want & 1) || joined == 0 || LOAD(&s.joined_run) != want) return LUDPORT_SESSION_NOT_ONLINE;
    if (!ring_put(&s.out, kind, (unsigned)joined, type ? type : "", type_len, value, len)) return LUDPORT_SESSION_QUEUE_FULL;
    s.queued_messages++;
    s.queued_bytes += queued_size(type_len, len);
    return LUDPORT_SESSION_OK;
}

static int queue_values(int kind, int frame_kind, const char *to, const char *type, const ludport_values *v) {
    size_t n = v ? ludport_values_size(v) : 0;
    if (v && n == 0) return LUDPORT_SESSION_TOO_BIG; /* they didn't fit their buffer */
    return queue(kind, frame_kind, to, type, v ? v->buf : NULL, n);
}

int ludport_session_set_me(const ludport_values *patch) {
    return patch ? queue_values(ENTRY_ME, LUDPORT_FRAME_ME, NULL, NULL, patch) : LUDPORT_SESSION_BAD_OPTIONS;
}
int ludport_session_set_shared(const ludport_values *patch) {
    return patch ? queue_values(ENTRY_SHARED, LUDPORT_FRAME_SHARED, NULL, NULL, patch) : LUDPORT_SESSION_BAD_OPTIONS;
}
int ludport_session_set_shared_now(const ludport_values *patch) {
    return patch ? queue_values(ENTRY_SHARED_NOW, LUDPORT_FRAME_SHARED, NULL, NULL, patch) : LUDPORT_SESSION_BAD_OPTIONS;
}
int ludport_session_send_event(const char *name, const ludport_values *data) {
    return queue_values(ENTRY_EVENT, LUDPORT_FRAME_EVENT, NULL, name, data);
}
int ludport_session_send_to(const char *to, const char *name, const ludport_values *data) {
    return queue_values(ENTRY_TO, LUDPORT_FRAME_TO, to, name, data);
}
int ludport_session_send_event_bytes(const char *name, const void *bytes, size_t n) {
    unsigned char value[LUDPORT_MAX_FRAME];
    ludport_values v;
    ludport_values_start_list(&v, value, sizeof(value));
    ludport_put_bytes(&v, NULL, bytes, n);
    if (ludport_values_size(&v) == 0) return LUDPORT_SESSION_TOO_BIG;
    return queue(ENTRY_EVENT, LUDPORT_FRAME_EVENT, NULL, name, value + 1, ludport_values_size(&v) - 1); /* not the list */
}
int ludport_session_send_map(const void *frame, size_t n) {
    return n > 0 ? queue(ENTRY_MAP, 0, NULL, NULL, frame, n) : LUDPORT_SESSION_BAD_OPTIONS;
}
int ludport_session_ping(unsigned long number) {
    unsigned n = (unsigned)number;
    if (number == 0 || number > 0x7fffffffUL) return LUDPORT_SESSION_BAD_OPTIONS;
    return queue(ENTRY_PING, 0, NULL, NULL, &n, sizeof(n));
}

int ludport_session_run(void (*job)(void *user), void (*done)(void *user), void *user) {
    if (LOAD(&s.thread) != THREAD_ALIVE || LOAD(&s.quit)) return LUDPORT_SESSION_NO_THREAD;
    if (LOAD(&s.job) != JOB_NONE) return LUDPORT_SESSION_BUSY;
    s.job_run = job;
    s.job_done = done;
    s.job_user = user;
    STORE(&s.job, JOB_WAITING);
    wake();
    return LUDPORT_SESSION_OK;
}

/* ==================== the session's thread ==================== */

/* How a try, or being online, ended. */
typedef enum {
    END_STOPPED,  /* the game called stop() */
    END_TRY_AGAIN,
    END_WIFI,     /* no Wi-Fi: try again, see wait_for_wifi */
    END_REDIRECT, /* the player belongs on route_host */
    END_FULL,
    END_FAILED,   /* trying again won't help */
    END_ONLINE,   /* joined */
    END_LISTED    /* list_only: the game has the list */
} ending;

static struct {
    settings o;
    int run;
    ludport_session_status phase;
    int was_online; /* or in line, since this start(): a phase before online shows as reconnecting */
    char code[40], problem[200], fix[320];

    char room[40];     /* the room to go back to */
    char home[72];     /* the server it is on */
    unsigned short home_port;
    char route_host[72];
    unsigned short route_port;

    char token[65];    /* opens our held seat on `home` once (plaintext only). Never print it */
    unsigned long lost_at; /* when we lost that seat's connection */
    int rejoining;     /* this connection asked for the held seat instead of a new one */

    char ticket[65];   /* our place in line, for the next connection. Never print it */
    int waiting;       /* this connection is in line, or has a place held for it */
    int in_line;       /* the same, also while going to another server for that place */
    unsigned long waited_ms; /* how long this try was in line */

    int welcomed;      /* this connection got its welcome */
    int listed;        /* this connection got the list of rooms */
    int refused;       /* this connection got an error that ends it */
    int broken;        /* sending failed */
    unsigned long last_heard, last_ping;
    unsigned long asked, asked_at; /* the game's ping that has no answer yet (0: none), and when it was sent */
    unsigned long last_poll; /* when poll_room last finished: a long gap means the device slept */
    int joins;         /* counts every join, for s.joined */
    int first_join;    /* the oldest join whose queued messages still count (the same seat) */
    int wifi_used;     /* saved connection that worked last */
    int wifi_tries;    /* joins that failed since we last had Wi-Fi */
    unsigned long wifi_ms; /* how long we have been without it. Counts no time asleep */
    int wifi_leaving;  /* we told the PSP to leave Wi-Fi, and it may not have finished */
    unsigned random;
    ludport_traffic counted; /* the part of this connection's traffic that is in the totals */
    ludport_secure_player player; /* secure without player_file: the player, until the program ends. Never print it */
} me;

static int going(void) { return LOAD(&s.go); }

static void publish(void) {
    status *to = &s.states[s.status_mail.writer];
    to->run = me.run;
    if (me.phase >= LUDPORT_SESSION_ONLINE) to->state = me.phase;
    else if (me.in_line) to->state = LUDPORT_SESSION_WAITING;
    else to->state = me.was_online ? LUDPORT_SESSION_RECONNECTING : me.phase;
    to->place = me.phase == LUDPORT_SESSION_WAITING ? ludport_line_place(&s.client) : 0;
    snprintf(to->code, sizeof(to->code), "%s", me.code);
    snprintf(to->problem, sizeof(to->problem), "%s", me.problem);
    snprintf(to->fix, sizeof(to->fix), "%s", me.fix);
    mail_send(&s.status_mail);
}

static void set_phase(ludport_session_status phase) {
    me.phase = phase;
    publish();
}

/* Remembers what went wrong; the next publish() shows it. */
static void set_problem(const char *code, const char *problem, const char *fix) {
    snprintf(me.code, sizeof(me.code), "%s", code);
    snprintf(me.problem, sizeof(me.problem), "%s", problem);
    snprintf(me.fix, sizeof(me.fix), "%s", fix);
}

/* ---------- plaintext: the socket, without ever waiting for long ---------- */

static int plain_send(ludport_client *c, const unsigned char *p, size_t n) {
    unsigned long start = now_ms();
    while (n > 0) {
        ssize_t w = send(c->fd, (const char *)p, n, LUDPORT_SEND_FLAGS);
        if (w > 0) {
            p += (size_t)w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
        /* The server isn't taking anything. Wait in short steps, so stop() still works. */
        if (!going() || now_ms() - start > LUDPORT_SEND_LIMIT_MS || ludport_socket_wait(c->fd, 1, 20) < 0) return -1;
    }
    return 0;
}

static int plain_recv(ludport_client *c, unsigned char *p, size_t n, int timeout_ms) {
    int ready = ludport_socket_wait(c->fd, 0, timeout_ms);
    ssize_t r;
    if (ready <= 0) return ready;
    r = recv(c->fd, (char *)p, n, 0);
    if (r > 0) return (int)r;
    return r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
}

static int plain_capture(ludport_client *c, const ludport_message *m) {
    (void)c;
    (void)m;
    return 0;
}

static void plain_close(ludport_client *c) { (void)c; } /* ludport_close closes the socket */

static struct ludport_transport plain = {plain_send, plain_recv, plain_capture, plain_close,
                                         NULL, 0, LUDPORT_MAX_FRAME};

/* ---------- sending what the game queued ---------- */

/* Adds what the connection sent and received since the last call to the totals. */
static void count_traffic(void) {
    const ludport_traffic *now = &s.client.traffic;
    STORE(&s.sent_messages, s.sent_messages + (unsigned)(now->sent_messages - me.counted.sent_messages));
    STORE(&s.sent_bytes, s.sent_bytes + (unsigned)(now->sent_bytes - me.counted.sent_bytes));
    STORE(&s.received_messages, s.received_messages + (unsigned)(now->received_messages - me.counted.received_messages));
    STORE(&s.received_bytes, s.received_bytes + (unsigned)(now->received_bytes - me.counted.received_bytes));
    me.counted = *now;
}

static void drop_queued(const entry *e) {
    STORE(&s.done_messages, s.done_messages + 1);
    STORE(&s.done_bytes, s.done_bytes + queued_size(e->type_len, e->len));
    ring_drop(&s.out, e);
}

/* The game's own ping (ludport_session_ping). */
static int send_ping(const entry *e) {
    unsigned char buf[32];
    unsigned number;
    ludport_values v;
    memcpy(&number, entry_data(e), sizeof(number));
    me.asked = number;
    me.asked_at = now_ms();
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_text(&v, "t", "ping");
    ludport_put_int(&v, "n", (long)number);
    return ludport_send_whole(&s.client, &v);
}

static int send_entry(entry *e) {
    const char *type = entry_type(e);
    const unsigned char *value = e->len ? entry_data(e) : NULL;
    if (e->kind == ENTRY_PING) return send_ping(e);
    if (e->kind == ENTRY_MAP) return ludport_send_frame(&s.client, value, e->len);
    if (e->kind == ENTRY_TO) return ludport_send_packed(&s.client, LUDPORT_FRAME_TO, type, type + strlen(type) + 1, value, e->len);
    return ludport_send_packed(&s.client,
                               e->kind == ENTRY_ME       ? LUDPORT_FRAME_ME
                               : e->kind == ENTRY_SHARED || e->kind == ENTRY_SHARED_NOW ? LUDPORT_FRAME_SHARED
                                                                                        : LUDPORT_FRAME_EVENT,
                               NULL, type, value, e->len);
}

static void send_queued(void) {
    unsigned end = LOAD(&s.out.tail);
    entry *e;
    if (!me.welcomed) return; /* in line: what is left from before the dropout waits for the next join */
    while (!me.broken && (e = ring_peek(&s.out, end)) != NULL) {
        /* Tags are 16 bits of the join number: "at least first_join" across the wrap. */
        if ((unsigned short)(e->tag - (unsigned)me.first_join) < 0x8000 &&
            ((e->kind != ENTRY_SHARED_NOW && e->kind != ENTRY_MAP) || e->tag == (unsigned short)me.joins)) {
            if (send_entry(e) != 0) {
                me.broken = 1; /* kept in the queue: whether it still counts depends on the next join */
                return;
            }
            count_traffic();
        } else {
            __atomic_add_fetch(&s.unsent, 1, __ATOMIC_SEQ_CST);
        }
        drop_queued(e);
    }
}

static void ping_when_quiet(void) {
    unsigned long now = now_ms();
    if (me.broken || now - me.last_heard < LUDPORT_SESSION_PING_AFTER_MS || now - me.last_ping < PING_AGAIN_MS) return;
    me.last_ping = now;
    if (ludport_ping(&s.client) != 0) me.broken = 1;
    count_traffic();
}

/* ---------- messages from the server ---------- */

/* Hands one message to the game. When the game isn't taking any (a loading screen without update()), waits here and
 * reads nothing more from the network, but keeps sending. Nothing is thrown away unless the game stops. */
static void deliver(const unsigned char *frame, size_t size) {
    int lend = !ring_can_hold(&s.in, 0, size), waited = 0;
    if (lend) {
        s.loan_frame = frame;
        s.loan_size = size;
        STORE(&s.loan, LOAN_OFFERED);
    }
    while (!ring_put(&s.in, lend ? ENTRY_LOAN : ENTRY_MESSAGE, (unsigned)me.run, "", 0, lend ? NULL : frame,
                     lend ? 0 : size)) {
        if (!going()) {
            STORE(&s.loan, LOAN_NONE);
            return;
        }
        send_queued();
        ping_when_quiet();
        sleep_ms(4);
        waited = 1;
    }
    while (lend && LOAD(&s.loan) != LOAN_NONE) {
        /* stop() while it is still only offered: take it back. Once the game reads it, wait until it has finished. */
        if (!going() && compare_and_set(&s.loan, LOAN_OFFERED, LOAN_NONE)) return;
        if (LOAD(&s.loan) == LOAN_OFFERED) {
            send_queued();
            ping_when_quiet();
        }
        sleep_ms(2);
        waited = 1;
    }
    if (waited) me.last_heard = now_ms(); /* the silence was ours, not the server's */
}

static int is_one_of(const char *code, const char *const *list) {
    for (; *list; list++)
        if (strcmp(code, *list) == 0) return 1;
    return 0;
}

/* "waiting" (a new place in line) and "turn" (a place is held for us) reach the game as a state, not as a message. */
static void on_line(int turn, const ludport_message *m) {
    char problem[80];
    long seconds = 15;
    me.waiting = me.in_line = me.was_online = 1;
    snprintf(me.ticket, sizeof(me.ticket), "%s", ludport_line_ticket(&s.client));
    if (!turn) {
        STORE(&s.take, 0);
        snprintf(problem, sizeof(problem), "The game is full. You are number %d in line.", ludport_line_place(&s.client));
        set_problem("WAITING_IN_LINE", problem, me.o.confirm_turn ? "Stay here until it is your turn." : "You join by yourself when it is your turn.");
        set_phase(LUDPORT_SESSION_WAITING);
        return;
    }
    if (me.o.confirm_turn && LOAD(&s.take) != me.run) {
        ludport_as_int(ludport_get(m->data, "seconds"), &seconds);
        snprintf(problem, sizeof(problem), "Join within %d seconds.", (int)seconds);
        set_problem("YOUR_TURN", "It is your turn.", problem);
        set_phase(LUDPORT_SESSION_YOUR_TURN);
        return;
    }
    set_problem("YOUR_TURN", "It is your turn. Joining now.", "");
    set_phase(LUDPORT_SESSION_WAITING);
}

/* The answer to the game's ping, with this device's times. Answers to our own pings stay here. */
static void deliver_pong(const ludport_message *m) {
    unsigned char frame[80];
    ludport_values v;
    long number;
    if (!me.asked || ludport_as_int(ludport_get(m->data, "n"), &number) != 0 || (unsigned long)number != me.asked) return;
    frame[0] = LUDPORT_FRAME_WHOLE;
    ludport_values_start(&v, frame + 1, sizeof(frame) - 1);
    ludport_put_text(&v, "t", "pong");
    ludport_put_int(&v, "n", number);
    if (ludport_get(m->data, "time").p) ludport_put_value(&v, "time", ludport_get(m->data, "time"));
    ludport_put_int(&v, "sent", (long)(me.asked_at & 0x7fffffffUL));
    ludport_put_int(&v, "got", (long)(me.last_heard & 0x7fffffffUL));
    me.asked = 0;
    if (ludport_values_size(&v) > 0) deliver(frame, ludport_values_size(&v) + 1);
}

static void on_wire(const ludport_message *m, void *user) {
    (void)user;
    me.last_heard = now_ms();
    count_traffic();
    if (strcmp(m->type, "challenge") == 0) return;
    if (strcmp(m->type, "pong") == 0) {
        deliver_pong(m);
        return;
    }
    if (!me.welcomed && (strcmp(m->type, "waiting") == 0 || strcmp(m->type, "turn") == 0)) {
        on_line(m->type[0] == 't', m);
        return;
    }
    if (strcmp(m->type, "welcome") == 0) {
        char room[sizeof(me.room)];
        me.welcomed = 1;
        me.was_online = 1;
        me.asked = 0;
        me.waiting = me.in_line = 0;
        me.ticket[0] = '\0';
        if (ludport_as_text(ludport_get(m->data, "room"), room, sizeof(room)) == 0)
            snprintf(me.room, sizeof(me.room), "%s", room);
        if (++me.joins > 0x3fffffff) me.joins = 1;
        if (!me.rejoining) me.first_join = me.joins; /* a new player: what was queued before doesn't count */
        set_problem("", "", "");
        set_phase(LUDPORT_SESSION_ONLINE);
        /* Before the welcome reaches the game, so its callback can already send. */
        STORE(&s.joined_run, me.run);
        STORE(&s.joined, me.joins);
    } else if (strcmp(m->type, "error") == 0) {
        char code[40] = "", problem[200] = "", fix[320] = "";
        int fatal = 0;
        ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
        ludport_as_text(ludport_get(m->data, "message"), problem, sizeof(problem));
        ludport_as_text(ludport_get(m->data, "fix"), fix, sizeof(fix));
        ludport_as_bool(ludport_get(m->data, "fatal"), &fatal);
        if (!me.welcomed || fatal) {
            me.refused = 1;
            me.route_host[0] = '\0';
            if ((me.o.secure ? ludport_error_route_tls : ludport_error_route)(m, me.route_host, sizeof(me.route_host),
                                                                              &me.route_port, NULL, 0) != 0)
                me.route_host[0] = '\0';
            /* Being sent to another server, or losing the held seat, is no problem to show: the session just goes on. */
            if (!me.route_host[0] && strcmp(code, "REJOIN_FAILED") != 0) set_problem(code, problem[0] ? problem : code, fix);
        }
        if (!me.welcomed) return; /* problem() and fix() tell the game, once it is certain */
    } else if (strcmp(m->type, "rooms") == 0) {
        me.listed = 1;
    }
    deliver(m->frame, m->size);
}

/* What the server's refusal means for the next step. */
static ending refusal(void) {
    static const char *const full[] = {"ROOM_FULL", "GAME_AT_CAPACITY", "ACCOUNT_PLAYER_LIMIT", "QUOTA_EXCEEDED", NULL};
    static const char *const final[] = {
        "TRANSPORT_NOT_ALLOWED", "GAME_NOT_FOUND",     "UNSUPPORTED_VERSION", "KEY_HELLO_NOT_ALLOWED",
        "WORLD_LIMIT_REACHED",   "ACCOUNT_SUSPENDED",  "GAME_ARCHIVED",
        "PLAYER_AUTH_FAILED",    "TOO_MANY_NEW_PLAYERS", "PLAYER_IDLE",       "FRAME_TOO_LARGE",
        "REGION_NOT_ALLOWED",    "ROOM_ON_OTHER_SERVER", "FORMAT_MISMATCH", NULL};
    if (me.route_host[0]) return END_REDIRECT;
    if (strcmp(me.code, "TURN_MISSED") == 0) {
        me.ticket[0] = '\0';
        snprintf(me.problem, sizeof(me.problem), "%s", "You missed your turn.");
        snprintf(me.fix, sizeof(me.fix), "%s", "Join again to wait in line.");
        return me.o.confirm_turn ? END_FAILED : END_TRY_AGAIN; /* nobody may be holding the PSP any more */
    }
    if (is_one_of(me.code, full)) {
        /* The server's own words tell the game's creator about settings and plans; this is for the player. */
        int room = strcmp(me.code, "ROOM_FULL") == 0;
        snprintf(me.problem, sizeof(me.problem), "%s", room ? "This room is full." : "This game is full right now.");
        snprintf(me.fix, sizeof(me.fix), "%s", room ? "Try another room, or try again later." : "Try again in a few minutes.");
        return END_FULL;
    }
    return is_one_of(me.code, final) ? END_FAILED : END_TRY_AGAIN;
}

/* ---------- one try ---------- */

/* For good: a held seat is given up, so the others see "left" at once. */
static void leave_connection(void) {
    STORE(&s.joined, 0);
    if (!me.broken) ludport_leave(&s.client);
    else ludport_close(&s.client);
}

/* Lost: remembers the seat the server may be holding for us. */
static void lose_connection(void) {
    STORE(&s.joined, 0);
    me.in_line = 0;
    if (ludport_rejoin_token(&s.client)[0]) {
        snprintf(me.token, sizeof(me.token), "%s", me.refused ? "" : ludport_rejoin_token(&s.client));
        me.lost_at = now_ms();
        s.client.lost = 1; /* or ludport_close would say goodbye and give the seat up */
    }
    ludport_close(&s.client);
}

static ending stay(void);

static ending join_plain(const char *host, unsigned short port) {
    ludport_client *c = &s.client;
    unsigned long start;
    c->fd = ludport_tcp_open_within(host, port, LUDPORT_SESSION_CONNECT_MS, &s.go);
    if (c->fd < 0) {
        set_problem("SERVER_UNREACHABLE", "Could not reach the game server.", "Check the Wi-Fi connection, then try again.");
        return END_TRY_AGAIN;
    }
    plain.rbuf = c->buf;
    plain.rcap = sizeof(c->buf);
    c->transport = &plain;
    c->raw_numbers = 1;

    for (start = now_ms(); c->nonce[0] == '\0' && !me.refused;) {
        if (!going()) return END_STOPPED;
        if (ludport_poll(c, on_wire, NULL, 50) < 0) goto closed;
        if (now_ms() - start > LUDPORT_SESSION_ANSWER_MS) goto silent;
    }
    if (me.refused) return refusal();
    if (me.o.list_only) {
        if (ludport_ask_rooms(c, me.o.public_key) != 0) goto closed;
        for (start = now_ms(); !me.listed && !me.refused;) {
            if (!going()) return END_STOPPED;
            if (ludport_poll(c, on_wire, NULL, 50) < 0 && !me.listed && !me.refused) goto closed;
            if (now_ms() - start > LUDPORT_SESSION_ANSWER_MS) goto silent;
        }
        return me.refused ? refusal() : END_LISTED;
    }
    if (me.o.stay_here) ludport_stay_here(c);
    ludport_set_format(c, me.o.format);
    if (me.o.another_if_full && !me.was_online) ludport_another_if_full(c); /* later it is about going back */
    if (me.o.open_new && !me.was_online) ludport_open_new_room(c);
    if (me.o.wait_in_line) ludport_wait_in_line(c, me.ticket);
    ludport_hold_seat(c); /* no effect unless the game has plaintextFullPlayers */
    set_phase(LUDPORT_SESSION_JOINING_ROOM);
    if ((me.rejoining ? ludport_rejoin(c, me.token)
                      : ludport_register(c, me.o.public_key, me.o.name, me.room[0] ? me.room : NULL)) != 0)
        goto closed;
    for (start = now_ms(); !me.welcomed && !me.refused;) {
        if (!going()) return END_STOPPED;
        if (me.waiting) return stay();
        if (ludport_poll(c, on_wire, NULL, 50) < 0 && !me.welcomed && !me.refused) goto closed;
        if (now_ms() - start > LUDPORT_SESSION_ANSWER_MS) goto silent;
    }
    return me.refused ? refusal() : END_ONLINE;
closed:
    if (me.refused) return refusal();
    set_problem("CONNECTION_CLOSED", "The game server closed the connection.", "Try again in a moment.");
    return END_TRY_AGAIN;
silent:
    set_problem("SERVER_SILENT", "The game server is not answering.", "Check the Wi-Fi signal, then try again.");
    return END_TRY_AGAIN;
}

static ending join_secure(const char *host, unsigned short port) {
    ludport_secure_options o;
    int err;
    memset(&o, 0, sizeof(o));
    o.host = host;
    o.port = port;
    o.public_key = me.o.public_key;
    o.name = me.o.name;
    o.room = me.room[0] ? me.room : NULL;
    o.player_file = me.o.player_file[0] ? me.o.player_file : NULL;
    o.player = &me.player;
    o.ca_pem = me.o.ca_pem;
    o.timeout_ms = LUDPORT_SESSION_SECURE_MS;
    o.stay_here = me.o.stay_here;
    o.format = me.o.format;
    o.another_if_full = me.o.another_if_full && !me.was_online;
    o.open_new = me.o.open_new && !me.was_online;
    o.list_only = me.o.list_only;
    o.keep_going = &s.go;
    o.wait_in_line = me.o.wait_in_line;
    o.line_ticket = me.ticket;
    err = me.o.secure->prepare(); /* apart from the connect, so it doesn't use up its time limit */
    if (err == LUDPORT_SECURE_OK && going()) err = me.o.secure->connect(&s.client, &o, on_wire, NULL);
    if (!going()) return END_STOPPED;
    if (err == LUDPORT_SECURE_WAITING) {
        ending end = me.refused ? refusal() : stay();
        if (end != END_ONLINE || me.o.secure->player_saved(&s.client)) return end;
        err = LUDPORT_SECURE_PLAYER_FILE; /* as without a line */
    }
    if (err == LUDPORT_SECURE_OK) return me.refused ? refusal() : me.o.list_only ? END_LISTED : END_ONLINE;
    if (err == LUDPORT_SECURE_SERVER_ERROR && me.refused) return refusal();
    set_problem(me.o.secure->error_code(err), me.o.secure->error_message(err), me.o.secure->error_fix(err));
    return err == LUDPORT_SECURE_UNREACHABLE || err == LUDPORT_SECURE_HANDSHAKE_FAILED || err == LUDPORT_SECURE_TIMEOUT ||
                   err == LUDPORT_SECURE_CLOSED
               ? END_TRY_AGAIN
               : END_FAILED;
}

static ending join(const char *host, unsigned short port) {
    memset(&s.client, 0, sizeof(s.client));
    memset(&me.counted, 0, sizeof(me.counted));
    s.client.fd = -1;
    me.welcomed = me.refused = me.broken = me.listed = me.waiting = 0;
    me.route_host[0] = '\0';
    set_phase(LUDPORT_SESSION_CONNECTING);
    return me.o.secure ? join_secure(host, port) : join_plain(host, port);
}

#ifdef HAS_WIFI
static int wifi_problem(int err) {
    if (err == LUDPORT_PSP_WLAN_OFF) set_problem("WIFI_OFF", "Wi-Fi is off.", "Turn on the WLAN switch on the side of the PSP.");
    else set_problem(err == LUDPORT_PSP_NET_FAILED ? "WIFI_FAILED" : "WIFI_NOT_CONNECTED", ludport_psp_error_message(err),
                     err == LUDPORT_PSP_NO_CONNECTION
                         ? "Move closer to the router, or check Settings > Network Settings > Infrastructure Mode."
                         : ludport_psp_error_fix(err));
    return err;
}

static void leave_wifi(void) {
    ludport_psp_wifi_disconnect();
    me.wifi_leaving = 1; /* takes a moment; whoever joins next waits for it, so stop() and shutdown() don't */
}

/* Leaving the old connection first, or the PSP may go on believing in it. */
static ending wifi_gone(void) {
    if (ludport_psp_wifi_switch_on()) set_problem("WIFI_LOST", "The Wi-Fi connection was lost.", "Move closer to the router, then try again.");
    else wifi_problem(LUDPORT_PSP_WLAN_OFF);
    leave_wifi();
    return END_WIFI;
}

/* The switch says it sooner than the connection does, which can look fine for some seconds more. */
static int have_wifi(void) { return ludport_psp_wifi_switch_on() && ludport_psp_wifi_connected(); }

static int connect_wifi(void) {
    int err = LUDPORT_PSP_NO_CONNECTION, used = 0;
    /* The one that worked before first: trying them all takes long. Someone who was just playing with it gets it twice
     * before the others have a turn. */
    if (me.wifi_used) err = ludport_psp_wifi_connect(me.wifi_used, WIFI_JOIN_MS, &s.go);
    if (me.wifi_used && me.was_online && me.wifi_tries % 3 != 2) return err;
    if (err == LUDPORT_PSP_NO_CONNECTION && going()) {
        err = ludport_psp_wifi_connect_any(WIFI_JOIN_MS, &s.go, &used);
        if (err == LUDPORT_PSP_OK && used) me.wifi_used = used;
    }
    return err;
}

static ending join_wifi(void) {
    int err, after_leaving = me.wifi_leaving;
    unsigned long start = now_ms(), took;
    if (!after_leaving && have_wifi()) return END_ONLINE;
    set_phase(LUDPORT_SESSION_JOINING_WIFI);
    if (after_leaving) {
        ludport_psp_wifi_wait_disconnected(WIFI_LEAVE_MS, &s.go);
        if (!going()) return END_STOPPED;
        me.wifi_leaving = 0;
    }
    err = connect_wifi();
    /* Joining right after leaving can fail for that reason alone. */
    if (after_leaving && err == LUDPORT_PSP_NO_CONNECTION && going()) err = connect_wifi();
    if (!going()) {
        if (err != LUDPORT_PSP_OK) leave_wifi(); /* or the next attempt can't start */
        return END_STOPPED;
    }
    if (err == LUDPORT_PSP_OK) {
        me.wifi_tries = 0;
        me.wifi_ms = 0;
        return END_ONLINE;
    }
    took = now_ms() - start;
    me.wifi_ms += took < 3 * WIFI_JOIN_MS ? took : WIFI_JOIN_MS; /* longer: it slept meanwhile */
    wifi_problem(err);
    /* Before the player was online, going on for long would only hide the message that helps. The first join after
     * the radio was off fails now and then, so there is one more. */
    if (!me.was_online && (err != LUDPORT_PSP_NO_CONNECTION || me.wifi_tries >= 1)) return END_FAILED;
    me.wifi_tries++;
    return END_WIFI;
}

static int wifi_given_up(void) { return me.wifi_ms >= (unsigned long)me.o.max_tries * LUDPORT_SESSION_WIFI_TRY_MS; }
#endif

/* One try: Wi-Fi, the server, and at most one redirect. pick counts the tries since the player was last online (or
 * since start): first the server that room was on, then the game's list, over and over. While a seat is held for us, it is
 * only on that first server. */
static ending attempt(int pick) {
    char host[72];
    unsigned short port;
    ending end;
    int redirects;
    me.waited_ms = 0;
    STORE(&s.take, 0);
#ifdef HAS_WIFI
    end = join_wifi();
    if (end != END_ONLINE) return end;
#endif
    if (me.token[0] && now_ms() - me.lost_at > LUDPORT_HOLD_GIVE_UP_MS) me.token[0] = '\0'; /* given away by now */
    me.rejoining = me.token[0] != '\0';
    if (me.home[0] && (me.rejoining || pick-- == 0)) {
        snprintf(host, sizeof(host), "%s", me.home);
        port = me.home_port;
    } else {
        pick %= me.o.servers;
        snprintf(host, sizeof(host), "%s", me.o.host[pick]);
        port = me.o.port[pick];
    }
    end = join(host, port);
    if (me.rejoining && end != END_ONLINE && me.refused) {
        /* The seat is gone. Join the same room as a new player, right away. */
        ludport_close(&s.client);
        me.token[0] = '\0';
        me.rejoining = 0;
        end = join(host, port);
    }
    /* Once for the way in, and once more after the line: the free place can be on any server. */
    for (redirects = 0; end == END_REDIRECT && (redirects == 0 || (me.waiting && redirects < 3)); redirects++) {
        ludport_close(&s.client);
        snprintf(host, sizeof(host), "%s", me.route_host);
        port = me.route_port;
        end = join(host, port);
    }
    if (end == END_REDIRECT) { /* sent on again: the servers don't agree yet */
        set_problem("ROOM_ON_OTHER_SERVER", "This room is just moving to another game server.", "Try again in a moment.");
        end = END_TRY_AGAIN;
    }
    if (end == END_ONLINE) {
        me.token[0] = '\0'; /* used; the connection has the next one */
        snprintf(me.home, sizeof(me.home), "%s", host);
        me.home_port = port;
    }
    return end;
}

/* ---------- jobs ---------- */

static void run_job(void) {
    if (LOAD(&s.job) != JOB_WAITING) return;
    STORE(&s.job, JOB_RUNNING);
    s.job_run(s.job_user);
    STORE(&s.job, JOB_FINISHED);
}

/* ---------- online ---------- */

/* The device slept (or was paused), so the silence says nothing yet. Ask the server now, and wait less than usual. */
static void woke_up(void) {
    unsigned long now = now_ms();
    me.last_heard = now - (LUDPORT_SESSION_LOST_AFTER_MS - AFTER_SLEEP_MS);
    me.last_ping = now - PING_AGAIN_MS;
}

static int poll_room(int timeout_ms) {
    int r = ludport_poll(&s.client, on_wire, NULL, timeout_ms);
    if (r < 0) return -1;
    if (r == 0 && now_ms() - me.last_poll > CHECK_MS + AFTER_SLEEP_MS) woke_up();
    if (r > 0) me.last_heard = now_ms();
    /* Judged right after looking, so a send that was held up doesn't count as the server's silence. */
    else if (now_ms() - me.last_heard >= LUDPORT_SESSION_LOST_AFTER_MS) return -1;
    send_queued();
    ping_when_quiet();
    me.last_poll = now_ms();
    return me.broken || me.refused ? -1 : 0;
}

void ludport_session_lose(void *unused) {
    (void)unused;
    if (LOAD(&s.joined) != 0) me.broken = 1;
}

/* Called by a job while it waits. Problems are noticed after the job. */
void ludport_session_breathe(void *unused) {
    (void)unused;
    if (LOAD(&s.joined) != 0 && LOAD(&s.job) == JOB_RUNNING && going() && !me.broken && !me.refused && poll_room(0) != 0)
        me.broken = 1;
}

/* When it is our turn: takes the place, at once or when the player says so. Returns 0 when the answer is overdue. */
static int take_turn(unsigned long *taken) {
    if (ludport_is_my_turn(&s.client) && (!me.o.confirm_turn || LOAD(&s.take) == me.run)) {
        if (ludport_take_seat(&s.client) != 0) me.broken = 1;
        *taken = now_ms();
        if (me.phase == LUDPORT_SESSION_YOUR_TURN) {
            set_problem("YOUR_TURN", "It is your turn. Joining now.", "");
            set_phase(LUDPORT_SESSION_WAITING);
        }
    }
    return !*taken || ludport_line_place(&s.client) || now_ms() - *taken <= LUDPORT_SESSION_ANSWER_MS;
}

/* Stays in the room until something ends it. In line: until the welcome, or until something ends the waiting. */
static ending stay_until(int in_room) {
    unsigned long checked = now_ms(), now, taken = 0;
    long clock = (long)time(NULL);
#ifdef HAS_WIFI
    unsigned long wifi_checked = checked;
#endif
    me.last_heard = me.last_ping = me.last_poll = checked;
    for (;;) {
        if (!going()) {
            send_queued(); /* what the game queued before stop() still goes out if it can right away */
            return END_STOPPED;
        }
        if (LOAD(&s.job) == JOB_WAITING) {
            run_job();
            now = now_ms();
            if (!me.broken) me.last_heard = me.last_poll = now; /* nobody was listening */
            checked = now;
            clock = (long)time(NULL);
        }
        if (!in_room) {
            if (me.welcomed) return END_ONLINE;
            if (!take_turn(&taken)) {
                set_problem("SERVER_SILENT", "The game server is not answering.", "Check the Wi-Fi signal, then try again.");
                return END_TRY_AGAIN;
            }
        }
        if (poll_room(POLL_MS) != 0) {
            if (me.refused && me.route_host[0] && in_room)
                set_problem("ROOM_ON_OTHER_SERVER", "This room moved to another game server.", "");
            if (me.refused) return refusal();
#ifdef HAS_WIFI
            if (!have_wifi()) return wifi_gone();
#endif
            set_problem("CONNECTION_LOST", "The connection was lost.", "Check the Wi-Fi signal, then try again.");
            return END_TRY_AGAIN;
        }
        now = now_ms();
#ifdef HAS_WIFI
        if (now - wifi_checked >= WIFI_CHECK_MS) {
            if (!have_wifi()) return wifi_gone();
            wifi_checked = now;
        }
#endif
        if (now - checked >= CHECK_MS) {
            long passed = (long)time(NULL) - clock;
            /* Also when the PSP's timer stood still while it slept: the clock moved on without it. */
            if (passed > (long)((now - checked) / 1000) + AFTER_SLEEP_MS / 1000) woke_up();
            checked = now;
            clock += passed;
        }
    }
}

static ending stay_online(void) { return stay_until(1); }

static ending stay(void) {
    unsigned long start = now_ms();
    ending end = stay_until(0);
    me.waited_ms += now_ms() - start;
    return end;
}

/* ---------- waiting before another try ---------- */

static unsigned next_random(void) {
    me.random = me.random * 1103515245u + 12345u;
    return me.random >> 16;
}

/* So players of a restarted server don't all return at once. */
static unsigned long about(unsigned long ms) { return ms * 3 / 4 + next_random() % (ms / 2 + 1); }

static void wait_before(int number) {
    unsigned long step = LUDPORT_SESSION_RETRY_MS, start = now_ms(), wait;
    int i;
    for (i = 1; i < number && step < LUDPORT_SESSION_RETRY_MAX_MS; i++) step *= 2;
    if (step > LUDPORT_SESSION_RETRY_MAX_MS) step = LUDPORT_SESSION_RETRY_MAX_MS;
    wait = about(step);
    while (going() && now_ms() - start < wait) {
        if (LOAD(&s.job) == JOB_WAITING) run_job();
        sleep_ms(20);
#ifdef HAS_WIFI
        if (!have_wifi()) return; /* that comes first, and has its own waits */
#endif
    }
}

#ifdef HAS_WIFI
/* Lost Wi-Fi: tries at once, then after a short wait, and as soon as the player turns the switch on. */
static void wait_for_wifi(void) {
    unsigned long start = now_ms(), wait = me.wifi_tries ? about(LUDPORT_SESSION_WIFI_AGAIN_MS) : 0;
    int on, was_on = 1;
    while (going() && !wifi_given_up()) {
        on = ludport_psp_wifi_switch_on();
        if (on && (!was_on || now_ms() - start >= wait)) return;
        if (!on && strcmp(me.code, "WIFI_OFF") != 0) {
            wifi_problem(LUDPORT_PSP_WLAN_OFF);
            snprintf(me.fix, sizeof(me.fix), "%s", SWITCH_FIX);
            publish();
        }
        was_on = on;
        if (LOAD(&s.job) == JOB_WAITING) run_job();
        sleep_ms(20);
        me.wifi_ms += 20;
    }
}
#endif

/* ---------- one run, from start() to the end ---------- */

/* Returns 1 when it ended by itself (full or failed), 0 when the game stopped it. */
static int run_session(void) {
    int tries = 0;      /* since start, or since the player was last online for a while */
    int since_room = 0; /* since the player was last online, however short */
    ending end;
#ifdef HAS_WIFI
    int wifi_reset = 0;
#endif
    s.client.fd = -1; /* no connection yet: 0 would be somebody else's file, and closing it breaks every later close */
    s.client.rejoin[0] = '\0'; /* the seat of an earlier run is not ours to ask for: the player may have picked another room */
    me.was_online = me.wifi_tries = 0;
    me.wifi_ms = 0;
    me.home[0] = me.token[0] = me.ticket[0] = '\0';
    me.in_line = 0;
    snprintf(me.room, sizeof(me.room), "%s", me.o.room);
    set_problem("", "", "");
    for (;;) {
        int limit;
        if (LOAD(&s.job) == JOB_WAITING) run_job();
        tries++;
        end = attempt(since_room++);
        if (end == END_WIFI) since_room--; /* no server had its turn */
        if (me.waited_ms >= LUDPORT_SESSION_STABLE_MS) tries = since_room = 0; /* an hour in line has its dropouts, too */
        if (end == END_ONLINE) {
            unsigned long since = now_ms();
            end = stay_online();
            if (now_ms() - since >= LUDPORT_SESSION_STABLE_MS) tries = 0;
            since_room = 0;
            if (end == END_REDIRECT) {
                snprintf(me.home, sizeof(me.home), "%s", me.route_host);
                me.home_port = me.route_port;
            }
#ifdef HAS_WIFI
            wifi_reset = 0;
#endif
        }
        if (!going() || end == END_STOPPED) {
            leave_connection();
            return 0;
        }
        if (end == END_LISTED) {
            leave_connection();
            set_phase(LUDPORT_SESSION_OFF);
            return 1;
        }
        lose_connection();
#ifdef HAS_WIFI
        /* Counted apart from the tries at a server, so walking in and out of range never makes the waits grow. */
        if (end == END_WIFI) {
            if (tries > 0) tries--;
            if (wifi_given_up()) {
                set_phase(LUDPORT_SESSION_FAILED);
                return 1;
            }
            snprintf(me.fix, sizeof(me.fix), "%s", strcmp(me.code, "WIFI_OFF") == 0 ? SWITCH_FIX : "Trying again by itself. Move closer to the router if it takes long.");
            set_phase(me.phase >= LUDPORT_SESSION_ONLINE ? LUDPORT_SESSION_JOINING_WIFI : me.phase);
            wait_for_wifi();
            if (!going()) return 0;
            continue;
        }
#endif
        limit = me.was_online ? me.o.max_tries : FIRST_ROUNDS * me.o.servers;
        /* A lost player's old seat can stay taken for a minute, so a full room is worth another try after a loss. */
        if (end == END_FAILED || (end == END_FULL && !me.was_online) || tries >= limit) {
            set_phase(end == END_FULL ? LUDPORT_SESSION_FULL : LUDPORT_SESSION_FAILED);
            return 1;
        }
        snprintf(me.fix, sizeof(me.fix), "Trying again by itself (%d of %d).", tries + 1, limit);
        set_phase(me.phase >= LUDPORT_SESSION_ONLINE ? LUDPORT_SESSION_CONNECTING : me.phase);
#ifdef HAS_WIFI
        /* Two failures while the PSP says it has Wi-Fi: join it anew once, in case only the PSP believes that. */
        if (since_room >= 2 && !wifi_reset && ludport_psp_wifi_connected()) {
            wifi_reset = 1;
            leave_wifi();
        }
#endif
        /* On the way in, every server gets its chance before the first wait. */
        if (me.was_online) wait_before(tries + 1);
        else if (tries % me.o.servers == 0) wait_before(tries / me.o.servers);
        if (!going()) return 0;
    }
}

static void session_main(void) {
    int finished = 0; /* the run that ended by itself */
    unsigned end;
    entry *e; /* what an earlier run left in the queue */
    me.random ^= (unsigned)now_ms() * 2654435761u + (unsigned)time(NULL);
    while (!compare_and_set(&s.quit, QUIT_ASKED, QUIT_SURE)) {
        int want = LOAD(&s.want);
        if (LOAD(&s.job) == JOB_WAITING) {
            run_job();
            continue;
        }
        if (!(want & 1) || want == finished) {
            wait_for_wake();
            continue;
        }
        mail_receive(&s.options_mail);
        if (strcmp(me.o.public_key, s.options[s.options_mail.reader].public_key) != 0) memset(&me.player, 0, sizeof(me.player)); /* another game */
        me.o = s.options[s.options_mail.reader];
        me.run = want;
        for (e = ring_peek(&s.out, end = LOAD(&s.out.tail)); e; e = ring_peek(&s.out, end)) drop_queued(e);
        STORE(&s.go, 1);
        if (LOAD(&s.want) != want) continue; /* stopped meanwhile, perhaps before go was set */
        if (run_session()) finished = want;
    }
    STORE(&s.thread, THREAD_ENDED);
}

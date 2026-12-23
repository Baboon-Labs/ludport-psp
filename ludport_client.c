/* Apple's headers hide MSG_NOSIGNAL and SO_NOSIGPIPE when only _POSIX_C_SOURCE is set (ludport_transport.h). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "ludport_client.h"
#include "ludport_transport.h"

#include <errno.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef __PSP__
#include <pspnet_resolver.h>
#include <pspthreadman.h>
#endif

/* Milliseconds from a monotonic clock; only differences are used. */
static unsigned long now_ms(void) {
#ifdef __PSP__
    return (unsigned long)(sceKernelGetSystemTimeWide() / 1000);
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000L);
    return (unsigned long)time(NULL) * 1000UL;
#else
    return (unsigned long)time(NULL) * 1000UL;
#endif
}

static int write_all(int fd, const unsigned char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, (const char *)p, n, LUDPORT_SEND_FLAGS);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

/* Parses a dotted IPv4 literal such as "192.168.1.20". Returns 0 on success. */
static int parse_ipv4(const char *s, unsigned long *out) {
    unsigned long ip = 0;
    int part;
    for (part = 0; part < 4; part++) {
        unsigned long v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 3) {
            v = v * 10 + (unsigned long)(*s++ - '0');
            digits++;
        }
        if (digits == 0 || v > 255) return -1;
        ip = (ip << 8) | v;
        if (part < 3 && *s++ != '.') return -1;
    }
    if (*s != '\0') return -1;
    *out = ip;
    return 0;
}

/* IPv4 only: the PSP has no getaddrinfo, and its Wi-Fi stack is IPv4-only anyway. */
static int resolve_ipv4(const char *host, struct in_addr *addr) {
    unsigned long ip;
    if (parse_ipv4(host, &ip) == 0) {
        addr->s_addr = htonl(ip);
        return 0;
    }
#ifdef __PSP__
    {
        /* pspsdk's gethostbyname uses the PSP resolver; networking must be up first. */
        struct hostent *h = gethostbyname(host);
        if (!h || !h->h_addr_list || !h->h_addr_list[0]) return -1;
        memcpy(addr, h->h_addr_list[0], sizeof(*addr));
        return 0;
    }
#else
    {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return -1;
        *addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
        return 0;
    }
#endif
}

int ludport_tcp_open(const char *host, unsigned short port) {
    struct sockaddr_in sa;
    int fd, one = 1;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (resolve_ipv4(host, &sa.sin_addr) != 0) return -1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof(one)); /* macOS */
#endif
    return fd;
}

int ludport_socket_wait(int fd, int for_writing, int timeout_ms) {
    fd_set set;
    struct timeval tv;
    int r;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    r = select(fd + 1, for_writing ? NULL : &set, for_writing ? &set : NULL, NULL, &tv);
    if (r < 0) return errno == EINTR ? 0 : -1;
    return r > 0;
}

/* resolve_ipv4 in short steps, so it can be given up. */
static int resolve_ipv4_within(const char *host, struct in_addr *addr, unsigned long deadline, volatile int *keep_going) {
#ifdef __PSP__
    unsigned char work[1024]; /* the resolver's own buffer */
    unsigned long ip;
    int rid, tries, r = -1;
    if (parse_ipv4(host, &ip) == 0) {
        addr->s_addr = htonl(ip);
        return 0;
    }
    if (sceNetResolverCreate(&rid, work, sizeof(work)) < 0) return -1;
    for (tries = 0; tries < 4; tries++) {
        r = sceNetResolverStartNtoA(rid, host, addr, 2, 1); /* 2 seconds, one retry (none means no try at all in PPSSPP) */
        if (r >= 0 || !LUDPORT_KEEP_GOING(keep_going) || (long)(deadline - now_ms()) <= 0) break;
        sceKernelDelayThread(100 * 1000);
    }
    sceNetResolverDelete(rid);
    return r < 0 ? -1 : 0;
#else
    (void)deadline;
    (void)keep_going;
    return resolve_ipv4(host, addr);
#endif
}

int ludport_tcp_open_within(const char *host, unsigned short port, int timeout_ms, volatile int *keep_going) {
    struct sockaddr_in sa;
    unsigned long deadline = now_ms() + (unsigned long)timeout_ms;
    int fd, one = 1, flags, err;
    socklen_t len;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (resolve_ipv4_within(host, &sa.sin_addr, deadline, keep_going) != 0) return -1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    flags = fcntl(fd, F_GETFL, 0);
    if (fcntl(fd, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK) < 0) goto fail;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof(one)); /* macOS */
#endif
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) return fd;
    if (errno != EINPROGRESS && errno != EINTR && errno != EAGAIN && errno != EALREADY) goto fail;
    while (LUDPORT_KEEP_GOING(keep_going) && (long)(deadline - now_ms()) > 0) {
        int r = ludport_socket_wait(fd, 1, 50);
        if (r < 0) goto fail;
        if (r == 0) continue;
        err = 0;
        len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &len) != 0 || err != 0) goto fail;
        return fd;
    }
fail:
    close(fd);
    return -1;
}

unsigned ludport_next_connection(void) {
    static unsigned number; /* the session's thread opens connections, too */
    return __atomic_add_fetch(&number, 1, __ATOMIC_SEQ_CST);
}

int ludport_connect(ludport_client *c, const char *host, unsigned short port) {
    memset(c, 0, sizeof(*c));
    c->opened = ludport_next_connection();
    if (host && strlen(host) < sizeof(c->server)) {
        strcpy(c->server, host);
        c->server_port = port;
    }
    c->fd = ludport_tcp_open(host, port);
    return c->fd >= 0 ? 0 : -1;
}

static void mark_lost(ludport_client *c) {
    if (!c->lost_ms) c->lost_ms = now_ms();
    c->lost = 1;
}

static size_t max_frame(const ludport_client *c) { return c->transport ? c->transport->max_frame : LUDPORT_MAX_FRAME; }

static int send_bytes(ludport_client *c, const unsigned char *p, size_t n) {
    int r = c->transport ? c->transport->send(c, p, n) : write_all(c->fd, p, n);
    if (r != 0) mark_lost(c);
    return r;
}

/* Sends one message with its length in front. The two go out together when they are small: sent apart, each would
 * travel in a network packet (or TLS record) of its own. */
static int send_frame(ludport_client *c, const unsigned char *p, size_t n) {
    unsigned char header[512];
    if (n > max_frame(c)) return -1;
    header[0] = (unsigned char)(n >> 24);
    header[1] = (unsigned char)(n >> 16);
    header[2] = (unsigned char)(n >> 8);
    header[3] = (unsigned char)n;
    if (c->fd < 0) return -1;
    if (n <= sizeof(header) - 4) {
        memcpy(header + 4, p, n);
        if (send_bytes(c, header, 4 + n) != 0) return -1;
    } else {
        if (send_bytes(c, header, 4) != 0) return -1;
        if (send_bytes(c, p, n) != 0) return -1;
    }
    c->last_send_ms = now_ms();
    c->traffic.sent_messages++;
    c->traffic.sent_bytes += (unsigned long)n;
    return 0;
}

int ludport_send_frame(ludport_client *c, const unsigned char *frame, size_t n) { return send_frame(c, frame, n); }

/* ---------- messages ---------- */

/* First byte of each frame; see "Messages" in Ludport's protocol documentation. */
#define FRAME_NUMBERS 0x01
#define FRAME_STATE 0x02
#define FRAME_SHARED 0x03
#define FRAME_EVENT 0x04
#define FRAME_STATES 0x05
#define FRAME_WHOLE LUDPORT_FRAME_WHOLE
#define FRAME_WELCOME 0x07
#define FRAME_REQUEST 0x10

int ludport_send_whole(ludport_client *c, const ludport_values *v) {
    unsigned char frame[640];
    size_t n = ludport_values_size(v);
    if (n == 0 || n > sizeof(frame) - 1) return -1;
    frame[0] = FRAME_REQUEST;
    memcpy(frame + 1, v->buf, n);
    return send_frame(c, frame, n + 1);
}

int ludport_ping(ludport_client *c) {
    static const unsigned char ping[] = {FRAME_REQUEST, 0xE2, 0x81, 't', 0x84, 'p', 'i', 'n', 'g', 0x81, 'n', 0x00};
    return send_frame(c, ping, sizeof(ping));
}

int ludport_ask_rooms(ludport_client *c, const char *public_key) {
    unsigned char buf[160];
    ludport_values v;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_text(&v, "t", "rooms");
    ludport_put_text(&v, "publicKey", public_key);
    return ludport_send_whole(c, &v);
}

static const char hex[] = "0123456789abcdef";

static void id_text(char *out, const unsigned char *id) {
    int i;
    *out++ = 'p';
    *out++ = '_';
    for (i = 0; i < 12; i++) {
        *out++ = hex[id[i] >> 4];
        *out++ = hex[id[i] & 15];
    }
    *out = '\0';
}

static int is_known(const ludport_players *players, unsigned int number) {
    static const unsigned char nobody[12];
    return number >= 1 && number <= LUDPORT_MAX_PLAYERS && memcmp(players->ids[number], nobody, sizeof(nobody)) != 0;
}

/* The number of a player's id, or 0. */
static int number_of(const ludport_players *players, const char *id, size_t length) {
    unsigned char bytes[12];
    int i;
    if (length != 26 || id[0] != 'p' || id[1] != '_') return 0;
    for (i = 0; i < 12; i++) {
        const char *high = memchr(hex, id[2 + 2 * i], 16), *low = memchr(hex, id[3 + 2 * i], 16);
        if (!high || !low) return 0;
        bytes[i] = (unsigned char)((high - hex) << 4 | (low - hex));
    }
    for (i = 1; i <= LUDPORT_MAX_PLAYERS; i++)
        if (memcmp(players->ids[i], bytes, sizeof(bytes)) == 0) return i;
    return 0;
}

int ludport_player_number(const ludport_message *m, ludport_value id) {
    char text[32];
    return ludport_as_text(id, text, sizeof(text)) == 0 ? number_of(m->players, text, strlen(text)) : 0;
}

/* One name in front of a message's values, such as an event's. Returns the byte after it, or NULL. */
static const unsigned char *read_name(const unsigned char *p, const unsigned char *end, char *out, size_t size) {
    ludport_value v;
    v.p = p;
    v.end = end;
    return ludport_as_text(v, out, size) == 0 ? ludport_value_check(p, end, 0) : NULL;
}

static int is_object(const unsigned char *p, const unsigned char *end) {
    return p < end && (*p == 0xD3 || (*p & 0xF0) == 0xE0);
}

/* Checks an object at p. Returns the byte after it, or NULL. */
static const unsigned char *check_object(const unsigned char *p, const unsigned char *end) {
    return is_object(p, end) ? ludport_value_check(p, end, 0) : NULL;
}

int ludport_message_read(ludport_message *m, ludport_players *players, const unsigned char *frame, size_t n) {
    const unsigned char *p = frame + 1, *end = frame + n;
    memset(m, 0, sizeof(*m));
    m->players = players;
    m->frame = frame;
    m->size = n;
    m->end = end;
    if (n < 2) return 0;
    m->form = frame[0];
    if (m->form == FRAME_NUMBERS) {
        for (; end - p >= 13; p += 13)
            if (*p >= 1 && *p <= LUDPORT_MAX_PLAYERS) memcpy(players->ids[*p], p + 1, 12);
        strcpy(m->type, "numbers");
        return p == end;
    }
    if (m->form == LUDPORT_FRAME_AREA) { /* ludport_map.h reads it */
        strcpy(m->type, "area");
        return n >= 7;
    }
    if (m->form == FRAME_WHOLE || m->form == FRAME_WELCOME) {
        m->data.p = p;
        m->data.end = end;
        p = check_object(p, end);
        if (!p) return 0;
        if (m->form == FRAME_WELCOME) {
            strcpy(m->type, "welcome");
            m->states = p;
            while (p < end) {
                if (!is_known(players, *p)) return 0;
                p = ludport_value_check(p + 1, end, 0);
                if (p) p = check_object(p, end);
                if (!p) return 0;
            }
        } else if (ludport_as_text(ludport_get(m->data, "t"), m->type, sizeof(m->type)) != 0) {
            return 0;
        }
        m->shared = ludport_get(m->data, "shared");
        if (strcmp(m->type, "msg") == 0) {
            ludport_as_text(ludport_get(m->data, "from"), m->from, sizeof(m->from));
            ludport_as_text(ludport_get(m->data, "type"), m->name, sizeof(m->name));
            m->from_number = number_of(players, m->from, strlen(m->from));
            m->data = ludport_get(m->data, "data");
        } else if (strcmp(m->type, "state") == 0) {
            ludport_as_text(ludport_get(m->data, "from"), m->from, sizeof(m->from));
            m->from_number = number_of(players, m->from, strlen(m->from));
        }
        return p == end;
    }
    /* The rest starts with who it comes from. */
    m->from_number = *p;
    if (*p == 0) strcpy(m->from, "server");
    else if (is_known(players, *p)) id_text(m->from, players->ids[*p]);
    else return 0;
    p++;
    if (m->form == LUDPORT_FRAME_CHANGED) {
        strcpy(m->type, "cells");
        return end - p >= 7 && (end - p - 4) % 3 == 0;
    }
    if (m->form == FRAME_EVENT) {
        strcpy(m->type, "msg");
        p = read_name(p, end, m->name, sizeof(m->name));
        if (!p) return 0;
        m->data.p = p;
        m->data.end = end;
        return ludport_value_check(p, end, 0) == end;
    }
    strcpy(m->type, "state");
    if (m->form == FRAME_SHARED) {
        m->shared.p = p;
        m->shared.end = end;
        return check_object(p, end) == end;
    }
    if (m->form == FRAME_STATE) {
        m->states = p - 1; /* the number, then the state: as in FRAME_STATES */
        return m->from_number != 0 && check_object(p, end) == end;
    }
    if (m->form != FRAME_STATES) return 0;
    m->states = p;
    while (p && p < end) {
        if (!is_known(players, *p)) return 0;
        p = check_object(p + 1, end);
    }
    return p == end;
}

/* All of a message that came as one object. */
static ludport_value whole_of(const ludport_message *m) {
    ludport_value v;
    v.p = m->frame + 1;
    v.end = m->end;
    return v;
}

int ludport_next_player(const ludport_message *m, ludport_player *p) {
    static const ludport_value none = {NULL, NULL};
    if (m->form == FRAME_WHOLE) {
        /* Players without a number: rare, and never on Ludport's own servers. */
        int welcome = strcmp(m->type, "welcome") == 0;
        ludport_value player;
        if (!welcome && strcmp(m->type, "state") != 0) return 0;
        if (!ludport_next(ludport_get(whole_of(m), "players"), &p->at, p->id, sizeof(p->id), &player)) return 0;
        p->number = number_of(m->players, p->id, strlen(p->id));
        p->name = welcome ? ludport_get(player, "name") : none;
        p->state = welcome ? ludport_get(player, "state") : player;
        return 1;
    }
    if (!m->states) return 0;
    if (!p->at.p) p->at.p = m->states;
    if (p->at.p >= m->end) return 0;
    p->number = *p->at.p++;
    id_text(p->id, m->players->ids[p->number]);
    p->name = none;
    if (m->form == FRAME_WELCOME) {
        p->name.p = p->at.p;
        p->name.end = m->end;
        p->at.p = ludport_value_check(p->at.p, m->end, 0);
    }
    p->state.p = p->at.p;
    p->state.end = m->end;
    p->at.p = ludport_value_check(p->at.p, m->end, 0);
    return 1;
}

void ludport_stay_here(ludport_client *c) { c->stay_here = 1; }

/* Appends to what is in out, as far as it fits. */
static void append(char *out, size_t size, const char *before, const char *text) {
    size_t n = strlen(out);
    snprintf(out + n, size - n, "%s%s", before, text);
}

static void append_value(char *out, size_t size, const char *before, ludport_value v) {
    size_t n;
    append(out, size, before, "");
    n = strlen(out);
    ludport_value_text(v, out + n, size - n);
}

const char *ludport_message_text(const ludport_message *m, char *out, size_t size) {
    ludport_player p;
    const char *before = ", players ";
    if (size == 0) return "";
    out[0] = '\0';
    if (m->form == FRAME_WHOLE) return ludport_value_text(whole_of(m), out, size);
    append(out, size, m->type, "");
    if (m->from[0]) append(out, size, " from ", m->from);
    if (m->name[0]) append(out, size, " ", m->name);
    if (m->data.p) append_value(out, size, " ", m->data);
    memset(&p, 0, sizeof(p));
    while (ludport_next_player(m, &p)) {
        append(out, size, before, p.id);
        if (p.name.p) append_value(out, size, " ", p.name);
        append_value(out, size, " ", p.state);
        before = ", ";
    }
    if (m->shared.p && m->form != FRAME_WELCOME) append_value(out, size, ", shared ", m->shared);
    return out;
}

void ludport_set_format(ludport_client *c, int format) { c->format = format >= 1 && format <= 65535 ? format : 0; }
void ludport_another_if_full(ludport_client *c) { c->another_if_full = 1; }
void ludport_open_new_room(ludport_client *c) { c->open_new = 1; }

void ludport_wait_in_line(ludport_client *c, const char *ticket) {
    c->wait_in_line = 1;
    c->ticket[0] = '\0';
    if (ticket && strlen(ticket) < sizeof(c->ticket)) strcpy(c->ticket, ticket);
}

int ludport_line_place(const ludport_client *c) { return c->place; }
int ludport_is_my_turn(const ludport_client *c) { return c->my_turn; }
const char *ludport_line_ticket(const ludport_client *c) { return c->ticket; }

int ludport_take_seat(ludport_client *c) {
    unsigned char buf[16];
    ludport_values v;
    if (!c->my_turn) return -1;
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_text(&v, "t", "take");
    if (ludport_send_whole(c, &v) != 0) return -1;
    c->my_turn = 0;
    return 0;
}

void ludport_hello_start(const ludport_client *c, ludport_values *v, void *buf, size_t size) {
    ludport_values_start(v, buf, size);
    ludport_put_text(v, "t", "hello");
    ludport_put_int(v, "v", LUDPORT_PROTOCOL_VERSION);
    if (c->stay_here) ludport_put_text(v, "region", "here");
    if (c->format) ludport_put_int(v, "format", c->format);
    if (c->another_if_full) ludport_put_text(v, "ifFull", "another");
    if (c->open_new) ludport_put_bool(v, "open", 1);
    if (c->ticket[0]) ludport_put_text(v, "wait", c->ticket);
    else if (c->wait_in_line) ludport_put_bool(v, "wait", 1);
}

void ludport_hello_name(ludport_values *v, const char *name) {
    char text[80];
    size_t n;
    if (!name) name = "Player";
    n = strlen(name);
    if (n >= sizeof(text)) {
        n = sizeof(text) - 1;
        while (n > 0 && (name[n] & 0xC0) == 0x80) n--; /* never half a UTF-8 character */
    }
    memcpy(text, name, n);
    text[n] = '\0';
    ludport_put_text(v, "name", text);
}

/* Plaintext guest hello: always asks the server for a fresh ephemeral guest; never a proof, player id or token. */
int ludport_register(ludport_client *c, const char *public_key, const char *name, const char *room) {
    unsigned char buf[512];
    ludport_values v;
    ludport_hello_start(c, &v, buf, sizeof(buf));
    ludport_put_text(&v, "publicKey", public_key);
    ludport_put_bool(&v, "register", 1);
    ludport_hello_name(&v, name);
    if (room && *room) ludport_put_text(&v, "room", room);
    if (c->hold_seat) ludport_put_bool(&v, "hold", 1);
    if (ludport_send_whole(c, &v) != 0) return -1;
    c->hello_sent = 1;
    return 0;
}

void ludport_hold_seat(ludport_client *c) { c->hold_seat = 1; }

const char *ludport_rejoin_token(const ludport_client *c) { return c->rejoin; }

int ludport_rejoin(ludport_client *c, const char *token) {
    unsigned char buf[256];
    ludport_values v;
    if (!token || !*token || strlen(token) >= sizeof(c->rejoin)) return -1;
    ludport_hello_start(c, &v, buf, sizeof(buf));
    ludport_put_text(&v, "rejoin", token);
    if (ludport_send_whole(c, &v) != 0) return -1;
    c->hold_seat = 1;
    c->hello_sent = 1;
    return 0;
}

int ludport_reconnect(ludport_client *c) {
    char token[sizeof(c->rejoin)], server[sizeof(c->server)];
    unsigned short port = c->server_port;
    int stay_here = c->stay_here, format = c->format, ok;
    unsigned long lost_ms;
    if (c->transport || !c->rejoin[0] || !c->server[0]) return LUDPORT_NO_SEAT;
    mark_lost(c);
    lost_ms = c->lost_ms;
    if (now_ms() - lost_ms > LUDPORT_HOLD_GIVE_UP_MS) {
        c->rejoin[0] = '\0'; /* certainly given away by now: don't keep asking a server that may be gone */
        ludport_close(c);
        return LUDPORT_NO_SEAT;
    }
    memcpy(token, c->rejoin, sizeof(token));
    memcpy(server, c->server, sizeof(server));
    if (c->fd >= 0) close(c->fd);
    ok = ludport_connect(c, server, port) == 0 && ludport_wait_challenge(c, 3000) == 0;
    c->stay_here = stay_here;
    c->format = format;
    if (ok) ok = ludport_rejoin(c, token) == 0;
    /* The seat stays ours until a welcome brings the next token or the server says it is gone. */
    memcpy(c->rejoin, token, sizeof(token));
    c->hold_seat = 1;
    c->lost_ms = lost_ms;
    if (ok) return 0;
    c->lost = 1;
    ludport_close(c);
    return -1;
}

/* Blanks a secret in the message, which is in this client's own buffer: a game that shows or logs its messages never
 * shows it. text: the same secret, as it was read. */
static void blank(const ludport_message *m, ludport_value secret, const char *text) {
    size_t n = strlen(text), head = n < 32 ? 1 : 2;
    memset((unsigned char *)m->frame + (secret.p - m->frame) + head, '*', n);
}

/* Remembers what the welcome says about this player. */
static void capture_welcome(ludport_client *c, const ludport_message *m) {
    ludport_value token = ludport_get(m->data, "rejoin");
    c->you[0] = c->host_id[0] = c->rejoin[0] = '\0';
    c->lost_ms = 0;
    ludport_as_text(ludport_get(m->data, "you"), c->you, sizeof(c->you));
    ludport_as_text(ludport_get(m->data, "host"), c->host_id, sizeof(c->host_id));
    if (ludport_as_text(token, c->rejoin, sizeof(c->rejoin)) == 0) {
        blank(m, token, c->rejoin);
        if (!c->hold_seat) c->rejoin[0] = '\0';
    }
}

/* Keeps this player's place in line. It ends with the welcome, or with an error that doesn't lead to another server. */
static void capture_line(ludport_client *c, const ludport_message *m) {
    long place = 1;
    int fatal = 0;
    if (strcmp(m->type, "waiting") == 0) {
        ludport_value ticket = ludport_get(m->data, "ticket");
        ludport_as_int(ludport_get(m->data, "place"), &place);
        c->place = (int)place;
        c->my_turn = 0;
        if (ludport_as_text(ticket, c->ticket, sizeof(c->ticket)) == 0) blank(m, ticket, c->ticket);
    } else if (strcmp(m->type, "turn") == 0) {
        c->place = 0;
        c->my_turn = 1;
    } else if (strcmp(m->type, "welcome") == 0) {
        c->place = c->my_turn = 0;
        c->ticket[0] = '\0';
    } else if (strcmp(m->type, "error") == 0 && ludport_as_bool(ludport_get(m->data, "fatal"), &fatal) == 0 && fatal) {
        c->place = c->my_turn = 0;
        if (!ludport_get(m->data, "route").p) c->ticket[0] = '\0';
    }
}

static void capture(ludport_client *c, const ludport_message *m) {
    char code[24];
    if (c->wait_in_line) capture_line(c, m);
    if (strcmp(m->type, "challenge") == 0) ludport_as_text(ludport_get(m->data, "nonce"), c->nonce, sizeof(c->nonce));
    else if (strcmp(m->type, "welcome") == 0) capture_welcome(c, m);
    else if (strcmp(m->type, "host") == 0 || strcmp(m->type, "left") == 0 || strcmp(m->type, "joined") == 0)
        ludport_as_text(ludport_get(m->data, "host"), c->host_id, sizeof(c->host_id));
    else if (strcmp(m->type, "error") == 0 && ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code)) == 0 &&
             strcmp(code, "REJOIN_FAILED") == 0)
        c->rejoin[0] = '\0';
    /* A durable "registered" reply is never valid on plaintext TCP: the client neither stores nor reports it. */
}

int ludport_wait_challenge(ludport_client *c, int timeout_ms) {
    int waited = 0;
    while (c->nonce[0] == '\0' && waited < timeout_ms) {
        if (ludport_poll(c, NULL, NULL, 50) < 0) return -1;
        waited += 50;
    }
    return c->nonce[0] ? 0 : -1;
}

size_t ludport_packed_overhead(int kind, const char *to, const char *name) {
    /* The kind, a number and the two bytes a name's length can take; an id only when the player has no number. */
    return 4 + (name ? strlen(name) : 0) + (kind == LUDPORT_FRAME_TO && to ? strlen(to) + 24 : 0);
}

int ludport_send_packed(ludport_client *c, int kind, const char *to, const char *name, const unsigned char *value, size_t n) {
    static const unsigned char nothing = 0xD0; /* null */
    unsigned char frame[LUDPORT_MAX_FRAME];
    size_t at = 0, length = name ? strlen(name) : 0;
    int number = 0;
    if (!value) {
        value = &nothing;
        n = 1;
    }
    if (n == 0 || length > 255) return -1;
    if (n + ludport_packed_overhead(kind, to, name) > sizeof(frame)) return -1;
    if (kind == LUDPORT_FRAME_TO) {
        if (!to || !*to) return -1;
        number = strcmp(to, LUDPORT_TO_HOST) == 0 ? 0 : number_of(&c->players, to, strlen(to));
        if (number == 0 && strcmp(to, LUDPORT_TO_HOST) != 0) {
            /* Nobody this connection knows: the server answers UNKNOWN_PLAYER. */
            ludport_values v;
            ludport_value data;
            data.p = value;
            data.end = value + n;
            frame[at++] = FRAME_REQUEST;
            ludport_values_start(&v, frame + 1, sizeof(frame) - 1);
            ludport_put_text(&v, "t", "send");
            ludport_put_text(&v, "to", to);
            ludport_put_text(&v, "type", name);
            ludport_put_value(&v, "data", data);
            at += ludport_values_size(&v);
            return at > 1 ? send_frame(c, frame, at) : -1;
        }
    }
    frame[at++] = (unsigned char)kind;
    if (kind == LUDPORT_FRAME_TO) frame[at++] = (unsigned char)number;
    if (kind == LUDPORT_FRAME_TO || kind == LUDPORT_FRAME_EVENT) {
        if (length < 32) {
            frame[at++] = (unsigned char)(0x80 | length);
        } else {
            frame[at++] = 0xD5;
            frame[at++] = (unsigned char)length;
        }
        if (length > 0) memcpy(frame + at, name, length);
        at += length;
    }
    memcpy(frame + at, value, n);
    return send_frame(c, frame, at + n);
}

/* Values that didn't fit their buffer have size 0, which send_packed refuses. */
static int send_values(ludport_client *c, int kind, const char *to, const char *name, const ludport_values *v) {
    return v ? ludport_send_packed(c, kind, to, name, v->buf, ludport_values_size(v))
             : ludport_send_packed(c, kind, to, name, NULL, 0);
}

int ludport_set_me(ludport_client *c, const ludport_values *patch) {
    return patch ? send_values(c, LUDPORT_FRAME_ME, NULL, NULL, patch) : -1;
}

int ludport_set_shared(ludport_client *c, const ludport_values *patch) {
    return patch ? send_values(c, LUDPORT_FRAME_SHARED, NULL, NULL, patch) : -1;
}

int ludport_send_event(ludport_client *c, const char *name, const ludport_values *data) {
    return send_values(c, LUDPORT_FRAME_EVENT, NULL, name, data);
}

int ludport_send_to(ludport_client *c, const char *to, const char *name, const ludport_values *data) {
    return send_values(c, LUDPORT_FRAME_TO, to, name, data);
}

int ludport_send_event_bytes(ludport_client *c, const char *name, const void *bytes, size_t n) {
    unsigned char value[LUDPORT_MAX_FRAME];
    ludport_values v;
    /* A list of one is packed as its head and the item: send only the item. */
    ludport_values_start_list(&v, value, sizeof(value));
    ludport_put_bytes(&v, NULL, bytes, n);
    if (ludport_values_size(&v) == 0) return -1;
    return ludport_send_packed(c, LUDPORT_FRAME_EVENT, NULL, name, value + 1, ludport_values_size(&v) - 1);
}

int ludport_is_host(const ludport_client *c) { return c->you[0] && strcmp(c->you, c->host_id) == 0; }

static int error_route(const ludport_message *m, const char *port_field, char *host, size_t host_len,
                       unsigned short *port_out, char *region, size_t region_len) {
    ludport_value route;
    long port;
    if (!m || !host || host_len == 0 || !port_out) return -1;
    route = ludport_get(m->data, "route");
    if (ludport_as_text(ludport_get(route, "host"), host, host_len) != 0 || host[0] == '\0') return -1;
    if (ludport_as_int(ludport_get(route, port_field), &port) != 0 || port < 1 || port > 65535) return -1;
    *port_out = (unsigned short)port;
    if (region && region_len > 0 && ludport_as_text(ludport_get(route, "region"), region, region_len) != 0)
        region[0] = '\0';
    return 0;
}

int ludport_error_route(const ludport_message *m, char *host, size_t host_len, unsigned short *plaintext_port,
                        char *region, size_t region_len) {
    return error_route(m, "plaintextPort", host, host_len, plaintext_port, region, region_len);
}

int ludport_error_route_tls(const ludport_message *m, char *host, size_t host_len, unsigned short *tls_port,
                            char *region, size_t region_len) {
    return error_route(m, "tlsPort", host, host_len, tls_port, region, region_len);
}

/* Reads what arrived into the receive buffer. Returns 1 if data arrived, 0 if none, <0 on close or failure. */
static int receive(ludport_client *c, unsigned char *buf, size_t cap, int timeout_ms) {
    fd_set set;
    struct timeval tv;
    ssize_t r;
    if (c->len >= cap) return -1; /* a frame larger than the buffer; caught before this in ludport_poll */
    if (c->transport) {
        int n = c->transport->recv(c, buf + c->len, cap - c->len, timeout_ms);
        if (n <= 0) return n;
        c->len += (size_t)n;
        return 1;
    }
    FD_ZERO(&set);
    FD_SET(c->fd, &set);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (select(c->fd + 1, &set, NULL, NULL, &tv) <= 0) return 0;
    r = recv(c->fd, (char *)buf + c->len, cap - c->len, 0);
    if (r <= 0) return -1;
    c->len += (size_t)r;
    return 1;
}

/* Pings when it is time. Returns -1 when that failed. */
static int keep_alive(ludport_client *c) {
    unsigned long now = now_ms();
    if (!c->hello_sent) return 0;
    if (c->rejoin[0]) {
        /* A held seat: hear from the server often enough to notice a network that is gone. */
        if (c->ping_ms || (now - c->last_send_ms < LUDPORT_HOLD_PING_MS && now - c->last_recv_ms < LUDPORT_HOLD_PING_MS))
            return 0;
        if (ludport_ping(c) != 0) return -1;
        c->ping_ms = now ? now : 1;
        return 0;
    }
    return now - c->last_send_ms >= LUDPORT_KEEPALIVE_MS ? ludport_ping(c) : 0;
}

static int poll_once(ludport_client *c, ludport_on_message cb, void *user, int timeout_ms) {
    unsigned char *buf = c->transport ? c->transport->rbuf : c->buf;
    size_t cap = c->transport ? c->transport->rcap : sizeof(c->buf);
    size_t limit = cap - 4;
    unsigned opened = c->opened;
    int got;
    if (c->fd < 0) return -1;
    if (keep_alive(c) != 0) return -1;
    got = receive(c, buf, cap, timeout_ms);
    if (got == 0 && c->ping_ms && now_ms() - c->ping_ms >= LUDPORT_HOLD_DEAD_MS) return -1;
    if (got <= 0) return got;
    c->last_recv_ms = now_ms();
    c->ping_ms = 0;
    for (;;) {
        size_t n;
        ludport_message m;
        if (c->len < 4) break;
        n = ((size_t)buf[0] << 24) | ((size_t)buf[1] << 16) | ((size_t)buf[2] << 8) | buf[3];
        if (n > limit) return -1; /* larger than this client can hold */
        if (c->len < 4 + n) break;
        c->traffic.received_messages++;
        c->traffic.received_bytes += (unsigned long)n;
        /* A frame of a kind this version doesn't know is skipped. */
        if (ludport_message_read(&m, &c->players, buf + 4, n)) {
            int numbers = strcmp(m.type, "numbers") == 0;
            capture(c, &m);
            /* A transport may keep a message from the game (the secure connection's credential reply). This plaintext
             * guest client never accepts a durable registration reply, even if a server sends one. */
            if (c->transport && c->transport->capture(c, &m)) {
            } else if (cb && strcmp(m.type, "registered") != 0 && (!numbers || c->raw_numbers)) {
                cb(&m, user);
            }
        }
        /* The callback closed the connection, which freed a transport's buffer. It may have opened another one since. */
        if (c->opened != opened) return c->fd < 0 ? -1 : 1;
        if (c->fd < 0) return -1;
        memmove(buf, buf + 4 + n, c->len - 4 - n);
        c->len -= 4 + n;
    }
    return 1;
}

int ludport_poll(ludport_client *c, ludport_on_message cb, void *user, int timeout_ms) {
    int r = poll_once(c, cb, user, timeout_ms);
    if (r < 0) mark_lost(c);
    return r;
}

void ludport_leave(ludport_client *c) {
    static const unsigned char leave[] = {FRAME_REQUEST, 0xE1, 0x81, 't', 0x85, 'l', 'e', 'a', 'v', 'e'};
    if (c->fd >= 0 && c->hello_sent && !c->lost) send_frame(c, leave, sizeof(leave));
    c->rejoin[0] = '\0';
    ludport_close(c);
}

void ludport_close(ludport_client *c) {
    if (c->rejoin[0] && !c->lost) {
        ludport_leave(c);
        return;
    }
    if (c->transport) {
        c->transport->close(c); /* also closes the socket */
        c->transport = NULL;
    }
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->hello_sent = 0;
}

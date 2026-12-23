/*
 * Host guest-safety test for the C client. A fake plaintext server checks that ludport_register sends a
 * protocol-v2 guest hello with no player id, proof, secret or reusable token, and that a fatal
 * UNSUPPORTED_VERSION error (incompatible protocol version) is delivered to the client callback.
 */
/* Apple's headers hide MSG_NOSIGNAL and SO_NOSIGPIPE when only _POSIX_C_SOURCE is set (ludport_transport.h). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "ludport_client.h"
#include "ludport_transport.h"
#include "test_text.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int read_exact(int fd, unsigned char *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        fd_set set;
        struct timeval tv;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        tv.tv_sec = 3;
        tv.tv_usec = 0;
        if (select(fd + 1, &set, NULL, NULL, &tv) <= 0) return -1;
        ssize_t r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/* The client's next message as text. */
static int read_frame(int fd, char *out, size_t cap) {
    unsigned char hdr[4], frame[LUDPORT_MAX_FRAME];
    if (read_exact(fd, hdr, 4) != 0) return -1;
    size_t n = ((size_t)hdr[0] << 24) | ((size_t)hdr[1] << 16) | ((size_t)hdr[2] << 8) | hdr[3];
    if (n == 0 || n > sizeof(frame)) return -1;
    if (read_exact(fd, frame, n) != 0) return -1;
    text_of_frame(frame, n, out, cap);
    return 0;
}

static int write_all(int fd, const unsigned char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, (const char *)p, n, 0);
        if (w <= 0) return -1;
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

static int send_bytes(int fd, const unsigned char *frame, size_t n) {
    unsigned char hdr[4];
    hdr[0] = (unsigned char)(n >> 24);
    hdr[1] = (unsigned char)(n >> 16);
    hdr[2] = (unsigned char)(n >> 8);
    hdr[3] = (unsigned char)n;
    return write_all(fd, hdr, 4) == 0 && write_all(fd, frame, n) == 0 ? 0 : -1;
}

static int send_frame(int fd, const char *text) {
    unsigned char frame[LUDPORT_MAX_FRAME];
    return send_bytes(fd, frame, frame_of(text, frame, sizeof(frame)));
}

static volatile int saw_unsupported = 0;
static volatile int saw_registered = 0;

static void on_message(const ludport_message *m, void *user) {
    char code[40] = "";
    (void)user;
    if (strcmp(m->type, "registered") == 0) saw_registered = 1;
    ludport_as_text(ludport_get(m->data, "code"), code, sizeof(code));
    if (strcmp(m->type, "error") == 0 && strcmp(code, "UNSUPPORTED_VERSION") == 0) saw_unsupported = 1;
}

static int run_child(unsigned short port, int stay) {
    ludport_client c;
    if (ludport_connect(&c, "127.0.0.1", port) != 0) return 10;
    if (ludport_wait_challenge(&c, 3000) != 0) {
        ludport_close(&c);
        return 11;
    }
    if (stay) ludport_stay_here(&c);
    if (ludport_register(&c, "pk_test", "Guest", NULL) != 0) {
        ludport_close(&c);
        return 12;
    }
    if (ludport_set_shared(&c, values_of("{\"world\":7}")) != 0) {
        ludport_close(&c);
        return 15;
    }
    for (int i = 0; i < 100 && !saw_unsupported; i++) {
        if (ludport_poll(&c, on_message, NULL, 50) < 0) break;
    }
    ludport_close(&c);
    if (saw_registered) return 14;
    return saw_unsupported ? 0 : 13;
}

/* One join against a fake server. Returns 0 when the hello was right. */
static int check_hello(int stay) {
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return 1;
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001UL); /* 127.0.0.1 */
    addr.sin_port = 0;
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listen_fd, 1) != 0) return 1;
    socklen_t len = sizeof(addr);
    if (getsockname(listen_fd, (struct sockaddr *)&addr, &len) != 0) return 1;
    unsigned short port = ntohs(addr.sin_port);

    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        close(listen_fd);
        _exit(run_child(port, stay));
    }
    int conn = accept(listen_fd, NULL, NULL);
    close(listen_fd);
    int ok = conn >= 0;
    char hello[2048];
    /* A server that still greets old clients in JSON first: that frame is skipped. */
    const char *old = "{\"t\":\"challenge\",\"nonce\":\"old\"}";
    if (ok && send_bytes(conn, (const unsigned char *)old, strlen(old)) != 0) ok = 0;
    if (ok && send_frame(conn, "{\"t\":\"challenge\",\"nonce\":\"test-nonce\"}") != 0) ok = 0;
    if (ok && read_frame(conn, hello, sizeof(hello)) != 0) ok = 0;
    if (ok) {
        const char *required[] = {"\"t\":\"hello\"", "\"v\":2", "\"publicKey\":\"pk_test\"", "\"register\":true"};
        for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++)
            if (!strstr(hello, required[i])) ok = 0;
        const char *forbidden[] = {"playerId", "proof", "playerSecret", "token", "player_id", "player_secret"};
        for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++)
            if (strstr(hello, forbidden[i])) ok = 0;
        if (!strstr(hello, "name")) ok = 0;
        /* Only a game that asks for it stays on the server it chose. */
        if ((strstr(hello, "\"region\":\"here\"") != NULL) != stay) ok = 0;
    }
    // Room shared state (kept worlds) goes out as a set with scope shared.
    if (ok) {
        char shared_msg[256];
        if (read_frame(conn, shared_msg, sizeof(shared_msg)) != 0 || strcmp(shared_msg, "{\"t\":\"set\",\"scope\":\"shared\",\"patch\":{\"world\":7}}") != 0)
            ok = 0;
    }
    // A durable registration reply must never be stored or delivered by this plaintext guest client.
    if (ok && send_frame(conn, "{\"t\":\"registered\",\"playerId\":\"p_old\",\"playerSecret\":\"s3cret\"}") != 0) ok = 0;
    if (ok && send_frame(conn, "{\"t\":\"error\",\"code\":\"UNSUPPORTED_VERSION\",\"message\":\"Incompatible version.\",\"fix\":\"Update.\",\"fatal\":true}") != 0)
        ok = 0;
    if (conn >= 0) close(conn);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "child failed (status %d)\n", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        ok = 0;
    }
    return ok ? 0 : 1;
}

static const ludport_message *message(const char *text) {
    static unsigned char frame[LUDPORT_MAX_FRAME];
    static ludport_players players;
    static ludport_message m;
    if (!ludport_message_read(&m, &players, frame, frame_of(text, frame, sizeof(frame)))) exit(9);
    return &m;
}

int main(void) {
    if (check_hello(0) != 0 || check_hello(1) != 0) {
        fprintf(stderr, "test_guest failed\n");
        return 1;
    }
    {
        /* Sending after the server closed returns an error; it must not end the game with SIGPIPE. */
        int fds[2];
        ludport_client gone;
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return 1;
        memset(&gone, 0, sizeof(gone));
        gone.fd = fds[0];
#ifdef SO_NOSIGPIPE
        int on = 1;
        setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
        close(fds[1]);
        if (ludport_ping(&gone) != -1) {
            fprintf(stderr, "test_guest: a send on a closed connection did not fail\n");
            return 1;
        }
        close(fds[0]);
    }
    {
        char rhost[64], rreg[32];
        unsigned short rport = 0;
        const char *with_route =
            "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true,"
            "\"route\":{\"region\":\"eu-central\",\"host\":\"127.0.0.1\",\"tlsPort\":8790,\"plaintextPort\":8789}}";
        const char *tls_only =
            "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true,"
            "\"route\":{\"region\":\"eu-central\",\"host\":\"127.0.0.1\",\"tlsPort\":8790}}";
        const char *plaintext_only = "{\"t\":\"error\",\"route\":{\"host\":\"127.0.0.1\",\"plaintextPort\":8789}}";
        if (ludport_error_route(message(with_route), rhost, sizeof(rhost), &rport, rreg, sizeof(rreg)) != 0 ||
            strcmp(rhost, "127.0.0.1") != 0 || rport != 8789 || strcmp(rreg, "eu-central") != 0) {
            fprintf(stderr, "test_guest: failed to parse trusted plaintext route\n");
            return 1;
        }
        if (ludport_error_route(message(tls_only), rhost, sizeof(rhost), &rport, rreg, sizeof(rreg)) == 0) {
            fprintf(stderr, "test_guest: accepted route without plaintextPort\n");
            return 1;
        }
        /* A secure connection reads its own port, and never takes a plaintext one instead. */
        if (ludport_error_route_tls(message(with_route), rhost, sizeof(rhost), &rport, NULL, 0) != 0 || rport != 8790 ||
            ludport_error_route_tls(message(plaintext_only), rhost, sizeof(rhost), &rport, NULL, 0) == 0) {
            fprintf(stderr, "test_guest: wrong port for a secure connection\n");
            return 1;
        }
        if (ludport_error_route(message("{\"t\":\"error\",\"code\":\"ROOM_FULL\"}"), rhost, sizeof(rhost), &rport, rreg,
                                sizeof(rreg)) == 0) {
            fprintf(stderr, "test_guest: accepted error without route\n");
            return 1;
        }
    }
    printf("test_guest: protocol v%d guest hello has register:true and no credential/proof/token; set_shared sends shared state; registered reply dropped; UNSUPPORTED_VERSION and trusted route parsing verified\n",
           LUDPORT_PROTOCOL_VERSION);
    return 0;
}

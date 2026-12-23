/*
 * Host keepalive test for the C client, built with a short LUDPORT_KEEPALIVE_MS. A fake plaintext server checks
 * that an idle client sends no ping before ludport_register, then pings on its own from ludport_poll once nothing
 * was sent for the keepalive interval, so a player who stands still is not closed by the 60-second idle cutoff.
 */
#include "ludport_client.h"
#include "test_text.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int read_exact(int fd, unsigned char *buf, size_t n, int timeout_s) {
    size_t got = 0;
    while (got < n) {
        fd_set set;
        struct timeval tv;
        ssize_t r;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        tv.tv_sec = timeout_s;
        tv.tv_usec = 0;
        if (select(fd + 1, &set, NULL, NULL, &tv) <= 0) return -1;
        r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int read_frame(int fd, char *out, size_t cap, int timeout_s) {
    unsigned char hdr[4], frame[LUDPORT_MAX_FRAME];
    size_t n;
    if (read_exact(fd, hdr, 4, timeout_s) != 0) return -1;
    n = ((size_t)hdr[0] << 24) | ((size_t)hdr[1] << 16) | ((size_t)hdr[2] << 8) | hdr[3];
    if (n == 0 || n > sizeof(frame)) return -1;
    if (read_exact(fd, frame, n, timeout_s) != 0) return -1;
    text_of_frame(frame, n, out, cap);
    return 0;
}

static int send_frame(int fd, const char *text) {
    unsigned char hdr[4], frame[LUDPORT_MAX_FRAME];
    size_t n = frame_of(text, frame, sizeof(frame));
    hdr[0] = (unsigned char)(n >> 24);
    hdr[1] = (unsigned char)(n >> 16);
    hdr[2] = (unsigned char)(n >> 8);
    hdr[3] = (unsigned char)n;
    if (send(fd, (const char *)hdr, 4, 0) != 4) return -1;
    return send(fd, frame, n, 0) == (ssize_t)n ? 0 : -1;
}

/* The client: connects, waits idle for two keepalive intervals before joining, joins, then only polls. */
static int run_child(unsigned short port) {
    ludport_client c;
    int i;
    if (ludport_connect(&c, "127.0.0.1", port) != 0) return 10;
    if (ludport_wait_challenge(&c, 3000) != 0) return 11;
    for (i = 0; i < 2 * LUDPORT_KEEPALIVE_MS / 50; i++)
        if (ludport_poll(&c, NULL, NULL, 50) < 0) return 12;
    if (ludport_register(&c, "pk_test", "Guest", NULL) != 0) return 13;
    for (i = 0; i < 6 * LUDPORT_KEEPALIVE_MS / 50; i++)
        if (ludport_poll(&c, NULL, NULL, 50) < 0) break;
    ludport_close(&c);
    return 0;
}

int main(void) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    char frame[2048];
    int one = 1, conn, ok = 1, pings = 0, status = 0;
    pid_t pid;
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001UL);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listen_fd, 1) != 0) return 1;
    if (getsockname(listen_fd, (struct sockaddr *)&addr, &len) != 0) return 1;

    pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        close(listen_fd);
        _exit(run_child(ntohs(addr.sin_port)));
    }
    conn = accept(listen_fd, NULL, NULL);
    close(listen_fd);
    if (conn < 0 || send_frame(conn, "{\"t\":\"challenge\",\"nonce\":\"test-nonce\"}") != 0) ok = 0;
    /* The first frame must be the hello: no ping while the client has not joined. */
    if (ok && (read_frame(conn, frame, sizeof(frame), 5) != 0 || !strstr(frame, "\"t\":\"hello\""))) {
        fprintf(stderr, "test_keepalive: expected the hello first, got %s\n", frame);
        ok = 0;
    }
    /* Then, with the client only polling, pings about every LUDPORT_KEEPALIVE_MS. */
    while (ok && read_frame(conn, frame, sizeof(frame), 2) == 0) {
        if (strcmp(frame, "{\"t\":\"ping\",\"n\":0}") != 0) {
            fprintf(stderr, "test_keepalive: unexpected frame %s\n", frame);
            ok = 0;
        }
        pings++;
    }
    if (conn >= 0) close(conn);
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) ok = 0;
    /* Six intervals of polling: expect five or six pings, never a flood. */
    if (pings < 4 || pings > 7) {
        fprintf(stderr, "test_keepalive: %d pings in 6 keepalive intervals\n", pings);
        ok = 0;
    }
    if (!ok) {
        fprintf(stderr, "test_keepalive failed\n");
        return 1;
    }
    printf("test_keepalive: no ping before the hello; %d keepalive pings from ludport_poll while idle\n", pings);
    return 0;
}

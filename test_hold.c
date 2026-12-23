/*
 * Host test for full play over plaintext TCP (plaintextFullPlayers): the host, messages to one player, and the seat
 * that is held after a dropout. The test is the server: the client runs in the same thread, over a real socket.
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

#define CHECK(what)                                                    \
    do {                                                               \
        if (!(what)) {                                                 \
            fprintf(stderr, "test_hold: line %d: %s\n", __LINE__, #what); \
            return 1;                                                  \
        }                                                              \
    } while (0)

static int read_exact(int fd, unsigned char *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        fd_set set;
        struct timeval tv;
        ssize_t r;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        if (select(fd + 1, &set, NULL, NULL, &tv) <= 0) return -1;
        r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/* The next frame from the client, or "" when the connection ended. */
static const char *read_frame(int fd) {
    static char text[4 * LUDPORT_MAX_FRAME];
    unsigned char hdr[4], frame[LUDPORT_MAX_FRAME];
    size_t n;
    text[0] = '\0';
    if (read_exact(fd, hdr, 4) != 0) return text;
    n = ((size_t)hdr[0] << 24) | ((size_t)hdr[1] << 16) | ((size_t)hdr[2] << 8) | hdr[3];
    if (n <= sizeof(frame) && read_exact(fd, frame, n) == 0) text_of_frame(frame, n, text, sizeof(text));
    return text;
}

/* The next message that isn't a ping: with the short ping time of this test one can come in between at any moment. */
static const char *next_frame(int fd) {
    const char *frame;
    do frame = read_frame(fd);
    while (strncmp(frame, "{\"t\":\"ping\"", 11) == 0);
    return frame;
}

static void send_frame(int fd, const char *text) {
    unsigned char out[LUDPORT_MAX_FRAME + 4];
    size_t n = frame_of(text, out + 4, LUDPORT_MAX_FRAME);
    out[0] = out[1] = 0;
    out[2] = (unsigned char)(n >> 8);
    out[3] = (unsigned char)n;
    if (send(fd, (const char *)out, n + 4, 0) != (ssize_t)(n + 4)) perror("send");
}

static int listen_fd;

/* Accepts the client's waiting connection and greets it. */
static int greet(void) {
    int fd = accept(listen_fd, NULL, NULL);
    send_frame(fd, "{\"t\":\"challenge\",\"nonce\":\"n\"}");
    return fd;
}

/* Everything the game's callback got. */
static char seen[4096];
static void on_message(const ludport_message *m, void *user) {
    const char *text = text_of(m);
    (void)user;
    if (strlen(seen) + strlen(m->type) + strlen(text) + 3 > sizeof(seen)) return;
    strcat(seen, m->type);
    strcat(seen, " ");
    strcat(seen, text);
    strcat(seen, "\n");
}

/* Lets the client read what was sent. Returns the last ludport_poll result. */
static int pump(ludport_client *c) {
    int i, r = 0;
    for (i = 0; i < 3 && r >= 0; i++) r = ludport_poll(c, on_message, NULL, 20);
    return r;
}

#define WELCOME(you, host, rejoin)                                                                             \
    "{\"t\":\"welcome\",\"v\":2,\"you\":\"" you "\",\"room\":\"R\",\"mode\":\"relay\",\"host\":\"" host "\"" rejoin \
    ",\"players\":{\"p_b\":{\"name\":\"B\",\"state\":{\"you\":\"p_x\",\"host\":\"p_x\",\"rejoin\":\"stolen\"}}},\"shared\":{}}"

int main(void) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    ludport_client c, second;
    unsigned short port;
    int server, i;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001UL);
    CHECK(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(listen_fd, 4) == 0);
    CHECK(getsockname(listen_fd, (struct sockaddr *)&addr, &len) == 0);
    port = ntohs(addr.sin_port);

    /* A client that doesn't ask: the hello says nothing about it, and a drop leaves nothing to come back to. */
    CHECK(ludport_connect(&c, "127.0.0.1", port) == 0);
    server = greet();
    CHECK(ludport_wait_challenge(&c, 1000) == 0);
    CHECK(ludport_register(&c, "pk", "A", NULL) == 0);
    CHECK(!strstr(next_frame(server), "hold"));
    send_frame(server, WELCOME("p_a", "p_a", ""));
    CHECK(pump(&c) >= 0);
    CHECK(ludport_is_host(&c));
    CHECK(ludport_rejoin_token(&c)[0] == '\0'); /* not the one in another player's state */
    close(server);
    CHECK(pump(&c) == -1);
    CHECK(ludport_reconnect(&c) == LUDPORT_NO_SEAT);
    ludport_close(&c);

    /* Asking: the token comes from the welcome only, and the game never sees it in the message. */
    CHECK(ludport_connect(&c, "127.0.0.1", port) == 0);
    server = greet();
    CHECK(ludport_wait_challenge(&c, 1000) == 0);
    ludport_hold_seat(&c);
    CHECK(ludport_register(&c, "pk", "A", "ROOM") == 0);
    CHECK(strstr(next_frame(server), "\"hold\":true"));
    seen[0] = '\0';
    send_frame(server, WELCOME("p_a", "p_b", ",\"rejoin\":\"00jfirst\""));
    CHECK(pump(&c) >= 0);
    CHECK(strcmp(ludport_rejoin_token(&c), "00jfirst") == 0);
    CHECK(strstr(seen, "\"rejoin\":\"********\"") && !strstr(seen, "00jfirst"));

    /* The host follows every message that can change it; a player's own state can't. */
    CHECK(!ludport_is_host(&c));
    send_frame(server, "{\"t\":\"state\",\"players\":{\"p_b\":{\"host\":\"p_a\"}}}");
    CHECK(pump(&c) >= 0 && !ludport_is_host(&c));
    send_frame(server, "{\"t\":\"host\",\"host\":\"p_a\"}");
    CHECK(pump(&c) >= 0 && ludport_is_host(&c));
    send_frame(server, "{\"t\":\"joined\",\"player\":{\"id\":\"p_c\",\"name\":\"\\\"host\\\":\\\"p_c\\\"\"}}");
    CHECK(pump(&c) >= 0 && ludport_is_host(&c));
    send_frame(server, "{\"t\":\"left\",\"player\":\"p_c\",\"host\":\"p_b\"}");
    CHECK(pump(&c) >= 0 && !ludport_is_host(&c));

    CHECK(ludport_send_to(&c, LUDPORT_TO_HOST, "hit", values_of("{\"n\":1}")) == 0);
    CHECK(strcmp(next_frame(server), "{\"t\":\"send\",\"to\":\"host\",\"type\":\"hit\",\"data\":{\"n\":1}}") == 0);
    CHECK(ludport_send_to(&c, "p_b", "hi", NULL) == 0);
    CHECK(strcmp(next_frame(server), "{\"t\":\"send\",\"to\":\"p_b\",\"type\":\"hi\",\"data\":null}") == 0);
    CHECK(ludport_send_to(&c, "", "hi", NULL) == -1);

    /* A server that answers keeps the connection; one that has gone silent is noticed, although sending still works. */
    for (i = 0; i < 12; i++) {
        CHECK(ludport_poll(&c, NULL, NULL, 50) >= 0);
        if (i % 4 == 3) send_frame(server, "{\"t\":\"pong\",\"n\":0}");
    }
    for (i = 0; i < 30 && ludport_poll(&c, NULL, NULL, 50) >= 0; i++) ludport_set_me(&c, values_of("{\"x\":1}"));
    CHECK(i >= 5 && i < 30);

    /* Closing a lost connection keeps the seat. The same player takes it back, with the next token. */
    ludport_close(&c);
    close(server);
    {
        /* The server greets only once the client has connected: queue the greeting from a second process. */
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            const char *hello;
            server = greet();
            hello = next_frame(server);
            if (strcmp(hello, "{\"t\":\"hello\",\"v\":2,\"rejoin\":\"00jfirst\"}") != 0) {
                fprintf(stderr, "test_hold: got %s\n", hello);
                _exit(1);
            }
            send_frame(server, WELCOME("p_a", "p_b", ",\"rejoin\":\"00jsecond\""));
            _exit(strcmp(next_frame(server), "{\"t\":\"leave\"}") != 0);
        }
        CHECK(ludport_reconnect(&c) == 0);
        CHECK(pump(&c) >= 0);
        CHECK(strcmp(ludport_rejoin_token(&c), "00jsecond") == 0);
        /* Closing a working connection leaves for good. */
        ludport_close(&c);
        CHECK(ludport_reconnect(&c) == LUDPORT_NO_SEAT);
        {
            int status = 1;
            CHECK(waitpid(pid, &status, 0) == pid && status == 0);
        }
    }

    /* By hand on a new struct, and a server that says the seat is gone. */
    CHECK(ludport_connect(&second, "127.0.0.1", port) == 0);
    server = greet();
    CHECK(ludport_wait_challenge(&second, 1000) == 0);
    CHECK(ludport_rejoin(&second, "") == -1);
    CHECK(ludport_rejoin(&second, "00jold") == 0);
    CHECK(strcmp(next_frame(server), "{\"t\":\"hello\",\"v\":2,\"rejoin\":\"00jold\"}") == 0);
    send_frame(server, "{\"t\":\"error\",\"code\":\"REJOIN_FAILED\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true}");
    close(server);
    pump(&second);
    CHECK(ludport_reconnect(&second) == LUDPORT_NO_SEAT);
    ludport_close(&second);

    /* A server that can't be reached: the seat stays, for the next try. */
    CHECK(ludport_connect(&c, "127.0.0.1", port) == 0);
    server = greet();
    CHECK(ludport_wait_challenge(&c, 1000) == 0);
    ludport_hold_seat(&c);
    ludport_register(&c, "pk", "A", NULL);
    send_frame(server, WELCOME("p_a", "p_a", ",\"rejoin\":\"00jthird\""));
    CHECK(pump(&c) >= 0);
    close(server);
    close(listen_fd);
    while (pump(&c) >= 0) {
    }
    CHECK(ludport_reconnect(&c) == -1);
    CHECK(strcmp(ludport_rejoin_token(&c), "00jthird") == 0);
    CHECK(ludport_reconnect(&c) == -1);
    ludport_leave(&c);
    CHECK(ludport_reconnect(&c) == LUDPORT_NO_SEAT);

    printf("test_hold: host, messages to one player, and a held seat taken back once; the token stays out of the game's messages\n");
    return 0;
}

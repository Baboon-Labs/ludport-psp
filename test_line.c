/*
 * Host test for waiting in line when a game is full (ludport_wait_in_line). The test is the server: the client runs in
 * the same thread, over a real socket.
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
#include <unistd.h>

#define CHECK(what)                                                    \
    do {                                                               \
        if (!(what)) {                                                 \
            fprintf(stderr, "test_line: line %d: %s\n", __LINE__, #what); \
            return 1;                                                  \
        }                                                              \
    } while (0)

/* The next message from the client as JSON text, or "" when the connection ended. */
static const char *next_frame(int fd) {
    static unsigned char frame[LUDPORT_MAX_FRAME];
    static char text[8000];
    unsigned char hdr[4];
    size_t n = 0;
    if (recv(fd, hdr, 4, MSG_WAITALL) == 4) n = ((size_t)hdr[2] << 8) | hdr[3];
    if (n == 0 || n > sizeof(frame) || recv(fd, frame, n, MSG_WAITALL) != (ssize_t)n) return "";
    text_of_frame(frame, n, text, sizeof(text));
    return text;
}

static void send_frame(int fd, const char *json) {
    unsigned char out[LUDPORT_MAX_FRAME + 4];
    size_t n = frame_of(json, out + 4, sizeof(out) - 4);
    out[0] = out[1] = 0;
    out[2] = (unsigned char)(n >> 8);
    out[3] = (unsigned char)n;
    if (send(fd, (const char *)out, n + 4, 0) != (ssize_t)(n + 4)) perror("send");
}

/* The types of the messages the game's callback got. */
static char seen[400];
static int ticket_shown;
static void on_message(const ludport_message *m, void *user) {
    char text[600];
    (void)user;
    if (strstr(ludport_message_text(m, text, sizeof(text)), "abc.")) ticket_shown = 1;
    if (strlen(seen) + strlen(m->type) + 2 > sizeof(seen)) return;
    strcat(seen, m->type);
    strcat(seen, " ");
}

/* Lets the client read what was sent, also when the system holds back the second of two small messages (40 ms). Returns the last ludport_poll result. */
static int pump(ludport_client *c) {
    int i, r = 0;
    seen[0] = '\0';
    for (i = 0; i < 4 && r >= 0; i++) r = ludport_poll(c, on_message, NULL, 25);
    return r;
}

/* As a game does it when it is sent to another server: closes the connection and opens the next one, inside the callback. */
static unsigned short next_port;
static void on_message_reconnect(const ludport_message *m, void *user) {
    ludport_client *c = (ludport_client *)user;
    on_message(m, NULL);
    if (strcmp(m->type, "error") != 0) return;
    ludport_close(c);
    if (next_port) ludport_connect(c, "127.0.0.1", next_port);
}

static int listen_fd;
static unsigned short port;

/* A new connection that got its challenge. Returns the server's end of it. */
static int join(ludport_client *c) {
    int fd;
    if (ludport_connect(c, "127.0.0.1", port) != 0) return -1;
    fd = accept(listen_fd, NULL, NULL);
    send_frame(fd, "{\"t\":\"challenge\",\"nonce\":\"n\"}");
    return ludport_wait_challenge(c, 1000) == 0 ? fd : -1;
}

#define WELCOME "{\"t\":\"welcome\",\"v\":1,\"you\":\"p_a\",\"room\":\"R\",\"mode\":\"relay\",\"host\":\"\",\"players\":{},\"shared\":{}}"

int main(void) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    ludport_client c;
    char ticket[65], long_ticket[80];
    int server, i, r;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001UL);
    CHECK(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(listen_fd, 4) == 0);
    CHECK(getsockname(listen_fd, (struct sockaddr *)&addr, &len) == 0);
    port = ntohs(addr.sin_port);

    /* A game that doesn't ask says nothing about it, and isn't told anything either. */
    CHECK((server = join(&c)) >= 0);
    CHECK(ludport_register(&c, "pk", "A", NULL) == 0);
    CHECK(!strstr(next_frame(server), "wait"));
    CHECK(ludport_take_seat(&c) == -1);
    ludport_close(&c);
    close(server);

    /* Waiting: the place, then the turn, then the welcome. */
    CHECK((server = join(&c)) >= 0);
    ludport_wait_in_line(&c, NULL);
    CHECK(ludport_register(&c, "pk", "A", "ROOM") == 0);
    CHECK(strstr(next_frame(server), "\"wait\":true"));
    CHECK(ludport_line_place(&c) == 0);
    send_frame(server, "{\"t\":\"waiting\",\"place\":12,\"ticket\":\"abc.1.X-_y\"}");
    CHECK(pump(&c) >= 0 && strcmp(seen, "waiting ") == 0);
    CHECK(ludport_line_place(&c) == 12 && !ludport_is_my_turn(&c));
    CHECK(strcmp(ludport_line_ticket(&c), "abc.1.X-_y") == 0);
    CHECK(ludport_take_seat(&c) == -1); /* not yet */
    send_frame(server, "{\"t\":\"turn\",\"seconds\":15}");
    CHECK(pump(&c) >= 0 && strcmp(seen, "turn ") == 0);
    CHECK(ludport_line_place(&c) == 0 && ludport_is_my_turn(&c));
    CHECK(ludport_take_seat(&c) == 0);
    CHECK(strcmp(next_frame(server), "{\"t\":\"take\"}") == 0);
    CHECK(ludport_take_seat(&c) == -1); /* once */
    send_frame(server, WELCOME);
    CHECK(pump(&c) >= 0 && strcmp(seen, "welcome ") == 0);
    CHECK(ludport_line_ticket(&c)[0] == '\0' && !ludport_is_my_turn(&c));
    /* What other players send doesn't put this one in line. */
    send_frame(server, "{\"t\":\"msg\",\"from\":\"p_b\",\"type\":\"waiting\",\"data\":{\"place\":3}}");
    CHECK(pump(&c) >= 0 && ludport_line_place(&c) == 0);
    ludport_close(&c);
    close(server);

    /* Sent to another server: the ticket goes along. A lost connection keeps it, too. */
    CHECK((server = join(&c)) >= 0);
    ludport_wait_in_line(&c, NULL);
    CHECK(ludport_register(&c, "pk", "A", NULL) == 0);
    next_frame(server);
    send_frame(server, "{\"t\":\"waiting\",\"place\":1,\"ticket\":\"abc.2.Z\"}");
    send_frame(server, "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true,"
                       "\"route\":{\"host\":\"h\",\"plaintextPort\":1}}");
    close(server);
    pump(&c);
    CHECK(ludport_line_place(&c) == 0);
    strcpy(ticket, ludport_line_ticket(&c));
    CHECK(strcmp(ticket, "abc.2.Z") == 0);
    ludport_close(&c);
    CHECK((server = join(&c)) >= 0);
    ludport_wait_in_line(&c, ticket);
    CHECK(ludport_register(&c, "pk", "A", NULL) == 0);
    CHECK(strstr(next_frame(server), "\"wait\":\"abc.2.Z\""));

    /* Too late, or full without a line: the place is gone. */
    send_frame(server, "{\"t\":\"turn\",\"seconds\":15}");
    send_frame(server, "{\"t\":\"error\",\"code\":\"TURN_MISSED\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true}");
    CHECK(pump(&c) >= 0 && strcmp(seen, "turn error ") == 0);
    CHECK(!ludport_is_my_turn(&c) && ludport_line_ticket(&c)[0] == '\0');
    close(server);
    ludport_close(&c);

    /* Leaving gives the place up at once. A ticket that can't be one is left out. */
    CHECK((server = join(&c)) >= 0);
    memset(long_ticket, 'x', sizeof(long_ticket) - 1);
    long_ticket[sizeof(long_ticket) - 1] = '\0';
    ludport_wait_in_line(&c, long_ticket);
    CHECK(ludport_register(&c, "pk", "A", NULL) == 0);
    CHECK(strstr(next_frame(server), "\"wait\":true"));
    ludport_leave(&c);
    CHECK(strcmp(next_frame(server), "{\"t\":\"leave\"}") == 0);
    close(server);

    /* The callback opens the next connection. What was still unread belonged to the old one, and the new one works. The
     * second time it only closes. */
    for (i = 0; i < 2; i++) {
        struct timeval wait = {0, 100000};
        CHECK((server = join(&c)) >= 0);
        next_port = i == 0 ? port : 0;
        send_frame(server, "{\"t\":\"error\",\"code\":\"ROOM_ON_OTHER_SERVER\",\"message\":\"m\",\"fix\":\"f\",\"fatal\":true}");
        send_frame(server, "{\"t\":\"left\",\"player\":\"p_b\",\"host\":\"\"}");
        select(0, NULL, NULL, NULL, &wait); /* so that both are read at once */
        seen[0] = '\0';
        r = ludport_poll(&c, on_message_reconnect, &c, 1000);
        CHECK(strcmp(seen, "error ") == 0);
        close(server);
        if (i == 1) {
            CHECK(r == -1 && c.fd == -1);
            break;
        }
        CHECK(r >= 0 && c.fd >= 0);
        server = accept(listen_fd, NULL, NULL);
        send_frame(server, "{\"t\":\"challenge\",\"nonce\":\"n2\"}");
        CHECK(ludport_wait_challenge(&c, 1000) == 0 && ludport_register(&c, "pk", "A", NULL) == 0);
        CHECK(strstr(next_frame(server), "\"publicKey\":\"pk\""));
        send_frame(server, WELCOME);
        CHECK(pump(&c) >= 0 && strcmp(seen, "welcome ") == 0);
        ludport_close(&c);
        close(server);
    }
    close(listen_fd);
    CHECK(!ticket_shown); /* in none of the messages a game might log */

    printf("test_line: the place, the turn, taking the seat, and the same place on a new connection\n");
    return 0;
}

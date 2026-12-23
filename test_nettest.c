/* The test network and the meter, in front of a simulated session. Build with LUDPORT_NETTEST_SESSION_UPDATE=test_update
 * and LUDPORT_NETTEST_SESSION_RUN=test_run for ludport_nettest.c, see the Makefile. */
#define LUDPORT_NETTEST
#include "ludport_nettest.h"

#include "ludport_clock.h"
#include "ludport_sender.h"
#include "test_net.h"


#define FRAME 16
static ludport_ms rejoin_at;
static int rejoin, lose_calls;

/* Player 0 plays behind the test network; what the simulated session has for them arrives in here. */
int test_update(ludport_on_message cb, void *user) {
    sim.p[0].on_message = cb;
    sim.p[0].user = user;
    if (rejoin && ludport_ms_until(rejoin_at, sim.now) >= 0) {
        rejoin = 0;
        sim_join(&sim.p[0], 1);
    }
    sim_step(FRAME);
    return 0;
}
int test_run(void (*job)(void *), void (*done)(void *), void *user) {
    (void)done;
    (void)user;
    CHECK(job == ludport_session_lose);
    if (lose_calls++ % 2 == 0) return LUDPORT_SESSION_BUSY; /* the game's own job is running: it tries again */
    sim_drop(&sim.p[0], 1);
    rejoin = 1;
    rejoin_at = sim.now + 300;
    return LUDPORT_SESSION_OK;
}

static const ludport_net *net;
static struct {
    int count, order_errors, welcomes, last, bytes_ok;
    ludport_ms last_at, first_after_stall;
    int least, most; /* ms on the way */
    int in_stall, last_number;
    long pong_n, pong_ms;
} got;
static ludport_clock *with_clock;
static ludport_sender *with_sender;

static void on_message(const ludport_message *m, void *user) {
    long n, at, sent, back;
    (void)user;
    got.count++;
    CHECK(net->state(net->user) == LUDPORT_SESSION_ONLINE || strcmp(m->type, "welcome") != 0);
    if (strcmp(m->type, "welcome") == 0) got.welcomes++;
    if (with_clock) ludport_clock_on_message(with_clock, m, sim_clock(&sim.p[0]));
    if (with_sender) ludport_sender_on_message(with_sender, m, sim_clock(&sim.p[0]));
    if (strcmp(m->type, "pong") == 0 && ludport_as_int(ludport_get(m->data, "n"), &got.pong_n) == 0 &&
        ludport_as_int(ludport_get(m->data, "sent"), &sent) == 0 && ludport_as_int(ludport_get(m->data, "got"), &back) == 0)
        got.pong_ms = (long)(((uint32_t)back - (uint32_t)sent) & 0x7fffffffu);
    if (strcmp(m->type, "msg") != 0 || strcmp(m->name, "n") != 0) return;
    if (ludport_as_int(ludport_get(m->data, "n"), &n) != 0 || ludport_as_int(ludport_get(m->data, "at"), &at) != 0) return;
    if (n != got.last + 1) got.order_errors++;
    got.last = (int)n;
    {
        int way = (int)ludport_ms_until((ludport_ms)at, sim.now);
        if (way < got.least) got.least = way;
        if (way > got.most) got.most = way;
    }
}

static int frame(void) { return ludport_nettest_update(on_message, NULL, sim.now + FRAME); }

static void say(const ludport_net *from, int n, int padding) {
    static unsigned char buf[2100];
    static char text[2000];
    ludport_values v;
    memset(text, 'x', sizeof(text));
    text[padding] = '\0';
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "n", n);
    ludport_put_int(&v, "at", (long)(int32_t)sim.now);
    if (padding) ludport_put_text(&v, "text", text);
    CHECK(ludport_net_event(from, "n", &v) == LUDPORT_SESSION_OK);
}

/* What player 1 hears from player 0. */
static struct {
    int count, last, order_errors, least, most, raw;
} far;
static void on_far(const ludport_message *m, void *user) {
    long n, at;
    (void)user;
    if (strcmp(m->type, "msg") == 0 && strcmp(m->name, "raw") == 0) {
        const void *bytes;
        size_t size;
        far.raw += ludport_as_bytes(m->data, &bytes, &size) == 0 && size == 5 && memcmp(bytes, "\1\2\0\3\4", 5) == 0;
    }
    if (strcmp(m->type, "msg") != 0 || ludport_as_int(ludport_get(m->data, "n"), &n) != 0 || ludport_as_int(ludport_get(m->data, "at"), &at) != 0)
        return;
    far.count++;
    if (n <= far.last) far.order_errors++;
    far.last = (int)n;
    {
        int way = (int)ludport_ms_until((ludport_ms)at, sim.now);
        if (way < far.least) far.least = way;
        if (way > far.most) far.most = way;
    }
}

static void set_up(int delay, int uneven, int stall_every_s, int stall_ms, int drop_every_s) {
    ludport_nettest_conditions c;
    sim_start(0, 0, 0, 0);
    sim.max_messages = 1000;
    sim.max_bytes = 1000000;
    memset(&got, 0, sizeof(got));
    memset(&far, 0, sizeof(far));
    got.least = far.least = 1000000;
    with_clock = NULL;
    with_sender = NULL;
    rejoin = 0;
    net = ludport_nettest_net(&sim.p[0].net);
    net->stop(net->user);
    frame();
    c.delay_ms = delay;
    c.uneven_ms = uneven;
    c.stall_every_s = stall_every_s;
    c.stall_ms = stall_ms;
    c.drop_every_s = drop_every_s;
    ludport_nettest_set(&c);
    memset(&got, 0, sizeof(got));
    got.least = 1000000;
    sim.p[1].on_message = on_far;
    sim_join(&sim.p[1], 0);
    sim_join(&sim.p[0], 0);
}

static void good_network(void) {
    int i;
    ludport_values v;
    unsigned char buf[2000];
    static char text[1990];
    set_up(0, 0, 0, 0, 0);
    frame();
    frame();
    CHECK(got.welcomes == 1 && net->state(net->user) == LUDPORT_SESSION_ONLINE);
    for (i = 1; i <= 500; i++) {
        say(net, i, 0);
        say(&sim.p[1].net, i, 0);
        frame();
    }
    frame();
    CHECK(got.last == 500 && got.order_errors == 0 && got.most <= 2 * FRAME);
    CHECK(far.last == 500 && far.order_errors == 0 && far.most <= 2 * FRAME);
    /* The answers are the session's own. */
    CHECK(net->set_me(net->user, NULL) == LUDPORT_SESSION_BAD_OPTIONS);
    ludport_values_start(&v, buf, 8);
    ludport_put_text(&v, "much", "too long for it");
    CHECK(net->set_me(net->user, &v) == LUDPORT_SESSION_TOO_BIG);
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "x", 5);
    CHECK(net->set_me(net->user, &v) == LUDPORT_SESSION_OK && net->set_shared(net->user, &v) == LUDPORT_SESSION_OK);
    CHECK(net->set_shared_now(net->user, &v) == LUDPORT_SESSION_OK);
    CHECK(ludport_net_event_bytes(net, "raw", "\1\2\0\3\4", 5) == LUDPORT_SESSION_OK);
    CHECK(ludport_net_event(net, "nothing", NULL) == LUDPORT_SESSION_OK);
    memset(text, 'x', sizeof(text) - 1);
    ludport_nettest_set(&(ludport_nettest_conditions){100, 0, 0, 0, 0}); /* and the same while they wait */
    CHECK(net->set_me(net->user, NULL) == LUDPORT_SESSION_BAD_OPTIONS);
    CHECK(ludport_net_event_bytes(net, "raw", text, 2048) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_net_event(net, "a name that is much longer than the sixty-four letters it may have at most", NULL) == LUDPORT_SESSION_TOO_BIG);
    CHECK(ludport_net_event_bytes(net, "raw", "\1\2\0\3\4", 5) == LUDPORT_SESSION_OK);
    ludport_values_start(&v, buf, sizeof(buf));
    ludport_put_int(&v, "x", 6);
    CHECK(net->set_me(net->user, &v) == LUDPORT_SESSION_OK && net->set_shared(net->user, &v) == LUDPORT_SESSION_OK);
    buf[2] = 0x77; /* the game's buffer is its own again */
    for (i = 0; i < 20; i++) frame();
    CHECK(far.raw == 2);
    CHECK(strcmp(state_get(&sim.p[0].me, "x"), "6") == 0 && strcmp(state_get(&sim.shared, "x"), "6") == 0);
}

static void delays(void) {
    ludport_meter m;
    int i;
    set_up(160, 80, 0, 0, 0);
    for (i = 0; i < 20; i++) frame();
    CHECK(got.welcomes == 1);
    CHECK(net->ping(net->user, 7) == LUDPORT_SESSION_OK);
    for (i = 1; i <= 1000; i++) {
        say(net, i, 0);
        say(&sim.p[1].net, i, 0);
        frame();
        if (got.pong_n == 7) {
            CHECK(got.pong_ms >= 160 && got.pong_ms <= 240 + 3 * FRAME);
            got.pong_n = 0;
        }
    }
    CHECK(got.order_errors == 0 && far.order_errors == 0);
    CHECK(got.pong_ms >= 160);
    printf("  160 ms and up to 80 more: %d to %d ms on the way in, %d to %d on the way out\n", got.least, got.most, far.least, far.most);
    CHECK(got.least >= 80 && got.least < 100 && got.most > 110 && got.most <= 120 + 2 * FRAME);
    CHECK(far.least >= 80 && far.least < 100 && far.most > 110 && far.most <= 120 + 2 * FRAME);
    CHECK(ludport_nettest_meter(&m) == 1);
    printf("  meter: %.2f KB/s and %.1f messages/s out, %.2f and %.1f in, ping %d, limit %d KB/s\n", (double)m.sent_kbs, (double)m.messages_out,
           (double)m.received_kbs, (double)m.messages_in, m.ping_ms, m.limit_kbs);
    CHECK(m.messages_out > 60 && m.messages_out < 66 && m.messages_in > 60 && m.messages_in < 66);
    CHECK(m.ping_ms >= 160 && m.ping_ms <= 240 + 3 * FRAME && m.limit_kbs == 976);
    CHECK(m.received_kbs > 2.0f && m.received_kbs < 5.0f);
    CHECK(m.sent_kbs > 0.8f && m.sent_kbs < 2.0f);
}

static void stalls(void) {
    int i, quiet = 0, longest = 0, before, in_one_frame = 0;
    set_up(40, 20, 5, 1500, 0);
    for (i = 0; i < 10; i++) frame();
    for (i = 1; i <= 2000; i++) { /* 32 s */
        say(&sim.p[1].net, i, 0);
        if (i % 4 == 0) say(net, i, 0);
        before = got.last;
        frame();
        if (got.last - before > in_one_frame) in_one_frame = got.last - before;
        quiet = got.last == before ? quiet + FRAME : 0;
        if (quiet > longest) longest = quiet;
    }
    printf("  a stall of 1500 ms: nothing for %d ms, then %d messages in one frame\n", longest, in_one_frame);
    CHECK(longest >= 1450 && longest <= 1600 && in_one_frame > 80);
    CHECK(got.order_errors == 0 && far.order_errors == 0 && far.most >= 1450);
    ludport_nettest_set(NULL);
    for (i = 0; i < 100; i++) frame();
    CHECK(got.last == 2000 && far.last == 2000 && far.count == 500); /* none was lost */
}

static void too_much(void) {
    int i, sent = 0, r = 0;
    set_up(0, 0, 100, 99000, 0); /* it hangs from 1 to 100 s */
    for (i = 0; i < 80; i++) frame();
    got.last = 0;
    for (i = 1; i <= 60; i++) {
        say(&sim.p[1].net, i, 1500);
        frame();
    }
    CHECK(got.last > 20 && got.last < 45 && got.order_errors == 0); /* 32 KB stay behind, the others came early */
    for (i = 0; i < 100 && r == 0; i++) {
        r = ludport_net_event_bytes(net, "raw", "12345678901234567890123456789012345678901234567890", 50);
        if (r == 0) sent++;
        if (i == 0) CHECK(net->state(net->user) == LUDPORT_SESSION_ONLINE);
        if (i == 50) i = 0;
    }
    CHECK(r == LUDPORT_SESSION_QUEUE_FULL && sent > 300);
    ludport_nettest_set(NULL);
    for (i = 0; i < 6200; i++) frame();
    CHECK(got.last == 60 && got.order_errors == 0);
}

static void drops(void) {
    int i, n = 0, offline = 0, lost_before;
    set_up(100, 40, 0, 0, 0);
    for (i = 0; i < 20; i++) frame();
    for (i = 1; i <= 40; i++) {
        say(&sim.p[1].net, ++n, 0);
        say(net, n, 0);
        frame();
    }
    lost_before = got.last;
    CHECK(lost_before < 40);
    ludport_nettest_drop_now();
    frame();
    frame();
    CHECK(net->state(net->user) == LUDPORT_SESSION_RECONNECTING);
    for (i = 0; i < 100 && net->state(net->user) != LUDPORT_SESSION_ONLINE; i++) {
        CHECK(got.welcomes == 1);
        offline += FRAME;
        frame();
    }
    printf("  a dropped connection: away for %d ms\n", offline);
    CHECK(offline >= 300 && offline < 500 && got.welcomes == 2 && got.last < 40); /* what was on its way is gone */
    CHECK(far.last < 40);
    set_up(100, 40, 0, 0, 3);
    for (i = 0; i < 1000; i++) frame(); /* 16 s: at 3, 6, 9, 12 and 15 */
    CHECK(got.welcomes >= 5 && got.welcomes <= 6);
}

/* The real helpers behind it: the clock stays right, and the sender's last values arrive whatever happens. */
static void with_helpers(void) {
    static ludport_send_value values[2];
    int round, i, worst = 0;
    for (round = 0; round < 60; round++) {
        ludport_sender sender;
        ludport_clock clock;
        int x, y;
        char want[24];
        set_up((int)(net_random() % 200), (int)(net_random() % 100), round % 3 == 0 ? 7 : 0, 1200, round % 4 == 0 ? 6 : 0);
        sim.max_messages = 30;
        sim.max_bytes = 16384;
        ludport_sender_init(&sender, net, values, 2);
        ludport_clock_init(&clock, net);
        x = ludport_sender_number(&sender, "x", 0, LUDPORT_SEND_NORMAL);
        y = ludport_sender_number(&sender, "hp", 0, LUDPORT_SEND_FIRST);
        with_clock = &clock;
        with_sender = &sender;
        for (i = 0; i < 1500; i++) {
            ludport_ms now;
            if (i < 1200) ludport_sender_set_int(&sender, x, i);
            if (i % 100 == 0) ludport_sender_set_int(&sender, y, i);
            frame();
            now = sim_clock(&sim.p[0]);
            ludport_clock_update(&clock, now);
            ludport_sender_update(&sender, now);
            if (i > 400 && ludport_clock_ready(&clock)) {
                int off = (int)ludport_ms_until(sim.now - sim.opened, ludport_clock_time(&clock, now));
                if (off < 0) off = -off;
                if (off > worst) worst = off;
            }
        }
        snprintf(want, sizeof(want), "%d", 1199);
        CHECK(state_get(&sim.p[0].me, "x") && strcmp(state_get(&sim.p[0].me, "x"), want) == 0);
        CHECK(strcmp(state_get(&sim.p[0].me, "hp"), "1400") == 0);
        CHECK(sim.p[0].refused == 0);
        CHECK(ludport_clock_ready(&clock));
    }
    printf("  60 games with the clock and the sender: the clock at most %d ms off, nothing refused, last values right\n", worst);
    CHECK(worst <= 60);
}

int main(void) {
    good_network();
    delays();
    stalls();
    too_much();
    drops();
    with_helpers();
    if (failures) return 1;
    printf("test_nettest passed\n");
    return 0;
}

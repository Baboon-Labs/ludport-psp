/* A release build: without LUDPORT_NETTEST the test network must leave nothing behind. The Makefile looks inside. */
#include "ludport_nettest.h"

int release_frame(ludport_on_message cb, ludport_ms now);
int release_frame(ludport_on_message cb, ludport_ms now) {
    const ludport_net *net = ludport_nettest_net(ludport_net_session());
    ludport_nettest_conditions bad = {80, 60, 20, 1500, 0};
    ludport_meter m;
    ludport_nettest_set(&bad);
    if (now == 5) ludport_nettest_drop_now();
    if (ludport_nettest_meter(&m)) return m.ping_ms;
    return ludport_nettest_update(cb, NULL, now) + net->state(net->user);
}

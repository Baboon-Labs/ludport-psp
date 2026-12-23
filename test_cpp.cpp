// A C++ game that uses the library: it must compile and link as C++, so every public header needs extern "C".
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "ludport_client.h"
#include "ludport_ahead.h"
#include "ludport_clock.h"
#include "ludport_data.h"
#include "ludport_helpers.h"
#include "ludport_json.h"
#include "ludport_map.h"
#include "ludport_pack.h"
#include "ludport_psp.h"
#include "ludport_roots.h"
#include "ludport_secure.h"
#include "ludport_sender.h"
#include "ludport_session.h"
#include "ludport_smooth.h"
#include "ludport_store.h"
#include "ludport_transport.h"
#include "ludport_values.h"
#define LUDPORT_NETTEST
#include "ludport_lobby.h"
#include "ludport_nettest.h"
#include "ludport_room.h"
#include "ludport_turns.h"

static void on_message(const ludport_message *, void *) {}

int main() {
    // Every helper links.
    static ludport_room room;
    static ludport_lobby lobby;
    static ludport_turns turns;
    ludport_meter meter;
    ludport_session_options o;
    ludport_send_value values[1];
    static ludport_sender sender;
    ludport_packer p;
    ludport_unpacker u;
    unsigned char packed[16], buffer[32];
    ludport_values v;
    long seven = 0;

    ludport_session_options_init(&o);
    bool ok = ludport_session_start(&o) == LUDPORT_SESSION_BAD_OPTIONS && ludport_session_update(on_message, nullptr) == 0;
    ludport_sender_init(&sender, ludport_net_session(), values, 1);
    ok = ok && ludport_sender_number(&sender, "x", 0, LUDPORT_SEND_NORMAL) == 0;
    ludport_sender_set(&sender, 0, 1.0f);
    ludport_sender_update(&sender, ludport_now());
    ok = ok && ludport_net_event(ludport_net_session(), "e", nullptr) == LUDPORT_SESSION_NOT_ONLINE;
    ludport_pack_start(&p, packed, sizeof(packed), 1);
    ludport_pack_int(&p, 5, 0, 10);
    ludport_values_start(&v, buffer, sizeof(buffer));
    ludport_put_int(&v, "a", 7);
    ludport_put_bytes(&v, "b", packed, static_cast<size_t>(ludport_pack_end(&p)));
    ok = ok && ludport_as_int(ludport_get(ludport_values_read(&v), "a"), &seven) == 0 && seven == 7;
    ok = ok && ludport_unpack_start(&u, ludport_get(ludport_values_read(&v), "b"), 1) == LUDPORT_UNPACK_OK && ludport_unpack_int(&u, 0, 10) == 5;
    static ludport_smooth smooth;
    float at[1] = {3.0f};
    ludport_smooth_init(&smooth, 1, 0);
    ludport_smooth_add(&smooth, at, ludport_now());
    ok = ok && ludport_smooth_read(&smooth, ludport_now(), at) == LUDPORT_SMOOTH_RESTING && at[0] == 3.0f;
    static ludport_clock room_clock;
    ludport_clock_init(&room_clock, ludport_net_session());
    ludport_clock_update(&room_clock, ludport_now());
    ok = ok && !ludport_clock_ready(&room_clock) && ludport_session_ping(1) == LUDPORT_SESSION_NOT_ONLINE;
    static ludport_map map;
    static ludport_map_area map_areas[1];
    ludport_map_init(&map, ludport_net_session(), map_areas, 1);
    ok = ok && ludport_map_get(&map, 0, 0, 0) == 0 && ludport_map_find(&map, 0, 0) == NULL;
    static ludport_ahead ahead;
    ludport_ahead_init(&ahead, &room_clock, 1, 0);
    ludport_ahead_add(&ahead, at, ludport_values_read(&v), ludport_now());
    ok = ok && ludport_ahead_read(&ahead, ludport_now(), at) == 1 && at[0] == 3.0f;
    ludport_room_init(&room, 1);
    ludport_lobby_init(&lobby, &room, &room_clock, ludport_net_session());
    ludport_lobby_update(&lobby, ludport_now());
    ludport_turns_init(&turns, &room, &room_clock, ludport_net_session());
    ludport_turns_update(&turns, ludport_now());
    ludport_nettest_net(ludport_net_session());
    ludport_nettest_set(nullptr);
    ok = ok && ludport_nettest_update(on_message, nullptr, ludport_now()) == 0 && ludport_nettest_meter(&meter) == 1 && meter.ping_ms == -1;
    ok = ok && std::strcmp(ludport_session_problem(), "") == 0;
    std::puts(ok ? "test_cpp passed" : "test_cpp FAILED");
    return ok ? 0 : 1;
}

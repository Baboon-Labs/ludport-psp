# Ludport C client: host build (Linux, macOS). For the PSP library use Makefile.psp or CMake (see README.md).
#   make          library (build/libludport.a) and the host demo (build/ludport_demo)
#   make test     host tests (JSON reader, values and messages, guest safety, keepalive, held seat, waiting line, session, helpers, C++)
CC ?= cc
CFLAGS ?= -std=c99 -D_POSIX_C_SOURCE=200112L -Wall -Wextra -Werror -O2
AR ?= ar
CXX ?= c++
BUILD := build
SRC := ludport_client.c ludport_json.c ludport_values.c ludport_session.c \
  ludport_helpers.c ludport_sender.c ludport_pack.c ludport_smooth.c ludport_clock.c ludport_ahead.c ludport_room.c ludport_lobby.c ludport_turns.c ludport_map.c ludport_nettest.c
HEADERS := ludport_client.h ludport_json.h ludport_transport.h ludport_values.h ludport_session.h ludport_secure.h ludport_psp.h \
  ludport_helpers.h ludport_sender.h ludport_pack.h ludport_smooth.h ludport_clock.h ludport_ahead.h ludport_room.h ludport_lobby.h ludport_turns.h ludport_map.h ludport_nettest.h

all: $(BUILD)/libludport.a $(BUILD)/ludport_demo

$(BUILD)/%.o: %.c $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/libludport.a: $(SRC:%.c=$(BUILD)/%.o)
	$(AR) rcs $@ $^

$(BUILD)/ludport_demo: demo.c $(BUILD)/libludport.a
	$(CC) $(CFLAGS) -o $@ demo.c $(BUILD)/libludport.a -lm -lpthread

$(BUILD)/test_json: test_json.c ludport_json.c ludport_json.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ test_json.c ludport_json.c

$(BUILD)/test_values: test_values.c ludport_values.c ludport_client.c $(HEADERS) test_text.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ test_values.c ludport_values.c ludport_client.c -lm

$(BUILD)/test_guest: test_guest.c test_text.h $(BUILD)/libludport.a
	$(CC) $(CFLAGS) -o $@ test_guest.c $(BUILD)/libludport.a -lpthread

# Built from the sources with a 300 ms keepalive so the test takes about two seconds.
$(BUILD)/test_keepalive: test_keepalive.c test_text.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DLUDPORT_KEEPALIVE_MS=300 -o $@ test_keepalive.c $(SRC) -lpthread

# Built from the sources with short times, a small receive ring and fake Wi-Fi functions; the four parts run side by side, in about ten seconds.
SESSION_TEST_FLAGS := -DLUDPORT_SESSION_FAKE_WIFI -DLUDPORT_SESSION_IN_BYTES=2048 -DLUDPORT_SESSION_PING_AFTER_MS=300 \
  -DLUDPORT_SESSION_LOST_AFTER_MS=1000 -DLUDPORT_SESSION_CONNECT_MS=600 -DLUDPORT_SESSION_ANSWER_MS=500 \
  -DLUDPORT_SESSION_RETRY_MS=60 -DLUDPORT_SESSION_RETRY_MAX_MS=200 -DLUDPORT_SESSION_STABLE_MS=200 \
  -DLUDPORT_SESSION_WIFI_AGAIN_MS=60 -DLUDPORT_SESSION_WIFI_TRY_MS=200
$(BUILD)/test_session: test_session.c test_text.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(SESSION_TEST_FLAGS) $(SESSION_TEST_EXTRA) -o $@ test_session.c $(SRC) -lpthread

# Short times for the pings of a held seat, for the same reason.
$(BUILD)/test_hold: test_hold.c test_text.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DLUDPORT_HOLD_PING_MS=200 -DLUDPORT_HOLD_DEAD_MS=300 -o $@ test_hold.c $(SRC)

# The optional helpers, with HELPER_TEST_EXTRA for the checkers: make test HELPER_TEST_EXTRA=-fsanitize=address,undefined
$(BUILD)/test_pack: test_pack.c $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_pack.c $(SRC) -lm -lpthread

$(BUILD)/test_sender: test_sender.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_sender.c $(SRC) -lm -lpthread

$(BUILD)/test_smooth: test_smooth.c $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_smooth.c $(SRC) -lm -lpthread

$(BUILD)/test_clock: test_clock.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_clock.c $(SRC) -lm -lpthread

$(BUILD)/test_ahead: test_ahead.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_ahead.c $(SRC) -lm -lpthread

$(BUILD)/test_lobby: test_lobby.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_lobby.c $(SRC) -lm -lpthread

$(BUILD)/test_turns: test_turns.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_turns.c $(SRC) -lm -lpthread

$(BUILD)/test_map: test_map.c $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -o $@ test_map.c $(SRC) -lm -lpthread

$(BUILD)/test_nettest: test_nettest.c test_net.h $(SRC) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HELPER_TEST_EXTRA) -DLUDPORT_NETTEST_SESSION_UPDATE=test_update -DLUDPORT_NETTEST_SESSION_RUN=test_run \
	  -include test_nettest.h -o $@ test_nettest.c $(SRC) -lm -lpthread

# Nothing of the test network may be in a release build.
$(BUILD)/test_release.o: test_release.c $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ test_release.c
	! nm $@ | grep -i "nettest\|meter"

# A C++ game must compile against every header, and link, in old and new C++.
$(BUILD)/test_cpp: test_cpp.cpp $(BUILD)/libludport.a $(wildcard *.h)
	$(CXX) -std=c++20 -Wall -Wextra -Werror -fsyntax-only test_cpp.cpp
	$(CXX) -std=c++11 -Wall -Wextra -Werror -o $@ test_cpp.cpp $(BUILD)/libludport.a -lpthread

$(BUILD)/test_line: test_line.c test_text.h $(BUILD)/libludport.a
	$(CC) $(CFLAGS) -o $@ test_line.c $(BUILD)/libludport.a

test: $(BUILD)/test_release.o $(BUILD)/test_nettest $(BUILD)/test_pack $(BUILD)/test_sender $(BUILD)/test_smooth $(BUILD)/test_clock $(BUILD)/test_ahead $(BUILD)/test_lobby $(BUILD)/test_turns $(BUILD)/test_map $(BUILD)/test_cpp $(BUILD)/test_json $(BUILD)/test_values $(BUILD)/test_guest $(BUILD)/test_keepalive $(BUILD)/test_hold $(BUILD)/test_line $(BUILD)/test_session
	./$(BUILD)/test_json
	./$(BUILD)/test_pack
	./$(BUILD)/test_sender
	./$(BUILD)/test_smooth
	./$(BUILD)/test_clock
	./$(BUILD)/test_ahead
	./$(BUILD)/test_lobby
	./$(BUILD)/test_turns
	./$(BUILD)/test_map
	./$(BUILD)/test_nettest
	./$(BUILD)/test_cpp
	./$(BUILD)/test_values
	./$(BUILD)/test_guest
	./$(BUILD)/test_keepalive
	./$(BUILD)/test_hold
	./$(BUILD)/test_line
	@for part in 1 2 3 4; do ./$(BUILD)/test_session $$part > $(BUILD)/test_session-$$part.log 2>&1 & pids="$$pids $$!"; done; \
	  bad=0; for pid in $$pids; do wait $$pid || bad=1; done; cat $(BUILD)/test_session-?.log; exit $$bad

clean:
	rm -rf $(BUILD)

.PHONY: all test clean

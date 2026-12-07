CC = gcc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L
CFLAGS = -Wall -Wextra -Wpedantic -std=c11
PYTHON ?= python3

TARGETS = server client
TEST_TARGETS = tests/test_protocol tests/test_auction_state tests/test_server_integration tests/test_timer tests/test_server_timer tests/test_logger tests/test_connection_io

.PHONY: all clean test test-g9

all: $(TARGETS)

server: server.c connection_io.c connection_io.h protocol.c protocol.h common.h auction_state.c auction_state.h auction.c auction.h logger.c logger.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ server.c connection_io.c protocol.c auction_state.c auction.c logger.c

client: client.c protocol.c protocol.h common.h auction_state.h logger.c logger.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ client.c protocol.c logger.c

tests/test_protocol: tests/test_protocol.c protocol.c protocol.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_protocol.c protocol.c

tests/test_auction_state: tests/test_auction_state.c auction_state.c auction_state.h auction.c auction.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_auction_state.c auction_state.c auction.c

tests/test_server_integration: tests/test_server_integration.c protocol.c protocol.h auction_state.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_server_integration.c protocol.c

tests/test_timer: tests/test_timer.c auction.c auction.h auction_state.c auction_state.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_timer.c auction.c auction_state.c

tests/test_server_timer: tests/test_server_timer.c protocol.c protocol.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_server_timer.c protocol.c

tests/test_logger: tests/test_logger.c logger.c logger.h protocol.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_logger.c logger.c

tests/test_connection_io: tests/test_connection_io.c connection_io.c connection_io.h protocol.c protocol.h auction_state.h common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_connection_io.c connection_io.c protocol.c

test: server $(TEST_TARGETS)
	./tests/test_protocol
	./tests/test_auction_state
	./tests/test_server_integration
	./tests/test_timer
	./tests/test_server_timer
	./tests/test_logger
	./tests/test_connection_io
	$(PYTHON) -B tests/test_server_poll.py

test-g9: server tests/test_connection_io
	./tests/test_connection_io
	$(PYTHON) -B tests/test_server_poll.py

clean:
	$(RM) $(TARGETS) $(TEST_TARGETS)

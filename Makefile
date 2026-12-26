CC = gcc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L -Iinclude
CFLAGS = -Wall -Wextra -Wpedantic -std=c11

TARGETS = server client tools/bid_race_demo
SHARED_SOURCES = src/shared/protocol.c src/shared/auction_state.c src/shared/auction.c src/shared/logger.c
TEST_TARGETS = tests/test_protocol tests/test_auction_state tests/test_server_integration tests/test_timer tests/test_server_timer tests/test_logger

.PHONY: all clean test

all: $(TARGETS)

server: src/server/server.c src/server/server_core.c src/server/server_auction.c src/server/server_transport.c src/server/server_internal.h $(SHARED_SOURCES) include/protocol.h include/common.h include/auction_state.h include/auction.h include/logger.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/server/server.c src/server/server_core.c src/server/server_auction.c src/server/server_transport.c $(SHARED_SOURCES)

client: src/client/client.c src/client/client_session.c src/client/client_display.c src/client/client_internal.h src/shared/protocol.c src/shared/logger.c include/protocol.h include/common.h include/auction_state.h include/logger.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ src/client/client.c src/client/client_session.c src/client/client_display.c src/shared/protocol.c src/shared/logger.c

tools/bid_race_demo: tools/bid_race_demo.c src/shared/protocol.c include/protocol.h include/common.h include/auction_state.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread -o $@ tools/bid_race_demo.c src/shared/protocol.c

tests/test_protocol: tests/test_protocol.c src/shared/protocol.c include/protocol.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_protocol.c src/shared/protocol.c

tests/test_auction_state: tests/test_auction_state.c src/shared/auction_state.c src/shared/auction.c include/auction_state.h include/auction.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_auction_state.c src/shared/auction_state.c src/shared/auction.c

tests/test_server_integration: tests/test_server_integration.c src/shared/protocol.c include/protocol.h include/auction_state.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_server_integration.c src/shared/protocol.c

tests/test_timer: tests/test_timer.c src/shared/auction.c include/auction.h src/shared/auction_state.c include/auction_state.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_timer.c src/shared/auction.c src/shared/auction_state.c

tests/test_server_timer: tests/test_server_timer.c src/shared/protocol.c include/protocol.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_server_timer.c src/shared/protocol.c

tests/test_logger: tests/test_logger.c src/shared/logger.c include/logger.h include/protocol.h include/common.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/test_logger.c src/shared/logger.c

test: server $(TEST_TARGETS)
	./tests/test_protocol
	./tests/test_auction_state
	./tests/test_server_integration
	./tests/test_timer
	./tests/test_server_timer
	./tests/test_logger

clean:
	$(RM) $(TARGETS) $(TEST_TARGETS)

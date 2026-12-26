# Makefile for the standalone netplay unit tests.
#
# The netplay module is pure logic + an in-memory loopback transport, so the
# tests run anywhere with a C11 compiler - no emulator, no GPU, no real
# sockets. Timeouts are compile-time shortened so the suite stays fast.
#
#   make          -> build and run all tests
#   make test     -> same as default
#   make clean    -> remove build artifacts

CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -g -Wall -Wextra -Werror -I.. -I.

# Shorten real-time-dependent tunables for deterministic, fast tests.
TEST_DEFS := \
	-DNP_PEER_TIMEOUT_US=500000 \
	-DNP_JOIN_TIMEOUT_US=300000 \
	-DNP_WAIT_START_TIMEOUT_US=2000000 \
	-DNP_KEEPALIVE_INTERVAL_US=2000 \
	-DNP_SYNC_INTERVAL_US=2000 \
	-DNP_ANNOUNCE_INTERVAL_US=1000 \
	-DNP_DEGRADED_LOG_INTERVAL=100000

NP_SRC := ../netplay_proto.c ../netplay_session.c
LB_SRC := loopback_transport.c

TESTS := test_netplay_proto test_netplay_session test_netplay_loopback \
	 test_netplay_advanced

.PHONY: all test clean

all: test

test_netplay_proto: test_netplay_proto.c ../netplay_proto.c ../netplay_proto.h
	$(CC) $(CFLAGS) -o $@ test_netplay_proto.c ../netplay_proto.c

test_netplay_session: test_netplay_session.c $(NP_SRC) $(LB_SRC) \
		../netplay_session.h ../netplay_proto.h ../netplay_transport.h loopback_transport.h
	$(CC) $(CFLAGS) $(TEST_DEFS) -o $@ test_netplay_session.c $(NP_SRC) $(LB_SRC)

test_netplay_loopback: test_netplay_loopback.c $(NP_SRC) $(LB_SRC) \
		../netplay_session.h ../netplay_proto.h ../netplay_transport.h loopback_transport.h
	$(CC) $(CFLAGS) $(TEST_DEFS) -o $@ test_netplay_loopback.c $(NP_SRC) $(LB_SRC)

test_netplay_advanced: test_netplay_advanced.c $(NP_SRC) $(LB_SRC) \
		../netplay_session.h ../netplay_proto.h ../netplay_transport.h loopback_transport.h
	$(CC) $(CFLAGS) $(TEST_DEFS) -o $@ test_netplay_advanced.c $(NP_SRC) $(LB_SRC)

test: $(TESTS)
	@fail=0; \
	for t in $(TESTS); do \
		echo "--- running $$t ---"; \
		./$$t || fail=1; \
	done; \
	if [ $$fail -eq 0 ]; then echo "ALL NETPLAY TEST SUITES PASSED"; \
	else echo "NETPLAY TESTS FAILED"; exit 1; fi

clean:
	rm -f $(TESTS) *.o

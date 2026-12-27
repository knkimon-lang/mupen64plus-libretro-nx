# Makefile for the standalone viewport detection unit tests.
#
# These tests compile the pure-logic viewport subsystem without the emulator,
# the video plugin or a GPU, so they run anywhere a C11 compiler is available.
#
#   make          -> build and run the tests
#   make test     -> same as default
#   make clean    -> remove build artifacts

CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -g -Wall -Wextra -Werror -I..

VP_DIR := ..
SRC := \
	$(VP_DIR)/viewport_id.c \
	$(VP_DIR)/viewport_profiles.c \
	$(VP_DIR)/viewport_detect.c \
	$(VP_DIR)/viewport_api.c \
	$(VP_DIR)/netplay_viewport.c \
	$(VP_DIR)/viewport_isolation.c \
	$(VP_DIR)/viewport_identity.c

TESTS := test_viewport test_netplay_viewport test_viewport_isolation \
	 test_viewport_identity

.PHONY: all test clean

all: test

test_viewport: test_viewport.c $(SRC) $(VP_DIR)/viewport.h $(VP_DIR)/viewport_internal.h
	$(CC) $(CFLAGS) -o $@ test_viewport.c $(SRC)

test_netplay_viewport: test_netplay_viewport.c $(SRC) $(VP_DIR)/viewport.h $(VP_DIR)/netplay_viewport.h
	$(CC) $(CFLAGS) -o $@ test_netplay_viewport.c $(SRC)

test_viewport_isolation: test_viewport_isolation.c $(VP_DIR)/viewport_isolation.c $(VP_DIR)/viewport_isolation.h
	$(CC) $(CFLAGS) -o $@ test_viewport_isolation.c $(VP_DIR)/viewport_isolation.c

test_viewport_identity: test_viewport_identity.c $(VP_DIR)/viewport_identity.c $(VP_DIR)/viewport_identity.h $(VP_DIR)/viewport.h
	$(CC) $(CFLAGS) -o $@ test_viewport_identity.c $(VP_DIR)/viewport_identity.c

test: $(TESTS)
	@fail=0; \
	for t in $(TESTS); do \
		echo "--- running $$t ---"; \
		./$$t || fail=1; \
	done; \
	if [ $$fail -eq 0 ]; then echo "ALL VIEWPORT TEST SUITES PASSED"; \
	else echo "VIEWPORT TESTS FAILED"; exit 1; fi

clean:
	rm -f $(TESTS) *.o

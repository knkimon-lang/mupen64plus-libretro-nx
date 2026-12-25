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
	$(VP_DIR)/viewport_api.c

TEST_BIN := test_viewport
TEST_SRC := test_viewport.c

.PHONY: all test clean run

all: test

$(TEST_BIN): $(TEST_SRC) $(SRC) $(VP_DIR)/viewport.h $(VP_DIR)/viewport_internal.h
	$(CC) $(CFLAGS) -o $(TEST_BIN) $(TEST_SRC) $(SRC)

test: $(TEST_BIN)
	./$(TEST_BIN)

run: test

clean:
	rm -f $(TEST_BIN) *.o
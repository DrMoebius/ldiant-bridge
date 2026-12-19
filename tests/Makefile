# SPDX-License-Identifier: GPL-3.0-or-later
# Host unit tests for the ldi-bridge protocol core. No Zephyr SDK needed.

CC ?= cc
CFLAGS ?= -Wall -Wextra -O2 -std=c11 -I../src

SRC := ../src/ldi_live_data.c ../src/ldi_state.c ../src/csc_converter.c

test_ldi: test_main.c $(SRC) ../src/ldi_live_data.h ../src/ldi_state.h ../src/csc_converter.h
	$(CC) $(CFLAGS) -o $@ test_main.c $(SRC) -lm

test: test_ldi
	./test_ldi

clean:
	rm -f test_ldi

.PHONY: test clean

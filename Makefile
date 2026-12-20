CC ?= cc
cflags ?= -O2 -g
override cflags += -std=gnu11 -Wall -Wextra -Wpedantic -pthread
ldlibs = -lm -pthread

srcs = $(wildcard src/*.c)
objs = $(srcs:src/%.c=build/%.o)

recover: $(objs)
	$(CC) $(cflags) -o $@ $(objs) $(ldlibs)

build/%.o: src/%.c $(wildcard src/*.h)
	@mkdir -p build
	$(CC) $(cflags) -c $< -o $@

# address and undefined behavior sanitizers, slow but loud
debug:
	$(MAKE) clean
	$(MAKE) cflags="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" recover

clean:
	rm -rf build recover

.PHONY: debug clean

# helpers for the tests, parity builds with sanitizers on since it's cheap
tests/parity: tests/parity.c $(filter-out src/main.c,$(srcs)) $(wildcard src/*.h)
	$(CC) -std=gnu11 -O1 -g -fsanitize=address,undefined -o $@ tests/parity.c $(filter-out src/main.c,$(srcs)) -lm -pthread

# diffs the c helpers against legacy/recover.py on generated inputs
parity: tests/parity
	python3 tests/parity.py legacy/recover.py

# full run against the fake phone
e2e: recover
	tests/e2e.sh --usb --no-color --interval 0.2

test: parity e2e

.PHONY: parity e2e test

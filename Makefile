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

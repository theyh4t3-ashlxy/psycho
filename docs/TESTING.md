# testing

part of the [psycho docs](README.md). how the c port was checked, how to rerun it, and what the checks do not cover.

```bash
make test
```

runs the parity tests and then one full session against the fake phone. it needs `python3` and a compiler.

## parity against the python version

`tests/parity.c` is a small program that exposes the pure functions of the port on stdin. `tests/parity.py` imports [`legacy/recover.py`](../legacy/recover.py), generates inputs, feeds the same ones to both, and diffs the answers.

```bash
make parity
```

about 1,150 cases per run, with a fixed seed. the pieces compared are scale inference, resolution labels, the lookup table decode and interpolation, the weighted slope fit, fingerprint and thermal service parsing, host and port splitting, shell quoting, and `adb devices` parsing. the program is built with address and undefined behavior sanitizers on, since that costs nothing here.

the python file is the oracle. when the c port and the original disagree, the original is right until proven otherwise, including in the places where its behavior is odd.

## the fake phone

`tests/e2e.sh` builds a phone out of files and scripts under `/tmp/fakephone` and points `recover` at it.

- a fake `adb` that runs the shell command it is given against the fake tree, rewriting `/sys/` paths so they land inside it.
- fake `dumpsys`, `getprop`, `settings`, `cmd`, `am`, `input`, `ip`, `id` and `su`, each just enough to satisfy the real code paths.
- a real sysfs layout with big-endian device tree tables encoding a linear thermistor curve.
- `tests/fakephone.py`, a loop that rewrites the temperature files every 50 milliseconds on a script. it starts at 26°c, falls at 1.1°c per second to 21.6°c, holds, then rises at 0.5°c per second until 24.0°c.
- a fake `am start` that bumps the fingerprint count three seconds after the enrollment intent, which is what ends the session.

```bash
tests/e2e.sh --usb --no-color --interval 0.2       # the happy path
NOROOT=1 tests/e2e.sh --usb                        # no root, finds su
tests/e2e.sh --usb --sensors                       # the sensor dump
tests/e2e.sh --usb --test-alert                    # the pre-flight audit
tests/e2e.sh --no-color                            # the wireless setup path
e2e_kill=5 tests/e2e.sh --usb                      # murder the adb stream after 5s
e2e_int=3 tests/e2e.sh --usb                       # ctrl+c after 3s
FAKE_TWO=1 tests/e2e.sh --usb                      # two phones, one unauthorized, needs a tty
RECOVER="python3 legacy/recover.py" tests/e2e.sh --usb   # the original, same fake phone
RECOVER=./some/other/binary tests/e2e.sh --usb     # any build
```

everything after the script name goes to `recover`. `RECOVER` picks which program runs, and it can be a whole command with arguments.

## sanitizers

```bash
make debug                                         # address + undefined behavior
RECOVER=./recover tests/e2e.sh --usb               # run the session under it

gcc -std=gnu11 -O1 -g -fsanitize=thread -o /tmp/recover_tsan src/*.c -lm -pthread
RECOVER=/tmp/recover_tsan tests/e2e.sh --usb       # thread sanitizer
```

at the time of writing all three are clean across the scenarios above. `make debug` replaces `./recover`, so run `make` again afterwards.

## what is not covered

- a real phone. the fake one cannot be too warm, cannot refuse a template, and has never heard of samsung. the only real session capture in this repository is from the python version, in [`TELEMETRY.md`](TELEMETRY.md).
- other samsung models and firmware. the device tree paths, the sysfs names and the `100041` status are what the s24 ultra uses. other phones may expose different ones, and `--sensors` is how you find out.
- macos. the notification and sound code compiles there in principle and has never been run.
- flaky wifi. the reconnect path is tested by killing the stream, which is polite compared to a router that drops packets for ten seconds and then returns.
- selinux. the fake `su` always works.

## things the harness does to your machine

`tests/e2e.sh` deletes and recreates `/tmp/fakephone` on every run. it refuses to wipe any other directory unless that directory has a `.fakephone` marker in it, because `FAKE=$HOME` is the kind of mistake that happens at 2 a.m.

it starts a python process that writes the fake temperature, and a trap stops it when the script exits or is killed. if you somehow end up with one anyway, `pkill -f fakephone.py` finds it.

it never touches a real phone. the fake `adb` shadows the real one only inside the script, by putting its own directory first on `PATH` for that run.

---

next: [the python version](LEGACY.md)

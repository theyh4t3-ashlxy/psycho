# the python version

part of the [psycho docs](README.md). what is in `legacy/`, and why it is still there.

[`legacy/recover.py`](../legacy/recover.py) is the original. it is one file of about 2,800 lines, python 3 standard library only, and it is the program that actually got a fingerprint enrolled on a real phone. everything in [`TELEMETRY.md`](TELEMETRY.md) under the real session heading came from it.

it is kept as it was when the c port started. it is not updated alongside the port, so a fix that lands in `src/` will not show up there.

```bash
python3 legacy/recover.py --easy --dim
```

the flags are the same as the c port's, see [`FLAGS.md`](FLAGS.md).

## when to use it

- you are on windows. the c port is posix only and the python version is the only one with a windows code path, including the console setup and `winsound`.
- you do not have a compiler and do not want one.
- you want to read the behavior the port is measured against. [`TESTING.md`](TESTING.md) explains how `tests/parity.py` uses it as the oracle.

## how it differs from the port

the state machine, thresholds, sensor discovery and alert logic are the same, because the port was written to match and is tested against it. the differences are at the edges.

- the hud is an ascii bar and a sparkline. the port draws a gauge with the target window in it.
- messages use em dashes. the port uses commas.
- the python version lets adb inherit the terminal's stdin, so a long adb call can in principle swallow a keystroke. the port runs every adb call with stdin on `/dev/null`.
- the python version does not handle `SIGHUP`, so closing the terminal during `--dim` leaves the brightness down. the port restores it.
- the python version parses text with regular expressions. the port uses small hand written scanners that were checked against those regexes on generated input, not proven equivalent for every possible string.

## why it is still here

someone might want it. also, deleting a working 2,800 line script that you wrote to wait for a phone to cool down feels wrong, and git history is a poor place to keep something you might need on a windows laptop at the worst moment.

---

next: [credits](CREDITS.md)

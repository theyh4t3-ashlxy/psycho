# architecture

part of the [psycho docs](README.md). how the c port is put together, for anyone who wants to read it or change it.

## layout

about 5,900 lines across 14 source files in `src/`, one concern each.

- `util` holds the string helpers, a dynamic string buffer, the handful of small scanners that stand in for the regexes the python version used, and a tiny event type for threads.
- `proc` is fork and exec with timeouts. it also runs the one long lived child, the adb stream.
- `adb` covers everything about reaching the phone: device discovery and picking, wireless setup, root detection and wrapping, reconnects, and the sleep command probe.
- `lut` decodes the base64 device tree tables, builds the interpolation table, and guesses the scale of a raw sysfs value.
- `sensors` discovers and ranks every temperature source, and runs the interactive picker and the `--sensors` dump.
- `stream` runs the reader thread and turns raw lines from the phone into samples.
- `fingerprint` parses `dumpsys fingerprint`, wakes the phone, launches enrollment, and runs the watcher thread.
- `dimmer` saves, lowers and restores brightness.
- `alert` is every beep, banner, notification and vibration, plus the pre-flight audit of the phone's ringer and volume.
- `hud` and `ui` do the rendering: gauge, sparkline, status line, colors, aligned key value blocks.
- `monitor` is the state machine from [`FIX.md`](FIX.md).
- `cli` and `main` parse flags and install signal handlers.

if you only read one file, read `monitor.c`. everything else exists to feed it a clean sample or act on its decisions.

## how a reading gets from the phone to the screen

`recover` starts one long `adb shell` that runs a loop on the phone. for the live sensor it looks roughly like this, abridged.

```text
trap 'exit 0' INT TERM HUP PIPE
while true; do
    cat batt_temp_raw >/dev/null        # makes the kernel take a fresh reading
    v=$(cat batt_temp_adc)
    x=$(cat in_temp_usb_thm_input)
    s=$(cat battery/status)
    echo "SYS|$v|$s|$u|$w|$x" || exit 0
    sleep 0.20
done
```

the reader thread collects those lines into a queue. the main thread drains the queue, converts each line into a temperature through the interpolation table, and runs the state machine on the newest sample. a second sample in the same batch still feeds the slope fit and the sparkline, so a stall followed by a burst does not lose history.

there are four sensor modes. `sysfs_lut` interpolates the adc value through the device tree table. `sysfs` divides a raw value by a scale it inferred. `thermalservice` and `dumpsys` loop over the matching `dumpsys` command and parse the text. the first one is why this works at all, and the other three are the consolation prizes.

when root is needed, the whole loop is wrapped as `su -c '...'` or `su 0 sh -c '...'` depending on what the phone accepted.

## processes and threads

every adb call is a fork and exec with stdin on `/dev/null`, so adb cannot swallow the keyboard, and stdout and stderr captured and trimmed. a call that outlives its timeout is killed. a child that exits while a grandchild keeps the pipe open does not hang the caller.

there is one thread per live stream, reading the pipe into a queue of 256 entries. when the queue is full the oldest entry makes room, and a full queue means the main loop was busy for a long time anyway.

while a session is triggered, a detached watcher thread polls `dumpsys fingerprint` every 2 seconds over usb or 4 over wifi, and checks the lockscreen every 1.5 seconds until it clears. it frees itself, and the main thread waits at most half a second for it on shutdown, so a slow adb call cannot hold up ctrl+c.

alerts run on short detached threads so a slow notification cannot stall the loop. all terminal output happens on the main thread.

`SIGINT`, `SIGTERM` and `SIGHUP` set a flag and nothing else. they are installed without `SA_RESTART` so blocking waits return promptly. `SIGPIPE` is ignored.

## limits worth knowing

- a lookup table can have up to 1,024 entries. real ones have 23.
- the slope fit keeps the last 20 seconds, stored in a ring of 16,384 samples.
- serials and paths are fixed buffers around 128 to 512 bytes. oversized input is truncated, never overrun.
- the csv writer does not quote fields. status text never contains a comma, which is what keeps that true.

## style

lowercase identifiers, lowercase comments, no banner comments, no sections with names in capital letters. comments say why, in a normal voice. the build is warning free under `-Wall -Wextra -Wpedantic` and `-Werror` is fine. new code is expected to pass `make test` and `make debug` runs of the end to end script.

## runtime dependencies

`adb`, and on the pc side nothing else is required. optional extras are `notify-send`, `pw-play`, `paplay` and `aplay` on linux, and `osascript` and `afplay` on macos.

---

next: [testing](TESTING.md)

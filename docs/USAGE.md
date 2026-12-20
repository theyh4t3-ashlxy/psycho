# usage

part of the [psycho docs](README.md). build it, run it, and what it does to your phone while it runs.

## requirements

- a c11 compiler and `make`. pthreads and libm come with libc.
- `adb` from android platform tools, on your `PATH`.
- a galaxy s24 ultra with usb debugging on and this computer authorized.
- root is optional and helps a lot. without it you get cached 0.1°c readings that lag the real temperature by up to 30 seconds. with it you get 0.001°c and a fighting chance.

linux, macos and wsl are the targets. there is no windows build of the c port. the python version in [`legacy/`](../legacy/) runs on windows, see [`LEGACY.md`](LEGACY.md). the macos notification and sound paths compile but have never been run on a mac.

## build

```bash
# release build, produces ./recover
make

# address + undefined behavior sanitizers
make debug

# parity tests against the python version, then a full run on the fake phone
make test

# remove build/ and ./recover
make clean
```

`CC` and `cflags` are honored, so `make cflags="-O2 -g -Werror"` is how to check that your compiler is as unbothered as mine.

## first run

```bash
# 1. connect the phone over usb, accept the debugging prompt
adb devices

# 2. see what the phone exposes (optional, recommended on a phone you have not tried)
./recover --sensors

# 3. the actual thing
./recover --easy --dim
```

`--sensors` ends with a list of everything readable. the line you want is `batt_temp_adc (live 0.001°c dt-lut, ...)`. if the list ends at `dumpsys battery (cached 0.1°c)`, read [`TROUBLESHOOTING.md`](TROUBLESHOOTING.md) before wasting a cooldown.

## the procedure

1. use an air conditioner vent, fan, or cool room surface (do not use a refrigerator) to bring the phone just under `22.0°c` (`usb` around `23.5°c`).
2. when `recover` arms (`<= 22.0°c`), remove the phone from the cold air so it warms gently at `+1°c/min to +4°c/min` instead of rebounding at `+20°c/min`.
3. at the pre-alert (`~0.4°c` or `<= 15s` before `23.40°c`), unlock the lockscreen and keep your passcode ready.
4. at `23.40°c`, `recover` dims the oled panel, fires forced waveform haptics (`cmd vibrator_manager synced -f`), and opens `android.settings.FINGERPRINT_ENROLL`.
5. register your finger steadily to 100%. if the hud warns that the sensor is drifting warm mid-enrollment, rest the lower back of the phone lightly against a cool surface while continuing to tap.

what each display line means is in [`HUD.md`](HUD.md).

## what it does to your phone

it reads sysfs and never writes to it. reading `batt_temp_raw` makes the kernel take a fresh measurement, which is the whole trick.

the writes it does make are small and either undone or visible.

- with `--dim` it saves your brightness and auto-brightness mode, sets brightness to `12` at the trigger, and puts both back on exit. ctrl+c, `kill`, and closing the terminal (`SIGHUP`) all restore it. `kill -9` and a dead usb cable cannot, so if that happens, turn auto-brightness back on in quick settings.
- it posts a notification tagged `temp_monitor` and buzzes the vibrator at each alert, unless you pass `--no-phone-alerts`. the notification is cancelled on exit unless the fingerprint saved, in which case it stays so you see it.
- it wakes the screen and launches the enrollment intent at the trigger.

## wireless adb

unless you pass `--usb`, `recover` moves the session to wireless adb, because a usb cable charges the phone and a charging phone heats the battery you are trying to cool.

it finds the phone's wifi address (preferring `wlan`, `wifi` and `swlan` interfaces, skipping loopback, tunnels and cellular), runs `adb tcpip 5555`, connects, and tells you to unplug. if the phone is already listening on `5555`, it reuses that. `--ip` skips the discovery.

two details worth knowing. `tcpip 5555` stays enabled on the phone until it reboots or you run `adb usb`. and if wifi is off, or the router isolates clients, it says so and stays on usb.

if the connection drops mid run, it waits for the phone to come back and keeps its armed state. if it sees the phone on usb instead, it re-enables tcpip and carries on.

## root

`recover` tries, in order, adbd already running as root, then `su -c`, then `su 0 sh -c`, across `su` on the path and the usual hiding places (`/data/adb/ksu/bin/su`, `/data/adb/ap/bin/su`, `/data/local/tmp/su` and a few more). it labels the result `kernelsu`, `apatch`, `magisk` or plain `root`. `--su PATH` tests one specific binary, and `--no-root` skips all of it.

if it finds an `su` that refuses the shell user, the startup output says so and tells you to grant superuser to `shell` in your root manager.

---

next: [flags](FLAGS.md)

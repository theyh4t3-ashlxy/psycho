# troubleshooting

part of the [psycho docs](README.md). organized by what the terminal says, so you can search for the message.

## `adb not found in path`

install android platform tools and make sure `adb version` works in the same shell. `recover` looks up `adb` on `PATH` and nowhere else.

## it prints `no adb devices yet` and keeps waiting

it polls every 0.8 seconds until something shows up, which is by design. check the cable, check that usb debugging is on, and run `adb devices` yourself. if you want wireless, pass `--ip <phone address>` and it will try that directly.

## the device list says `unauthorized` or `offline`

`unauthorized` means the phone is waiting for you to tap allow on the debugging prompt. `offline` is usually fixed by unplugging and replugging, or by typing the phone's ip at the picker to reconnect over wifi. press `r` at the picker to refresh once you have done either.

## `multiple or unready devices in non-interactive mode`

there was no terminal to ask you which phone to use. pass `--serial <id>` or set `ANDROID_SERIAL`.

## `fell back to cached dumpsys battery`

the monitor could not read anything fresher. this is the slow path, and while the screen is off it can lag the real temperature by 30 seconds or more. see [`KERNEL-TRAPS.md`](KERNEL-TRAPS.md) for why. the usual causes, in the order to check them:

1. no root. everything fresh lives in files the `shell` user cannot read. grant superuser to `shell` in your root manager, or pass `--su /path/to/su` for a temporary root.
2. `... found but permission denied (grant superuser to shell in kernelsu)`. root exists and refused you. open the manager and allow `shell`.
3. selinux blocking `thermal_zone` reads. `./recover --sensors` prints `thermal_zone sysfs: none readable` when that is the case.

`./recover --sensors` shows exactly which of these you have.

## the temperature only changes every 30 seconds

you are on a cached source, same as above. the live sensor line starts with `batt_temp_adc (live 0.001°c dt-lut`. anything else is a compromise.

## `temp hasn't budged in 30s`

there are three variants. `sensor stuck at X°c while dumpsys battery reads Y°c, check --pick-sensor` means the chosen sensor froze while the rest of the phone kept moving, so pick another. `... while screen is off, sensor may be cached in doze` means tap the power button. the plain one means the phone is just sitting at a steady temperature, which is allowed.

## `phone is charging (usb), take it off power`

charging heats the battery. unplug it. the hud also shows `[chg:usb]` or `[UNPLUG USB!]` until you do.

## `couldn't find a wifi ip on the phone`

wifi is off or the phone has no ipv4 address on a wifi interface. it stays on usb. turn wifi on, or use `--usb` and stop worrying about it.

## `couldn't reach port 5555 over wifi`

the phone and the computer are on different subnets, or a firewall is in the way, or the access point isolates clients (common on guest networks). it stays on usb. `--usb` skips the whole attempt.

## `disconnected from ... waiting for it to come back`

normal. a cable got bumped or wifi blinked. it keeps polling, preserves the armed or triggered state, and prints `reconnected` followed by `resumed` when the phone is back. if it keeps happening over wifi, the router is the problem, and usb is cheap.

## the window closes before i can do anything

a steep rebound leaves very little time. the pre-alert says `fast rebound (~2s window!)` when the slope predicts under 8 seconds. cool the phone more slowly or farther from the cold source, so it warms at 1 to 4°c/min instead of 20. [`REMEDIES.md`](REMEDIES.md) has a section on what a refrigerator does.

## enrollment opens and dies instantly anyway

check the lines above the failure. `fp calibration fault (cbgecnt 43 -> 45)` means the sensor rejected the attempt at that temperature, and the temperature printed beside it is the one it rejected. the usual culprit is the bottom of the phone running warmer than the back glass, which is what `--usb-sensor` and `--dim` are for. [`KERNEL-TRAPS.md`](KERNEL-TRAPS.md) has the runs that taught this the hard way.

## `fingerprint slots are full`

the phone already holds its maximum number of templates, so a new one will not save. delete one first. this is different from the livelock, which needs the count to be zero.

## `auto-launch failed`

the enrollment intent could not be started, and the message ends with whatever `am start` complained about. it tries `android.settings.FINGERPRINT_ENROLL` first and `android.settings.BIOMETRIC_ENROLL` second. open settings, then biometrics, then fingerprints yourself. the monitor keeps running and will still announce the save.

## `screen is locked`

unlock the phone. the watcher opens the enrollment screen as soon as it sees the lock clear.

## the screen stayed dim

`--dim` puts brightness back on exit, ctrl+c, `kill` and closing the terminal. it cannot do that after `kill -9`, a crashed terminal emulator or a cable pulled at the wrong moment. turn auto-brightness back on in quick settings and drag the slider up.

## the status line is wrapping, or a mess in a log file

the status line is redrawn with carriage returns, so it is meant for a terminal. widen the window, or pass `--no-color` if your terminal chokes on escape codes. for something you can grep, use `--log FILE.csv` and read that.

## no vibration or sound

run `./recover --test-alert`. it checks the ringer, volume, do not disturb and vibration settings and tells you which one is wrong. pc sound needs one of `pw-play`, `paplay` or `aplay` on linux, and desktop banners need `notify-send`. none of them are required.

## `couldn't open ... for writing`

`--log` could not create the file. check the directory and permissions. the file is overwritten if it exists, so do not point it at something you want to keep.

## wireless adb is still on afterwards

`adb tcpip 5555` stays enabled on the phone until it reboots. `adb usb` turns it off sooner.

---

next: [architecture](ARCHITECTURE.md)

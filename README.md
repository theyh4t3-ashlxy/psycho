# psycho

thermal recovery utility for the samsung galaxy s24 ultra ultrasonic fingerprint livelock.

this is about 5,900 lines of c whose job is to watch a number and tell you when it reaches `23.40`. the number is a battery thermistor reading. the phone will only enroll a fingerprint while that number is between `23.40` and `24.30`, and it will stay broken until it has enrolled a fingerprint. the long version involves a function called `cbgePreForceStop` and lives in [`docs/ROOT-CAUSE.md`](docs/ROOT-CAUSE.md). the short version is that a boolean is waiting for a count of one.

the first attempt used a refrigerator. the second attempt was a python script, which worked, so it was rewritten in c. the python version is still in [`legacy/`](legacy/) for anyone who wants to run 2,800 lines of python to wait for a phone to cool down. the test suite is a fake phone made of shell scripts and a loop that writes a temperature into a file on a schedule. it has never once drifted out of the window on its own, which makes it the most cooperative phone involved in this project.

## quick start

```bash
make
./recover --sensors          # optional, shows what your phone exposes
./recover --easy --dim       # the actual thing
```

you need `adb` on your path, usb debugging on, and the phone. root helps a lot, since without it the readings are cached and lag by up to 30 seconds. linux, macos and wsl are supported. there is no windows build of the c port, the python version covers that.

## how much to trust it

the c port is checked against the python original on about 1,150 generated inputs, and against a fake phone with address, undefined behavior and thread sanitizers on. the real phone session captured in [`docs/TELEMETRY.md`](docs/TELEMETRY.md) comes from the python version. [`docs/TESTING.md`](docs/TESTING.md) lists what is covered and what is not.

## docs

- [`docs/USAGE.md`](docs/USAGE.md): build, first run, the procedure, and what it does to your phone.
- [`docs/FLAGS.md`](docs/FLAGS.md): every flag, its default, and what gets rejected.
- [`docs/HUD.md`](docs/HUD.md): reading the live display and the alerts.
- [`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md): by error message.
- [`docs/BUG.md`](docs/BUG.md), [`docs/REMEDIES.md`](docs/REMEDIES.md), [`docs/ROOT-CAUSE.md`](docs/ROOT-CAUSE.md), [`docs/KERNEL-TRAPS.md`](docs/KERNEL-TRAPS.md), [`docs/FIX.md`](docs/FIX.md): the whole story, in order.
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/TESTING.md`](docs/TESTING.md): for people reading the code.
- [`docs/TELEMETRY.md`](docs/TELEMETRY.md), [`docs/LEGACY.md`](docs/LEGACY.md), [`docs/CREDITS.md`](docs/CREDITS.md): the rest.

mit licensed, see [`LICENSE`](LICENSE).

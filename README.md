# psycho

thermal recovery utility for the samsung galaxy s24 ultra ultrasonic fingerprint livelock, written in c (`gnu11`) with the original python implementation kept in [`legacy/recover.py`](legacy/recover.py).

## quick start

```bash
# build ./recover
make

# connect the phone over usb or wireless adb, then run
./recover --easy --dim
```

## docs

- [`docs/BACKGROUND.md`](docs/BACKGROUND.md): what the `100041` livelock is, why samsung's hal and qualcomm's trustlet fight each other, the kernel thermistor traps, and how `recover` breaks the loop.
- [`docs/USAGE.md`](docs/USAGE.md): build targets, step-by-step enrollment procedure, cli flags, and a live session capture.

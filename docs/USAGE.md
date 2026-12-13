# how to use

build and run instructions for the c port (`./recover`). for the technical breakdown of the `100041` livelock, see [`BACKGROUND.md`](BACKGROUND.md). the original python implementation is kept in [`legacy/recover.py`](../legacy/recover.py).

## building

```bash
# release build
make

# address + undefined behavior sanitizers
make debug

# remove build/ and ./recover
make clean
```

## usage

works without root (falling back to `thermal_zone*` / `dumpsys thermalservice`), or with temporary/permanent root (`su`) for uncached `0.001°c` dual-sensor adc readings.

```bash
# 1. connect the phone over usb or wireless adb
adb devices

# 2. run with plain-english hud and automatic oled dimming
./recover --easy --dim
```

recommended procedure:

1. use an air conditioner vent, fan, or cool room surface (do not use a refrigerator) to bring the phone just under `22.0°c` (`usb` around `23.5°c`).
2. when `recover` arms (`<= 22.0°c`), remove the phone from the cold air so it warms gently at `+1°c/min to +4°c/min` instead of rebounding at `+20°c/min`.
3. at the pre-alert (`~0.4°c` or `<= 15s` before `23.40°c`), unlock the lockscreen and keep your passcode ready.
4. at `23.40°c`, `recover` dims the oled panel, fires forced waveform haptics (`cmd vibrator_manager synced -f`), and opens `android.settings.FINGERPRINT_ENROLL`.
5. register your finger steadily to 100%. if the hud warns that the sensor is drifting warm mid-enrollment, rest the lower back of the phone lightly against a cool surface while continuing to tap.

## flags

| flag | description |
| :--- | :--- |
| `--easy`, `--simple` | plain-english hud with high-contrast action cues and headroom countdown |
| `--dim` | auto-dim oled brightness (`12/255`) during enrollment to reduce sensor self-heating; restores on exit |
| `--usb-sensor` | use live bottom-pcb `in_temp_usb_thm_input` (adjacent to `qfs4008`) as primary target sensor |
| `--sensors` | scan and print all readable adc luts, `power_supply` nodes, and `thermal_zone*` sensors, then exit |
| `--pick-sensor` | interactive sensor picker across recommended battery/usb sensors and all readable thermal zones |
| `--test-alert` | run pre-flight ringer/dnd/vibration audit, fire a test pc + phone alert, and exit |
| `--min`, `--max`, `--cool` | override target window min (`23.40`), max (`24.30`), and arming threshold (`22.00`) in `°c` |
| `--interval` | override poll interval in seconds (default: `0.2s` usb / `0.4s` wifi / `0.5s` dumpsys) |
| `--usb` | stay on usb transport instead of auto-switching to wireless `tcpip:5555` |
| `--ip`, `--serial`, `--pick` | connect to a specific wifi ip, adb serial, or force the interactive device picker |
| `--su`, `--no-root` | specify a custom `su` binary path or disable root detection |
| `--no-phone-alerts` | disable phone-side vibration and notification banners |
| `--no-color` | disable ansi colors in the live terminal hud |
| `--log FILE.CSV` | record timestamped primary temp, aux temp, slope, state, `enrolling`, and `cbgecnt` to csv |

## telemetry

live session capture showing `cbgecnt` fault tracking and the `100041 -> 100040` transition:

```text
[*] monitoring: samsung sm-s928u1 — android 17, 40% via 192.0.2.10:5555
[*] access: kernelsu root (via su)
[*] sensor: batt_temp_adc (live 0.001°c dt-lut, kernelsu) + usb (live 0.001°c) @ every 0.40s
[*] registered fingerprints: 0/4 (status=100041, cbgecnt=43)
[*] target window: 23.40°c - 24.30°c (cool under 22.0°c first)
[*] phone alerts: on (ringer=sound, ring=8/15, notif=15/15, vib=5)
[*] hud mode: easy (plain-english)
[*] oled dim: on (auto-dims while enrolling, restores on exit)

[*] already below target (18.81°c) — armed! let it warm into the window.
 23.43°C  | IN TARGET WINDOW!  |  usb 23.68°  (warming up)

[*] target hit (23.43°c, usb 23.68°c) — opening fingerprint enrollment...
 23.46°C  | ENROLL NOW! — 0.84° headroom (~73s left)  |  usb 23.71°  (warming up)
[!] fp calibration fault (cbgecnt 43 -> 45) at 23.46°c (usb 23.71°c)
[*] fingerprint sensor status changed: 100041 -> 100040 (at 23.46°c (usb 23.71°c))

[*] nice! fingerprint saved (0 -> 1) at 23.46°c (usb 23.71°c).
[*] reboot your phone and test unlocking.
[*] session summary: 1m52s | 201 reads | range 14.20°c–23.46°c | in-window 2.5s | triggers 1
```

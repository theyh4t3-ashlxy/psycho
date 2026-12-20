# flags

part of the [psycho docs](README.md). every flag, its default, and what gets rejected.

`./recover --help` prints the same list grouped by purpose. flags can be abbreviated to any unambiguous prefix, so `--no-c` works and `--no-p` does too.

| flag | description |
| :--- | :--- |
| `--easy`, `--simple` | plain-english hud with high-contrast action cues and headroom countdown |
| `--dim` | auto-dim oled brightness (`12/255`) during enrollment to reduce sensor self-heating, restores on exit |
| `--usb-sensor` | use live bottom-pcb `in_temp_usb_thm_input` (adjacent to `qfs4008`) as primary target sensor |
| `--sensors` | scan and print all readable adc luts, `power_supply` nodes, and `thermal_zone*` sensors, then exit |
| `--pick-sensor` | interactive sensor picker across recommended battery/usb sensors and all readable thermal zones |
| `--zone N` | force a specific `thermal_zone` number, falls back to the normal scan if it cannot be read |
| `--test-alert` | run pre-flight ringer/dnd/vibration audit, fire a test pc + phone alert, and exit |
| `--min`, `--max`, `--cool` | override target window min (`23.40`), max (`24.30`), and arming threshold (`22.00`) in `°c` |
| `--baseline` | reference temperature for the delta column in the hud (default `23.97`) |
| `--interval` | override poll interval in seconds (default: `0.2s` usb / `0.4s` wifi / `0.5s` dumpsys) |
| `--usb` | stay on usb transport instead of auto-switching to wireless `tcpip:5555` |
| `--ip`, `--serial`, `--pick` | connect to a specific wifi ip, adb serial, or force the interactive device picker |
| `--su`, `--no-root` | specify a custom `su` binary path or disable root detection |
| `--no-phone-alerts` | disable phone-side vibration and notification banners |
| `--no-color` | disable ansi colors in the live terminal hud |
| `--log FILE.csv` | record timestamped primary temp, aux temp, slope, state, `enrolling`, and `cbgecnt` to csv, columns are in [`TELEMETRY.md`](TELEMETRY.md) |
| `-h`, `--help` | print usage and exit |

## how the defaults resolve

`--cool` defaults to `22.0`. if you raise `--min` far enough that `22.0` is no longer under it, the default becomes `min - 1.4` rounded to two decimals.

`--baseline` defaults to `23.97` while the window is stock. once you move `--min` or `--max`, it becomes the midpoint of your window, so the delta column still reads as distance from the middle.

`--interval` is picked from the sensor. the live sysfs modes poll at `0.2s` over usb and `0.4s` over wifi. the cached `dumpsys` modes poll at `0.5s`. whatever you ask for is floored at `0.05s`, and if the phone has neither `sleep` with decimals nor `usleep`, it falls back to a one second loop. the startup line shows `every 1.00s` when that happens.

## environment

`ANDROID_SERIAL` supplies the default for `--serial`. `NO_COLOR` (set to anything) behaves like `--no-color`. `COLUMNS` overrides the detected terminal width, which decides where the status line gets clipped.

## what gets rejected

these exit with status `1` and a one line reason.

- `--min` and `--max` that are not finite numbers, or `--min` at or above `--max`.
- `--cool` at or above `--min`. it has to be strictly lower, otherwise the monitor re-arms in a loop.
- `--baseline` that is not finite, `--interval` that is zero, negative or not finite, `--zone` below zero.

malformed numbers (`--min abc`) and unknown flags exit with status `2` and the usual usage text.

## exit status

`0` for a normal finish, including ctrl+c during monitoring. `1` for a fatal startup error such as adb missing, a device that is not ready, or a csv file that cannot be opened. `2` for bad command line syntax. `130` if you ctrl+c at a prompt before monitoring starts.

---

next: [reading the hud](HUD.md)

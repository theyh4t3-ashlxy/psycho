# the fix

part of the [psycho docs](README.md). what `recover` does about it, and the rules it follows while doing it.

`recover` breaks the livelock by combining four mechanisms:

1. **live `0.001°c` device-tree lut interpolation:** when root (`kernelsu`, `apatch`, `magisk`, or temporary root) is available, `recover` reads the 23-point big-endian 32-bit factory ntc tables directly from `/sys/firmware/devicetree/base/samsung_mobile_device/battery/battery,temp_table_{adc,data}` and `battery,usb_temp_table_{adc,data}`. on every tick, it triggers `batt_temp_raw`, reads `batt_temp_adc` and `in_temp_usb_thm_input`, and performs floating-point piecewise linear interpolation (`±0.0026°c` noise std at 5hz, ~121 adc counts per `0.01°c`, zero 30s caching lag).
2. **exponentially weighted least-squares (wls) trajectory:** computes live warming slope (`°c/min`, 6s half-life) to predict both time-to-window (`eta ~Xs`) and residence time inside the `0.90°c` band (`Ys win`), warning ahead of time if a steep thermal rebound will leave less than 8 seconds to enroll.
3. **oled heat suppression (`--dim`):** drops `screen_brightness` to `12` (`screen_brightness_mode 0`) right before launching `android.settings.FINGERPRINT_ENROLL` so the oled panel does not cook the ultrasonic sensor during the 50-second registration sequence, then restores your original brightness and auto-brightness mode on exit.
4. **active-enrollment guard:** polls `dumpsys fingerprint` (`Current operation` and `latest sensor status`) plus `/sys/class/fingerprint/fingerprint/cbgecnt` on a background thread. while an enrollment session is actively open on screen, `recover` refuses to re-arm or re-fire `am start` if you rest the lower back of the phone on a cool surface to hold the temperature steady.

once a single fingerprint saves (`0 -> 1`), `latest sensor status` flips from `100041` to `100040`, `cbgePreForceStop` disengages, background adaptation bins 1 to 7 repopulate, and subsequent fingerprints (`1 -> 2`, `2 -> 3`, `3 -> 4`) and daily unlocking work across normal temperatures.

## the state machine

the monitor has three states, and the thresholds below are the defaults. every number can be moved with the flags in [`FLAGS.md`](FLAGS.md).

```text
+---------------------------------------------------------------------+
|  cooling   waiting for two reads at or under 22.0°c                 |
|            (arms immediately if the very first read is already      |
|            under the window floor)                                  |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  armed     warming toward 23.40°c, eta from the wls slope           |
|            pre-alert once, then 2 reads inside the window           |
|            plus 0.18s of dwell fires the trigger                    |
|            5 reads over the ceiling (or +0.5°c) disarms             |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  triggered dims, wakes, opens enrollment, starts the watcher        |
|            ends when the template count goes up                     |
|            re-arms if the phone cools back under 22.0°c             |
|            and no enrollment screen is open                         |
+---------------------------------------------------------------------+
```

### cooling

this is where it starts. two consecutive reads at or under the cool threshold arm it. you get a notification and a short buzz so you know to pull the phone off the cold air.

### armed

the status column reads `warming` with an `eta ~Ns` once the slope is positive. the pre-alert fires once, when the phone is within `0.40°c` of the floor, or within `1.5°c` and projected to arrive in 15 seconds or less, and the slope is not negative. it tells you to unlock the phone now, and it mentions a short window if the rebound is steep enough to leave less than 8 seconds.

the trigger needs two consecutive reads inside the window, at least `0.18s` of dwell, and a slope no steeper than `-1.0°c/min`. that last condition keeps a phone that is still falling through the window from firing on its way down.

if the reading climbs past the ceiling for five reads in a row, or lands more than `0.5°c` over it, the monitor disarms and waits for you to cool the phone again.

### triggered

at the trigger, `recover` fires a pc beep and desktop banner, an urgent haptic pattern on the phone, optionally dims the screen, wakes the phone, and opens `android.settings.FINGERPRINT_ENROLL` (falling back to `android.settings.BIOMETRIC_ENROLL`). if the lockscreen is up it says so and opens enrollment as soon as you unlock.

while you register, it warns once if the temperature goes over the ceiling, once if it drops more than `0.30°c` under the floor while the enrollment screen is open, and tells you when you are back in the sweet spot. it also reports every change in `latest sensor status` and every increase in `cbgecnt`, with the temperature at the time.

the run ends when the template count rises above the count it saw at startup. brightness is restored, a final notification stays on the phone, and the session summary prints.

## guard rails

the loop checks a handful of things on every sample.

- a reading that has not changed in 30 seconds triggers a stale sensor warning. it compares against `dumpsys battery`, and checks whether the screen is off, since a sleeping phone caches readings.
- charging prints a warning telling you to unplug, because the charger will win the argument with your cooldown.
- under `10°c` prints a condensation warning and a gentle buzz. it resets once the phone is back over `12°c`.
- a slope above `0.8°c/min` while you are cooling and well above the cool threshold prints a warning at most once a minute. something on the phone is heating it.
- five junk reads in a row (outside `-15°c` to `85°c`, or zero) make it throw the sensor away and rediscover.
- if the stream goes quiet for `max(3s usb or 10s wifi, 12 intervals)` for two timeouts in a row and the phone still answers a ping, the stream restarts. if the phone does not answer, it reconnects and keeps its state, so an armed or triggered session survives a dropped cable.

## which sensor it picks

without `--pick-sensor`, `recover` takes the first thing that works from this list.

1. the live battery thermistor through the device tree table (`batt_temp_adc`), or the bottom pcb thermistor (`usb_thm_iio`) first if you passed `--usb-sensor`. the other one rides along as the aux reading.
2. `power_supply/batt_temp_raw` with an inferred scale, when the tables cannot be decoded.
3. a `thermal_zone` whose type looks like a battery, ranked by resolution and by how close it sits to `dumpsys battery`.
4. `power_supply/battery/temp`.
5. `dumpsys thermalservice`.
6. `dumpsys battery`, which is cached and slow, and which the startup output flags with a warning.

`./recover --sensors` prints everything it found and the live value of each, then exits. that is the first thing to run on a phone you have not tried before.

---

next: [usage](USAGE.md)

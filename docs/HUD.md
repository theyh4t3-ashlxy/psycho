# reading the hud

part of the [psycho docs](README.md). what each part of the live line means, and what the alerts are for.

## the normal line

one row, redrawn in place at every sample.

```text
──────●━━─────── ▁▂▃▃▄▅▆▆▇█  23.38°c↓ (-0.59)  -6.9°/m │ warming                usb 23.07° min 21.6°
```

from left to right:

1. the gauge. sixteen cells with the target window drawn as a heavy green segment and everything else as a thin dim line. the dot is where the phone is, colored like the status. the scale runs from `cool - 1.0°c` to `max + 2.5°c`, so with the defaults that is `21.0°c` to `26.8°c`. a `◀` or `▶` pinned to an edge means the reading is off the scale.
2. a sparkline of the last ten reads, scaled to its own minimum and maximum. a flat line sits at mid height.
3. the temperature, with a trend arrow. `↑` is a slope above `+0.15°c/min`, `↓` is below `-0.15°c/min`, `→` is in between. there is no arrow until the monitor has at least four samples spanning three seconds.
4. the delta against the baseline in parentheses, `23.97°c` by default.
5. the slope in `°/m`, or `--` while there is not enough data. a jump of more than 2°c between neighboring samples throws the fit away.
6. the status text.
7. the second sensor (`usb` here), the lowest temperature seen this session, and a `[chg:usb]` tag if the phone is charging.

the line is clipped to the terminal width, so the fields on the right disappear first on a narrow window. about 110 columns shows everything.

## status words

`cool <22.0°c first` means it has not armed yet. it is dim until you are more than 2°c over the ceiling, then red.

`warming` is armed and under the floor. it grows an `eta ~Ns` once the slope is positive, plus `(Ms win)` when the window would be shorter than two minutes. it turns yellow after the pre-alert.

`in window` is the target. `enroll now` and `enrolling` are the same thing after the trigger, with `(~Ns left)` when the slope says the window is closing in less than two minutes.

`overshot (cool again)` is armed and above the ceiling. `drifted warm!` and `dipped cool` are the same two problems after the trigger, and they gain `(warm!)` and `(cool)` suffixes while an enrollment screen is open.

## the easy hud

`--easy` replaces all of that with one big temperature and a sentence.

```text
 21.81°C  │ ARMING... (below 22.0°)  │  usb 21.51°  (cooling fast)
 24.00°C  │ ENROLL NOW! 0.30° headroom (~11s left)  │  usb 23.70°  (warming up)
```

the sentences, in the order you meet them:

- `COOL DOWN: need 1.0° more (under 22.0°)`, yellow, or red when you are more than 2°c over the ceiling.
- `ARMING... (below 22.0°)` while it waits for the second cold read.
- `ARMED (pull off cold!): 0.80° below target` once it has armed and the slope is still falling.
- `WARMING UP (~12s)` or `WARMING UP (0.80° to go)` on the way up.
- `GET READY (~9s): unlock phone now!` after the pre-alert.
- `IN TARGET WINDOW!` before the trigger fires, which is usually one frame long.
- `ENROLL NOW! 0.30° headroom` and `ENROLLING: 0.30° headroom`, with a seconds countdown when it is short.
- `TOO WARM (+0.31° over), cool bottom back` and `A BIT COOL (-0.45° under), let it warm slightly`. while an enrollment screen is open they become `ENROLLING / TOO WARM` and `ENROLLING / CHILLY`.
- `OVERSHOT (+0.62°), cool under 22.0° again`.

a pace word in parentheses at the end says `warming FAST`, `warming up`, `steady`, `cooling` or `cooling fast`. if the phone is charging, `[UNPLUG USB!]` shows up in capitals.

## alerts

the big moments (armed, pre-alert, trigger, saved) go to both the pc and the phone. the smaller nudges (under `10°c`, re-armed, drifting warm or chilly mid enrollment, back in the sweet spot) go to the phone only.

the pc side is a terminal bell, a desktop banner (`notify-send` on linux, `osascript` on macos), and a sound if `pw-play`, `paplay` or `aplay` (linux) or `afplay` (macos) is available. all of them are optional and skipped quietly when missing. the phone side is a notification and a vibration pattern, and `--no-phone-alerts` turns it off.

the patterns are `gentle` for heads up events (the pre-alert and the under `10°c` warning), `ready` for arming, re-arming and being back in the sweet spot, `urgent` at the trigger, `warn` when it is drifting warm mid enrollment, `cool` when it is drifting chilly, and `done` when the fingerprint saves.

the phone tries four ways of vibrating, in order (`vibrator_manager` with a forced waveform, without the force flag, a oneshot, and the legacy `cmd vibrator`), and remembers whichever one worked so the next alert goes straight to it.

`./recover --test-alert` prints what it knows about your ringer, volume, do not disturb and vibration settings, then fires a test beep, banner and buzz. it will warn you if the phone is in silent mode, if do not disturb is on, if the volume is at zero, or if vibration is off. run it before the cooldown, since finding out the phone was on silent after the window has closed is a poor use of a window.

---

next: [troubleshooting](TROUBLESHOOTING.md)

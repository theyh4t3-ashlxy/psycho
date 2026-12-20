# telemetry

part of the [psycho docs](README.md). what a session looks like, and what the csv log contains.

## a real session (python version)

this capture is from a galaxy s24 ultra running the python version, before the c rewrite, which is why the lines look a little different from the ones further down. the content is the same. it shows `cbgecnt` fault tracking and the `100041 -> 100040` transition.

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

## the c port on the fake phone

this one comes from the test harness in [`tests/`](../tests/), so the temperatures are scripted and the phone is a shell script. it shows the current display format, with the rows picked out by a script to cover cooling, arming, warming, the trigger, enrollment and the save. the terminal was 125 columns wide, which is enough to show the aux and min fields.

```text
[*] found test phone (samsung galaxy s24 ultra), android 14, 80% via usb (FAKE123), using it automatically.

  recover: thermal monitor for fingerprint enrollment
  ─────────────────────────────────────────────────────
  device        test phone (samsung galaxy s24 ultra), android 14, 80% via FAKE123
  access        root (adbd uid 0)
  sensor        batt_temp_adc (live 0.001°c dt-lut, adbd) + usb (live 0.001°c) @ every 0.20s
  fingerprints  2/5 (status=IDLE, cbgecnt=0)
  target window 23.40°c to 24.30°c (cool under 22.0°c first)
  phone alerts  on (ringer=sound, ring=5/15, notif=5/15)
  csv log       /tmp/samples/run.csv

[*] press ctrl+c to quit.

───────━━───●───          ▄  25.61°c  (+1.64)   --   │ cool <22.0°c first     usb 25.30° min 25.6°
──●────━━─────── █▇▆▆▅▄▃▃▂▁  22.00°c↓ (-1.97) -66.2°/m │ cool <22.0°c first     usb 21.70° min 22.0°
[*] cooled enough, armed! pull it off the cold and let it warm gently.
──●────━━─────── █▇▆▆▅▄▃▃▂▁  21.77°c↓ (-2.20) -66.2°/m │ warming                usb 21.47° min 21.8°
──●────━━─────── ▁▁▁▁▁▁▂▄▆█  21.93°c↓ (-2.04) -35.5°/m │ warming                usb 21.64° min 21.6°
──────●━━─────── ▁▂▃▃▄▅▆▆▇█  23.38°c↓ (-0.59) -6.9°/m │ warming                usb 23.07° min 21.6°
──────●━━─────── ▁▂▃▃▄▅▆▆▇█  23.48°c↓ (-0.49) -5.5°/m │ in window              usb 23.18° min 21.6°
[*] target hit (23.99°c, usb 23.69°c), opening fingerprint enrollment...
───────━●─────── ▁▂▃▄▄▅▆▇██  24.00°c↑ (+0.03) +1.8°/m │ enroll now (~10s left) usb 23.70° min 21.6°
───────━●─────── ▄▄▄▄▄▄▄▄▄▄  24.00°c↑ (+0.03) +6.7°/m │ enrolling (~2s left)   usb 23.70° min 21.6°
[*] nice! fingerprint saved (2 -> 3) at 24.00°c (usb 23.70°c).
[*] reboot your phone and test unlocking.
[*] session summary: 14s | 73 reads | range 21.60°c to 25.61°c | in-window 6.4s | triggers 1
```

what each part of those rows means is in [`HUD.md`](HUD.md).

## the easy hud

same fake phone, `--easy --dim`, 100 columns.

```text
 25.61°C  │ COOL DOWN: need 3.6° more (under 22.0°)  │  usb 25.30°
 21.81°C  │ ARMING... (below 22.0°)  │  usb 21.51°  (cooling fast)
 24.00°C  │ ENROLL NOW! 0.30° headroom (~11s left)  │  usb 23.70°  (warming up)
 24.00°C  │ ENROLLING: 0.30° headroom (~7s left)  │  usb 23.70°  (warming up)
```

## csv log

`--log FILE.csv` writes one row per accepted sample. an existing file with the same name is overwritten.

```text
timestamp,elapsed_s,primary_temp_c,usb_temp_c,rate_c_per_min,state,enrolling,cbgecnt,charger
2026-12-19T20:27:40.268,0.01,25.6050,25.3050,,cool <22.0°c first,0,0,
2026-12-19T20:27:40.471,0.21,25.3800,25.0800,,cool <22.0°c first,0,0,
2026-12-19T20:27:40.676,0.42,25.1550,24.8550,,cool <22.0°c first,0,0,
```

the columns are:

1. `timestamp`, local time, iso 8601 with milliseconds.
2. `elapsed_s`, seconds since monitoring started.
3. `primary_temp_c`, the sensor the monitor is steering by.
4. `<aux>_temp_c`, the second sensor. the header is named after it (`usb_temp_c` here) and falls back to `aux_temp_c` when there is no second sensor. blank when the read failed.
5. `rate_c_per_min`, the weighted slope. blank for the first few seconds.
6. `state`, the same words as the status column in the hud.
7. `enrolling`, `1` while an enrollment screen is open, otherwise `0`.
8. `cbgecnt`, the calibration fault counter. blank without root.
9. `charger`, blank, or `usb`, `wireless`, `ac`, or `yes` when the sensor mode cannot tell which.

## the sensor scan

`./recover --sensors` on the same fake phone. a real phone lists more thermal zones, usually a lot more.

```text
  sensor scan
  ─────────────
  device        FAKE123
  access        root (adbd uid 0)
  reference     25.9°c (dumpsys battery)

  recommended battery / bottom-pcb sensors:
    [1] batt_temp_adc (live 0.001°c dt-lut, adbd)                |  25.95°c
    [2] usb_thm_iio (live 0.001°c bottom-pcb dt-lut, adbd)       |  25.64°c
    [3] power_supply/batt_temp_raw (live 0.1°c, adbd)            |  25.90°c
    [4] thermal_zone0 (battery, 0.01°c, adbd)                    |  25.94°c
    [5] power_supply/battery (0.1°c, adbd)                       |  25.90°c
    [6] dumpsys thermalservice (battery, live hal)               |  25.80°c
    [7] dumpsys battery (cached 0.1°c)                           |  25.90°c

  all readable thermal zones (1 total):
    thermal_zone0   | battery                    |  25.94°c (raw=25942)  <-- batt, near ref
```

---

next: [architecture](ARCHITECTURE.md)

# psycho

thermal recovery utility for the samsung galaxy s24 ultra ultrasonic fingerprint livelock.

## contents

1. [the bug](#the-bug)
2. [published remedies](#published-remedies)
3. [root cause](#root-cause)
4. [secondary kernel traps](#secondary-kernel-traps)
5. [the fix](#the-fix)
6. [usage](#usage)
7. [flags](#flags)
8. [telemetry](#telemetry)
9. [credits](#credits)

---

## the bug

people buy a galaxy s24 ultra, repeat "qualcomm 3d sonic gen 2" from a spec sheet as if marketing copy prevents firmware bugs, and hit the fingerprint setup screen.

during initial setup, the wizard prints:

```text
when you finish setting up your phone, you can try again in settings. make sure the fingerprint sensor is clean and dry.
```

most owners assume it is a minor glitch, peel off an old screen protector, or delete existing templates to start over. once you open settings and attempt registration, the hal fails in one of two ways depending on finger pressure:

1. **light touch:** the instant you tap register, before skin reaches the surface, it prints:

   ```text
   make sure the fingerprint sensor is clean and dry, then try again.
   ```

2. **firm touch:** it displays:

   ```text
   getting fingerprint scanner ready. start registering your fingerprint when you see the icon.
   ```

   then the activity crashes back to the biometrics menu in **36 to 86 ms**. it exits fast enough that you have to record the screen and scrub frame by frame just to read the dialog.

rebooting, wiping the cache partition, scrubbing the glass with a microfiber cloth, factory resetting, and flashing unbranded `xaa` firmware in odin all leave the error untouched. the surface is dry and clean. `dumpsys fingerprint` reports `latest sensor status : 100041` and `m_enroll_template_count == 0`. the firmware is stuck in a loop.

---

## published remedies

searching the web for this error returns five categories of advice. none of them address the livelock, and two of them cause it.

### 1. samsung support, youtube tutorials, and repair shops

official samsung support and the top youtube tutorials prescribe the same four steps:

1. open `settings > security and privacy > biometrics > fingerprints`.
2. delete all registered fingerprints to "clear corrupted biometric data."
3. restart the handset.
4. visit an authorized service center (`ubreakifix`) for an amoled display and motherboard replacement.

step 2 is the exact precondition that latches the livelock.

when an owner calls samsung support after step 2 bricks enrollment, phone reps have instructed users to "tap the screen before pressing register." authorized repair shops run a diagnostic that reads `100041`, conclude the ultrasonic transducer has failed, and quote $250 to $400 to tear off a working 120hz amoled panel because a boolean in `/vendor/lib64/libsfp_sensor.so` is waiting for the template count to reach `1`.

### 2. reddit dermatology and ritual choreography

threads across `r/s24ultra`, `r/galaxys24`, and `r/samsung` recommend:

- licking your thumb, wiping the excess saliva on your shirt, and touching the panel while praying you do not contract an infection
- applying cetaphil moisturizing lotion to your hands before opening settings (until another user reports that "no amount of lotion spit works")
- breathing warm air onto the display glass like a pair of eyeglasses
- rotating the phone through a full 360-degree circle while holding it flat so the sensor "learns to unlock upside down," which is difficult to execute when the activity aborts in 36 ms at 0%
- enabling `display > touch sensitivity`, disabling `display > touch sensitivity`, or toggling `display > touch sensitivity` off and back on (a setting that adjusts capacitive touch gain on the synaptics digitizer and has zero effect on the 35 mhz spi piezoelectric ultrasound transducer)
- waiting 24 hours for the screen protector adhesive to "cure," which occasionally works by accident when the phone cools down to 24°c on a nightstand

### 3. seo troubleshooting blogs

search-optimized repair articles (`asurion`, `dr.fone`, `tenorshare`) offer conflicting physics:

- `asurion` warns that moisture and lotion block the ultrasonic sensor and instructs you to wipe your thumb dry, directly contradicting reddit's saliva-and-lotion protocol, before claiming that enabling face recognition "causes conflicts" with the fingerprint scanner
- `dr.fone` attributes the failure to "electric waves" from wireless chargers disrupting the ultrasonic pulse, missing the fact that wireless charging heats the back coil to 40°c

### 4. forum fatalists and tool purists

the remaining commentary splits into two camps:

- hardware fatalists who insist that any sensor throwing `1001` requires throwing away a $1,300 telephone or buying a new display assembly
- purists who object to using an llm and a python interpreter to decode big-endian kernel device-tree tables over wireless adb, preferring that you either pay $300 for a screen swap or spend four days reading `sec_battery.c` by hand before arriving at the same `struct.unpack(">23i", ...)` call

### 5. the refrigerator method (author's first attempt)

putting the handset inside a household refrigerator also fails, for four separate reasons:

1. a refrigerator is a sealed metal faraday cage that drops `tcpip:5555` wireless adb every 90 seconds.
2. cold shelf air chills the back glass wireless coil to `11.5°c` while the bottom usb-c sub-board next to the fingerprint sensor is still `29.1°c`.
3. pulling a `11.5°c` back glass into room air while the internal soc is `30°c` creates a `+20°c/min` to `+63.2°c/min` thermal rebound, shrinking the `0.90°c` enrollment window to `0.8 seconds`.
4. samsung's fuel-gauge driver permanently logs all-time minimum battery temperature into `/sys/class/power_supply/battery/cisd_data_json` (`"BATT_THM_MIN":"115"`), leaving permanent forensic evidence in non-volatile memory that you stored your telephone next to the milk.

---

## root cause

this livelock comes from samsung's hal conflicting with qualcomm's trustzone calibration check (`qbt4000` / `qfs4008`).

```text
+---------------------------------------------------------------------+
|  user deletes all fingerprints or factory resets handset            |
|  (m_enroll_template_count == 0, latest sensor status = 100041)      |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  samsung hal (libsfp_sensor.so @ 0x784a0) calls cbgePreForceStop()  |
|  disables continuous background estimation (m_bge_mode = 0)         |
|  purges runtime acoustic adaptation bins 1 through 7                |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  qualcomm trustlet (securefp.elf @ 0x4c8eee) falls back to bin 0    |
|  factory baseline calibrated at 23.97°c (+/- 0.50°c window)         |
|  runs qfp_contamination_detection_check() before stage 1 enroll     |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  user taps enroll at normal room / pocket temp (25.2°c to 30.0°c)   |
|  glass acoustic velocity shifts ~1.5 m/s per °c across stack        |
|  trustlet flags phase delay as liquid, grease, or silicone spoof    |
|  aborts in 36 to 86 ms with error 48 (0x30 / vendor 1001)           |
+---------------------------------------------------------------------+
                                   |
                                   v
+---------------------------------------------------------------------+
|  enrollment aborts -> template count remains 0                      |
|  template count == 0 -> cbgePreForceStop() remains latched          |
|  cbgecnt increments in /sys/class/fingerprint/fingerprint/cbgecnt   |
|  permanent livelock across reboots, wipes, and odin reflashes       |
+---------------------------------------------------------------------+
```

### 1. samsung hal: `cbgePreForceStop`

inside `/vendor/lib64/libsfp_sensor.so` (offset `0x784a0`), once `m_enroll_template_count == 0`, samsung's hal runs:

```c
void cbgePreForceStop() {
    m_bge_mode = 0;
    // stops continuous background estimation (cbge)
    // purges runtime acoustic impedance adaptation bins 1-7
}
```

the moment enrolled templates hit zero, continuous background estimation turns off and every dynamic room-temperature adaptation table is purged.

### 2. qualcomm trustzone: `CHECK_CD_BEFORE_ENROLL`

when stage 1 enrollment begins, the trustlet (`securefp.elf`, offset `0x4c8eee`) ignores runtime state and calls:

```c
qfp_contamination_detection_check();
```

it sends an ultrasonic ping through the display stack and compares the return echo against factory baseline `bin 0`, calibrated at **23.97°c**.

acoustic velocity through display glass shifts with temperature (roughly 1.5 m/s per °c across the stack):

- at **25.5°c**, the sensor sits `+1.53°c` above baseline.
- the trustlet reads the resulting echo delay as grease, liquid, or a silicone spoof, increments `/sys/class/fingerprint/fingerprint/cbgecnt`, and aborts with error 48 (`0x30`, mapped to vendor error `1001`).
- you cannot enroll without background calibration, and background calibration stays off until one fingerprint is enrolled.

### 3. the dew-point trap

cooling a phone in front of an air conditioner down to 15°c triggers a second failure. warm room air hits cold glass, forming a thin layer of condensation that scatters the ultrasonic pulse. enrollment throws the same error, except this time moisture is actually present.

---

## secondary kernel traps

even after you know the `23.40°c to 24.30°c` target window, monitoring the phone over standard android interfaces fails due to four hardware and driver quirks:

### 1. `thermal_zone56` is cached for 30 to 3,600 seconds

`/sys/firmware/devicetree/base/samsung_mobile_device/battery/battery,polling_time` decodes to `[10, 30, 30, 30, 3600]` seconds (`[charging, discharging, not_charging, full, sleep]`). while unplugged, `/sys/class/thermal/thermal_zone56/temp` and `/sys/class/power_supply/battery/temp` only refresh once every **30 seconds** (or once per hour in sleep) and quantize to `100 m°c` (`0.1°c`) steps. by the time `thermal_zone56` reports `23.5°c`, the chassis has already crossed `25.5°c`.

### 2. `batt_temp_adc` is cached unless `batt_temp_raw` is read first

in samsung's `sec_battery` driver, reading `/sys/class/power_supply/battery/batt_temp_adc` alone returns the cached `battery->temp_adc` struct integer without querying the spmi vadc. reading `/sys/class/power_supply/battery/batt_temp_raw` forces `sec_bat_get_temperature_by_adc()` to take a fresh 3-sample hardware-averaged vadc reading (`pmk8550:vadc@9000` channel `in_temp_wpc_thm_input`) and updates `batt_temp_adc` in place.

### 3. thermistor geometry vs. oled self-heating

`batt_temp_adc` measures the wireless charging coil (`wpc_thm`) in the center of the back glass. the `qbt4000` / `qfs4008` sensor sits under the bottom of the display at `fod_rect=Rect(572, 2239 - 868, 2535)`, physically adjacent to the bottom usb-c thermistor (`/sys/bus/iio/devices/iio:device0/in_temp_usb_thm_input`).

when the oled panel lights up at normal brightness during enrollment, local heat from the display pushes the bottom pcb past `~25.1°c` after ~50 seconds (around touch 14 to 19), causing the sensor to stop registering touches (`code 1007` or `code 5`) even while the back glass still reads `23.3°c`.

| run | `batt_temp_adc` | `usb_thm_iio` | duration | code | touches | outcome |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `#1` | `23.58°c` | `26.20°c` | `0.089s` | `1001` | `0` | instant `cbge` calibration abort (bottom pcb too warm) |
| `#2` | `23.49°c` | `24.90°c` | `83.32s` | `1007` | `13` | passed stage 1; aborted when bottom pcb drifted > `25.1°c` |
| `#3` | `23.41°c` | `24.50°c` | `68.67s` | `5` | `15` | passed stage 1; stalled at 80% as oled warmed bottom glass |
| `#4` | `23.46°c` | `23.71°c` | `48.10s` | `0` | `20` | `--dim` active; `100041 -> 100040`; template `0 -> 1` saved |
| `#5` | `23.82°c` | `25.31°c` | `51.40s` | `0` | `20` | `status=100040` already unlocked; template `1 -> 2` saved |

*(note: while inspecting `/sys/class/mdnie/mdnie/extra_dim` for hardware oled dimming, we also found that samsung's kernel driver prints `Current dxtra_dim : 0`, alongside nine `/sys/class/` directories for 2011 roccat pc gaming mice.)*

---

## the fix

`recover.py` breaks the livelock by combining four mechanisms:

1. **live `0.001°c` device-tree lut interpolation:** when root (`kernelsu`, `apatch`, `magisk`, or temporary root) is available, `recover.py` reads the 23-point big-endian 32-bit factory ntc tables directly from `/sys/firmware/devicetree/base/samsung_mobile_device/battery/battery,temp_table_{adc,data}` and `battery,usb_temp_table_{adc,data}`. on every tick, it triggers `batt_temp_raw`, reads `batt_temp_adc` and `in_temp_usb_thm_input`, and performs floating-point piecewise linear interpolation (`±0.0026°c` noise std at 5hz, ~121 adc counts per `0.01°c`, zero 30s caching lag).
2. **exponentially weighted least-squares (wls) trajectory:** computes live warming slope (`°c/min`, 6s half-life) to predict both time-to-window (`eta ~Xs`) and residence time inside the `0.90°c` band (`Ys win`), warning ahead of time if a steep thermal rebound will leave less than 8 seconds to enroll.
3. **oled heat suppression (`--dim`):** drops `screen_brightness` to `12` (`screen_brightness_mode 0`) right before launching `android.settings.FINGERPRINT_ENROLL` so the oled panel does not cook the ultrasonic sensor during the 50-second registration sequence, then restores your original brightness and auto-brightness mode on exit.
4. **active-enrollment guard (`EnrollWatcher`):** polls `dumpsys fingerprint` (`Current operation` and `latest sensor status`) plus `/sys/class/fingerprint/fingerprint/cbgecnt` on a background thread. while an enrollment session is actively open on screen, `recover.py` refuses to re-arm or re-fire `am start` if you rest the lower back of the phone on a cool surface to hold the temperature steady.

once a single fingerprint saves (`0 -> 1`), `latest sensor status` flips from `100041` to `100040`, `cbgePreForceStop` disengages, background adaptation bins 1–7 repopulate, and subsequent fingerprints (`1 -> 2`, `2 -> 3`, `3 -> 4`) and daily unlocking work across normal temperatures.

---

## usage

works without root (falling back to `thermal_zone*` / `dumpsys thermalservice`), or with temporary/permanent root (`su`) for uncached `0.001°c` dual-sensor adc readings.

```bash
# 1. connect the phone over usb or wireless adb
adb devices

# 2. run with plain-english hud and automatic oled dimming
python3 recover.py --easy --dim
```

recommended procedure:

1. use an air conditioner vent, fan, or cool room surface (do not use a refrigerator) to bring the phone just under `22.0°c` (`usb` around `23.5°c`).
2. when `recover.py` arms (`<= 22.0°c`), remove the phone from the cold air so it warms gently at `+1°c/min to +4°c/min` instead of rebounding at `+20°c/min`.
3. at the pre-alert (`~0.4°c` or `<= 15s` before `23.40°c`), unlock the lockscreen and keep your passcode ready.
4. at `23.40°c`, `recover.py` dims the oled panel, fires forced waveform haptics (`cmd vibrator_manager synced -f`), and opens `android.settings.FINGERPRINT_ENROLL`.
5. register your finger steadily to 100%. if the hud warns that the sensor is drifting warm mid-enrollment, rest the lower back of the phone lightly against a cool surface while continuing to tap.

---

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

---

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

---

## credits

- samsung firmware engineering for calling `cbgePreForceStop()` when `count == 0`, caching `thermal_zone56` for 3,600 seconds in sleep, logging refrigerator temperatures to `cisd_data`, and spelling `extra_dim` as `dxtra_dim` in the display driver.
- authorized repair centers, seo blogs, and reddit threads for recommending $300 screen replacements, wireless charger electric-wave avoidance, and lotion spit.
- google antigravity & ai studio for reverse engineering the trustlet livelock and decoding the vadc device-tree tables.

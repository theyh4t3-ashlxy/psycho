# published remedies

part of the [psycho docs](README.md). what the internet recommends, and what the author tried.

searching the web for this error returns five categories of advice. none of them address the livelock, and two of them cause it.

## 1. samsung support, youtube tutorials, and repair shops

official samsung support and the top youtube tutorials prescribe the same four steps:

1. open `settings > security and privacy > biometrics > fingerprints`.
2. delete all registered fingerprints to "clear corrupted biometric data."
3. restart the handset.
4. visit an authorized service center (`ubreakifix`) for an amoled display and motherboard replacement.

step 2 is the exact precondition that latches the livelock.

when an owner calls samsung support after step 2 bricks enrollment, phone reps have instructed users to "tap the screen before pressing register." authorized repair shops run a diagnostic that reads `100041`, conclude the ultrasonic transducer has failed, and quote $250 to $400 to tear off a working 120hz amoled panel because a boolean in `/vendor/lib64/libsfp_sensor.so` is waiting for the template count to reach `1`.

## 2. reddit dermatology and ritual choreography

threads across `r/s24ultra`, `r/galaxys24`, and `r/samsung` recommend:

- licking your thumb, wiping the excess saliva on your shirt, and touching the panel while praying you do not contract an infection
- applying cetaphil moisturizing lotion to your hands before opening settings (until another user reports that "no amount of lotion spit works")
- breathing warm air onto the display glass like a pair of eyeglasses
- rotating the phone through a full 360-degree circle while holding it flat so the sensor "learns to unlock upside down," which is difficult to execute when the activity aborts in 36 ms at 0%
- enabling `display > touch sensitivity`, disabling `display > touch sensitivity`, or toggling `display > touch sensitivity` off and back on (a setting that adjusts capacitive touch gain on the synaptics digitizer and has zero effect on the 35 mhz spi piezoelectric ultrasound transducer)
- waiting 24 hours for the screen protector adhesive to "cure," which occasionally works by accident when the phone cools down to 24°c on a nightstand

## 3. seo troubleshooting blogs

search-optimized repair articles (`asurion`, `dr.fone`, `tenorshare`) offer conflicting physics:

- `asurion` warns that moisture and lotion block the ultrasonic sensor and instructs you to wipe your thumb dry, directly contradicting reddit's saliva-and-lotion protocol, before claiming that enabling face recognition "causes conflicts" with the fingerprint scanner
- `dr.fone` attributes the failure to "electric waves" from wireless chargers disrupting the ultrasonic pulse, missing the fact that wireless charging heats the back coil to 40°c

## 4. forum fatalists and tool purists

the remaining commentary splits into two camps:

- hardware fatalists who insist that any sensor throwing `1001` requires throwing away a $1,300 telephone or buying a new display assembly
- purists who object to using an llm and a python interpreter to decode big-endian kernel device-tree tables over wireless adb, preferring that you either pay $300 for a screen swap or spend four days reading `sec_battery.c` by hand before arriving at the same `struct.unpack(">23i", ...)` call

## 5. the refrigerator method (author's first attempt)

putting the handset inside a household refrigerator also fails, for four separate reasons:

1. a refrigerator is a sealed metal faraday cage that drops `tcpip:5555` wireless adb every 90 seconds.
2. cold shelf air chills the back glass wireless coil to `11.5°c` while the bottom usb-c sub-board next to the fingerprint sensor is still `29.1°c`.
3. pulling a `11.5°c` back glass into room air while the internal soc is `30°c` creates a `+20°c/min` to `+63.2°c/min` thermal rebound, shrinking the `0.90°c` enrollment window to `0.8 seconds`.
4. samsung's fuel-gauge driver permanently logs all-time minimum battery temperature into `/sys/class/power_supply/battery/cisd_data_json` (`"BATT_THM_MIN":"115"`), leaving permanent forensic evidence in non-volatile memory that you stored your telephone next to the milk.

---

## the repository you are reading

for completeness, this repository is also a remedy. it is a thermal monitor with a state machine, a device tree table decoder, a wireless adb negotiator, and a fake phone for testing, all built so that an owner can hold a phone near an air conditioner vent and be told when to tap the screen. it comes to roughly 5,900 lines of c, 2,800 lines of python, and some shell scripts pretending to be a samsung. it works, and it remains an unreasonable amount of effort to spend on a boolean.

---

next: [root cause](ROOT-CAUSE.md)

# root cause

part of the [psycho docs](README.md). samsung's hal and qualcomm's trustlet disagree about who goes first.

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

## 1. samsung hal: `cbgePreForceStop`

inside `/vendor/lib64/libsfp_sensor.so` (offset `0x784a0`), once `m_enroll_template_count == 0`, samsung's hal runs:

```c
void cbgePreForceStop() {
    m_bge_mode = 0;
    // stops continuous background estimation (cbge)
    // purges runtime acoustic impedance adaptation bins 1-7
}
```

the moment enrolled templates hit zero, continuous background estimation turns off and every dynamic room-temperature adaptation table is purged.

## 2. qualcomm trustzone: `CHECK_CD_BEFORE_ENROLL`

when stage 1 enrollment begins, the trustlet (`securefp.elf`, offset `0x4c8eee`) ignores runtime state and calls:

```c
qfp_contamination_detection_check();
```

it sends an ultrasonic ping through the display stack and compares the return echo against factory baseline `bin 0`, calibrated at **23.97°c**.

acoustic velocity through display glass shifts with temperature (roughly 1.5 m/s per °c across the stack):

- at **25.5°c**, the sensor sits `+1.53°c` above baseline.
- the trustlet reads the resulting echo delay as grease, liquid, or a silicone spoof, increments `/sys/class/fingerprint/fingerprint/cbgecnt`, and aborts with error 48 (`0x30`, mapped to vendor error `1001`).
- you cannot enroll without background calibration, and background calibration stays off until one fingerprint is enrolled.

## 3. the dew-point trap

cooling a phone in front of an air conditioner down to 15°c triggers a second failure. warm room air hits cold glass, forming a thin layer of condensation that scatters the ultrasonic pulse. enrollment throws the same error, except this time moisture is actually present.

---

next: [secondary kernel traps](KERNEL-TRAPS.md)

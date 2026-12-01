# psycho

thermal recovery script for the samsung galaxy s24 ultra ultrasonic fingerprint livelock.

## contents

1. [the bug](#the-bug)
2. [support and reddit advice](#support-and-reddit-advice)
3. [root cause](#root-cause)
4. [the fix](#the-fix)
5. [usage](#usage)
6. [credits](#credits)

---

## the bug

people buy a galaxy s24 ultra, repeat "qualcomm 3d sonic" from a spec sheet as if marketing copy prevents firmware bugs, and hit the fingerprint setup screen.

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

   then the activity crashes back to the biometrics menu in **36 ms**. it exits fast enough that you have to record the screen and scrub frame by frame just to read the dialog.

rebooting, wiping the cache partition, scrubbing the glass with a microfiber cloth, factory resetting, and flashing `xaa` firmware all leave the error untouched. the surface is dry and clean. the firmware is stuck in a loop.

---

## support and reddit advice

samsung support responds to this failure with four standard steps:

1. open `settings > biometrics > fingerprints`.
2. delete all registered fingerprints.
3. restart the handset.
4. visit an authorized service center for an amoled panel and motherboard replacement.

step 2 is the exact condition that triggers the livelock.

meanwhile, reddit threads for this error recommend:

- licking thumbs before touching the panel to "increase conductivity" on an acoustic ultrasound scanner
- rubbing cetaphil lotion onto the screen
- tapping the top-left corner three times before hitting register because a support rep suggested it
- paying ubreakifix $250 to tear off a working 120hz amoled

customer support does not know what is failing. repair shops do not know either. they swap the board and send an invoice.

---

## root cause

this livelock comes from samsung's hal conflicting with qualcomm's trustzone calibration check.

```text
+-------------------------------------------------------------+
|  user deletes all fingerprints or wipes device              |
|  (m_enroll_template_count == 0)                             |
+-------------------------------------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|  samsung hal calls cbgePreForceStop()                       |
|  disables continuous background estimation when count == 0  |
+-------------------------------------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|  trustzone purges dynamic acoustic adaptation bins 1 to 7   |
|  securefp.elf falls back to factory bin 0 (23.97°c)         |
+-------------------------------------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|  user taps enroll at room temperature (25°c to 28°c)        |
|  temperature shifts acoustic velocity across display glass  |
|  qfp_contamination_detection_check sees phase delay         |
|  aborts in 36 ms with error 48 / vendor 1001                |
+-------------------------------------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|  enrollment aborted -> template count stays 0               |
|  template count stays 0 -> calibration stays disabled       |
|  infinite livelock                                          |
+-------------------------------------------------------------+
```

### 1. samsung hal: `cbgePreForceStop`

inside `/vendor/lib64/libsfp_sensor.so` (offset `0x784a0`), once `m_enroll_template_count == 0`, samsung's hal runs:

```c
void cbgePreForceStop() {
    m_bge_mode = 0;
    // stops continuous background estimation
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
- the trustlet reads the resulting echo delay as grease, liquid, or a silicone spoof and aborts with error 48 (`0x30`, mapped to vendor error `1001`).
- the ui either warns that the scanner is dirty or drops back to the biometrics menu.

you cannot enroll without background calibration, and background calibration stays off until one fingerprint is enrolled.

### 3. the dew-point trap

cooling a phone in front of an air conditioner down to 17°c triggers a second failure. warm room air hits cold glass, forming a thin layer of condensation that scatters the ultrasonic pulse. enrollment throws the same error, except this time moisture is actually present.

---

## the fix

breaking the loop requires holding the panel inside a **0.9°c** band that satisfies two physical bounds:

1. **at least 23.40°c:** warm enough to stay above typical room dew point so condensation does not form.
2. **at most 24.30°c:** close enough to factory `bin 0` (`23.97°c`) to stay inside qualcomm's `+/- 0.5°c` tolerance.

as the chassis warms back up, you get roughly 60 seconds inside that band to register one finger. once `m_enroll_template_count` becomes `1`, `cbgePreForceStop` disengages, background estimation resumes, and normal unlocking works from 0°c to 50°c.

---

## usage

no root access required.

```bash
# 1. clone the repo
git clone https://github.com/theyh4t3-ashlxy/psycho.git
cd psycho

# 2. connect the phone over adb (usb or wireless)
adb devices

# 3. launch the recovery script
python3 recover.py
```

follow the prompts:

1. chill the device below 22°c using an ac vent or a cloth-wrapped ice pack.
2. wipe it dry with a microfiber cloth.
3. set it down at room temperature.
4. `recover.py` polls `/sys/class/thermal/thermal_zone56/temp` in real time. once the frame warms into `23.40°c to 24.30°c`, the script rings the terminal bell and fires the enrollment intent.
5. place your thumb on the sensor and complete registration to 100%. the loop will not return unless all templates are deleted again.

---

## credits

samsung firmware engineering for shipping the livelock. google antigravity for reverse engineering it.

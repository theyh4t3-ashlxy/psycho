# the bug

part of the [psycho docs](README.md). what the failure looks like from the owner's side.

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

next: [published remedies](REMEDIES.md)

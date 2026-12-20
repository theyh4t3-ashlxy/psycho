# secondary kernel traps

part of the [psycho docs](README.md). why the temperature you can read is not the temperature that matters.

even after you know the `23.40°c to 24.30°c` target window, monitoring the phone over standard android interfaces fails due to four hardware and driver quirks:

## 1. `thermal_zone56` is cached for 30 to 3,600 seconds

`/sys/firmware/devicetree/base/samsung_mobile_device/battery/battery,polling_time` decodes to `[10, 30, 30, 30, 3600]` seconds (`[charging, discharging, not_charging, full, sleep]`). while unplugged, `/sys/class/thermal/thermal_zone56/temp` and `/sys/class/power_supply/battery/temp` only refresh once every **30 seconds** (or once per hour in sleep) and quantize to `100 m°c` (`0.1°c`) steps. by the time `thermal_zone56` reports `23.5°c`, the chassis has already crossed `25.5°c`.

## 2. `batt_temp_adc` is cached unless `batt_temp_raw` is read first

in samsung's `sec_battery` driver, reading `/sys/class/power_supply/battery/batt_temp_adc` alone returns the cached `battery->temp_adc` struct integer without querying the spmi vadc. reading `/sys/class/power_supply/battery/batt_temp_raw` forces `sec_bat_get_temperature_by_adc()` to take a fresh 3-sample hardware-averaged vadc reading (`pmk8550:vadc@9000` channel `in_temp_wpc_thm_input`) and updates `batt_temp_adc` in place.

## 3. thermistor geometry vs. oled self-heating

`batt_temp_adc` measures the wireless charging coil (`wpc_thm`) in the center of the back glass. the `qbt4000` / `qfs4008` sensor sits under the bottom of the display at `fod_rect=Rect(572, 2239 - 868, 2535)`, physically adjacent to the bottom usb-c thermistor (`/sys/bus/iio/devices/iio:device0/in_temp_usb_thm_input`).

when the oled panel lights up at normal brightness during enrollment, local heat from the display pushes the bottom pcb past `~25.1°c` after ~50 seconds (around touch 14 to 19), causing the sensor to stop registering touches (`code 1007` or `code 5`) even while the back glass still reads `23.3°c`.

| run | `batt_temp_adc` | `usb_thm_iio` | duration | code | touches | outcome |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `#1` | `23.58°c` | `26.20°c` | `0.089s` | `1001` | `0` | instant `cbge` calibration abort (bottom pcb too warm) |
| `#2` | `23.49°c` | `24.90°c` | `83.32s` | `1007` | `13` | passed stage 1, aborted when bottom pcb drifted > `25.1°c` |
| `#3` | `23.41°c` | `24.50°c` | `68.67s` | `5` | `15` | passed stage 1, stalled at 80% as oled warmed bottom glass |
| `#4` | `23.46°c` | `23.71°c` | `48.10s` | `0` | `20` | `--dim` active, `100041 -> 100040`, template `0 -> 1` saved |
| `#5` | `23.82°c` | `25.31°c` | `51.40s` | `0` | `20` | `status=100040` already unlocked, template `1 -> 2` saved |

*(note: while inspecting `/sys/class/mdnie/mdnie/extra_dim` for hardware oled dimming, we also found that samsung's kernel driver prints `Current dxtra_dim : 0`, alongside nine `/sys/class/` directories for 2011 roccat pc gaming mice.)*

---

next: [the fix](FIX.md)

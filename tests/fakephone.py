# builds a fake phone under a temp dir and drives its temperature on a script
# usage: fakephone.py setup dir, or fakephone.py run dir
import os, struct, sys, time

d = sys.argv[2]
sysd = f"{d}/sys"
bat = f"{sysd}/class/power_supply/battery"

def w(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    open(tmp, "w").write(text)
    os.replace(tmp, path)

def adc_for(temp):
    return int(round(1000 + (30.0 - temp) / 0.005))

def setup():
    os.makedirs(f"{d}/bin", exist_ok=True)
    adc = list(range(1000, 3001, 100))
    data = [int((30.0 - (a - 1000) * 0.005) * 1000) for a in adc]
    dt = f"{sysd}/firmware/devicetree/base/samsung_mobile_device/battery"
    os.makedirs(dt, exist_ok=True)
    for pre in ("temp", "usb_temp"):
        open(f"{dt}/battery,{pre}_table_adc", "wb").write(struct.pack(f">{len(adc)}i", *adc))
        open(f"{dt}/battery,{pre}_table_data", "wb").write(struct.pack(f">{len(data)}i", *data))
    w(f"{bat}/status", "Discharging\n")
    w(f"{bat}/capacity", "80\n")
    w(f"{sysd}/class/power_supply/usb/online", "0\n")
    w(f"{sysd}/class/power_supply/wireless/online", "0\n")
    w(f"{sysd}/class/fingerprint/fingerprint/cbgecnt", "0\n")
    w(f"{sysd}/class/thermal/thermal_zone0/temp", "30000\n")
    w(f"{sysd}/class/thermal/thermal_zone0/type", "battery\n")
    w(f"{d}/fp_count", "2\n")
    drive(26.0)

def drive(temp):
    w(f"{bat}/batt_temp_adc", f"{adc_for(temp)}\n")
    w(f"{bat}/batt_temp_raw", f"{int(temp * 10)}\n")
    w(f"{bat}/temp", f"{int(temp * 10)}\n")
    w(f"{bat}/usb_temp", f"{int((temp - 0.3) * 10)}\n")
    w(f"{sysd}/bus/iio/devices/iio:device0/in_temp_usb_thm_input", f"{adc_for(temp - 0.3)}\n")
    w(f"{sysd}/class/thermal/thermal_zone0/temp", f"{int(temp * 1000)}\n")

def profile(t):
    if t < 4:
        return 26.0 - 1.1 * t
    if t < 6:
        return 21.6
    return min(24.0, 21.6 + 0.5 * (t - 6))

def run():
    t0 = time.time()
    while not os.path.exists(f"{d}/stop"):
        drive(profile(time.time() - t0))
        time.sleep(0.05)

{"setup": setup, "run": run}[sys.argv[1]]()

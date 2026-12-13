#!/usr/bin/env python3
"""
monitors android battery + bottom-pcb (usb_thm) temp in real time over adb
(preferring wireless tcpip:5555), auto-detects kernelsu/temp root, decodes live
high-res samsung dt-lut adc thermistors, tracks qfs4008 calibration faults (cbgecnt),
guards active fingerprint enrollment, supports --easy / --usb-sensor / --dim, and
sends rich pc + phone alerts.
"""

import argparse
import base64
from collections import deque
import csv
from datetime import datetime
import ipaddress
import math
import os
import platform
import queue
import re
import shlex
import shutil
import struct
import subprocess
import sys
import threading
import time

DEFAULT_MIN = 23.40
DEFAULT_MAX = 24.30
DEFAULT_COOL = 22.00
DEFAULT_BASELINE = 23.97
DEFAULT_USB_INTERVAL = 0.2
DEFAULT_WIFI_INTERVAL = 0.4
DEFAULT_DUMPSYS_INTERVAL = 0.5  # hammering dumpsys at 5hz over wifi just makes doze grumpy
TCP_PORT = 5555
NOTIF_TAG = "temp_monitor"

_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
_SPARK_CHARS = "▁▂▃▄▅▆▇█"

_alert_lock = threading.Lock()
_vib_backend = None
_posted_phone_notif = False
_last_alert_thread = None


class Color:
    RESET = "\x1b[0m"
    DIM = "\x1b[2m"
    BOLD = "\x1b[1m"
    CYAN = "\x1b[36m"
    BLUE = "\x1b[34m"
    GREEN = "\x1b[92m"
    YELLOW = "\x1b[93m"
    RED = "\x1b[91m"
    MAGENTA = "\x1b[95m"

    def __init__(self, enabled=True):
        self.enabled = enabled

    def wrap(self, text, *codes):
        if not self.enabled or not codes:
            return text
        return "".join(codes) + text + self.RESET


def configure_console():
    """Ensure UTF-8 output and ANSI support on Windows/Linux terminals."""
    for stream in (sys.stdout, sys.stderr):
        try:
            if hasattr(stream, "reconfigure"):
                stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    if platform.system() == "Windows":
        try:
            os.system("")
        except Exception:
            pass


def run_adb(args, serial=None, timeout=5.0):
    cmd = ["adb"]
    if serial:
        cmd.extend(["-s", serial])
    cmd.extend(args)
    try:
        res = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        return res.returncode, res.stdout.strip(), res.stderr.strip()
    except subprocess.TimeoutExpired:
        return -1, "", "adb timed out"
    except FileNotFoundError:
        return -1, "", "adb not found"


def wrap_root_cmd(cmd_str, root_info):
    if not root_info or root_info["mode"] == "direct":
        return cmd_str
    su_bin = shlex.quote(root_info["bin"])
    if root_info["mode"] == "su_c":
        return f"{su_bin} -c {shlex.quote(cmd_str)}"
    if root_info["mode"] == "su_0":
        return f"{su_bin} 0 sh -c {shlex.quote(cmd_str)}"
    return cmd_str


def run_shell(serial, cmd_str, root_info=None, timeout=5.0):
    wrapped = wrap_root_cmd(cmd_str, root_info)
    return run_adb(["shell", wrapped], serial=serial, timeout=timeout)


def identify_root_manager(serial, root_info):
    detect_cmd = (
        'if [ -d /data/adb/ksu ] || command -v ksud >/dev/null 2>&1; then echo kernelsu; '
        'elif [ -d /data/adb/ap ]; then echo apatch; '
        'elif command -v magisk >/dev/null 2>&1 || [ -d /data/adb/magisk ]; then echo magisk; '
        'else echo root; fi'
    )
    code, out, _ = run_shell(serial, detect_cmd, root_info=root_info, timeout=3.0)
    if code == 0 and out:
        mgr = out.splitlines()[-1].strip().lower()
        if mgr in ("kernelsu", "apatch", "magisk", "root"):
            return mgr
    return "root"


def detect_root(serial, custom_su=None, disabled=False):
    if disabled:
        return None, None

    code, out, _ = run_adb(["shell", "id -u"], serial=serial, timeout=3.0)
    if code == 0 and out.strip() == "0":
        info = {"mode": "direct", "bin": None, "manager": "adbd", "label": "root (adbd uid 0)"}
        return info, None

    candidates = []
    if custom_su:
        candidates.append(custom_su)
    else:
        candidates.append("su")
        probe = (
            'command -v su 2>/dev/null; '
            'for p in /system/bin/su /data/adb/ksu/bin/su /data/adb/ap/bin/su '
            '/data/local/tmp/su /sbin/su /system/xbin/su /vendor/bin/su /debug_ramdisk/su; do '
            '[ -e "$p" ] && echo "$p"; '
            'done'
        )
        code, out, _ = run_adb(["shell", probe], serial=serial, timeout=3.5)
        if code == 0 and out:
            for line in out.splitlines():
                p = line.strip()
                if p and p not in candidates:
                    candidates.append(p)

    denied_hint = None
    for su_bin in candidates:
        q_su = shlex.quote(su_bin)
        for mode, test_cmd in [
            ("su_c", f"{q_su} -c 'id -u'"),
            ("su_0", f"{q_su} 0 sh -c 'id -u'"),
        ]:
            code, out, err = run_adb(["shell", test_cmd], serial=serial, timeout=3.5)
            lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
            if code == 0 and lines and lines[-1] == "0":
                info = {"mode": mode, "bin": su_bin}
                mgr = identify_root_manager(serial, info)
                info["manager"] = mgr
                info["label"] = f"{mgr} root (via {su_bin})"
                return info, None

            combined = f"{out} {err}".lower()
            if "permission denied" in combined or "not allowed" in combined or "denied" in combined:
                denied_hint = f"{su_bin} found but permission denied (grant superuser to shell in kernelsu)"

    return None, denied_hint


def pc_desktop_notify(title, body, urgent=False):
    def _send():
        system = platform.system()
        try:
            if system == "Linux" and shutil.which("notify-send"):
                urg = "critical" if urgent else "normal"
                subprocess.run(
                    ["notify-send", "-u", urg, "-a", "temp_monitor", title, body],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=2.0,
                )
            elif system == "Darwin" and shutil.which("osascript"):
                t_esc = title.replace('"', '\\"')
                b_esc = body.replace('"', '\\"')
                subprocess.run(
                    ["osascript", "-e", f'display notification "{b_esc}" with title "{t_esc}"'],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=2.0,
                )
        except Exception:
            pass

    threading.Thread(target=_send, daemon=True).start()


def pc_alert_sound(urgent=False, title=None, body=None):
    if title and body:
        pc_desktop_notify(title, body, urgent=urgent)

    def _play():
        try:
            sys.stdout.write("\a")
            sys.stdout.flush()
        except Exception:
            pass
        system = platform.system()
        try:
            if system == "Windows":
                import winsound

                beeps = [(1200, 180), (1500, 220), (1800, 300)] if urgent else [(950, 160)]
                for freq, dur in beeps:
                    winsound.Beep(freq, dur)
            elif system == "Darwin":
                sound = "/System/Library/Sounds/Hero.aiff" if urgent else "/System/Library/Sounds/Tink.aiff"
                if os.path.exists(sound):
                    for _ in range(2 if urgent else 1):
                        subprocess.run(["afplay", sound], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                for tool, sound in [
                    ("pw-play", "/usr/share/sounds/freedesktop/stereo/complete.oga"),
                    ("paplay", "/usr/share/sounds/freedesktop/stereo/complete.oga"),
                    ("aplay", "/usr/share/sounds/alsa/Front_Center.wav"),
                ]:
                    if shutil.which(tool) and os.path.exists(sound):
                        subprocess.run([tool, sound], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                        break
        except Exception:
            pass

    threading.Thread(target=_play, daemon=True).start()


def _run_phone_vibrate(serial, pattern):
    global _vib_backend

    patterns = {
        "gentle": [(130, 190), (80, 0), (130, 190)],
        "ready": [(100, 200), (70, 0), (100, 200)],
        "urgent": [(200, 255), (90, 0), (200, 255), (90, 0), (320, 255)],
        "warn": [(220, 240), (100, 0), (220, 240)],
        "cool": [(120, 180), (90, 0), (120, 180)],
        "done": [(90, 210), (70, 0), (170, 255)],
    }
    steps = patterns.get(pattern, patterns["gentle"])
    wf_args = " ".join(f"{dur} {amp}" for dur, amp in steps)
    fallback_ms = 350 if pattern == "urgent" else 180

    backends = [
        ("vm_force_wf", f"cmd vibrator_manager synced -f waveform -a {wf_args}"),
        ("vm_wf", f"cmd vibrator_manager synced waveform -a {wf_args}"),
        ("vm_oneshot", f"cmd vibrator_manager synced oneshot {fallback_ms}"),
        ("legacy", f"cmd vibrator vibrate {fallback_ms} temp_alert"),
    ]

    with _alert_lock:
        preferred = _vib_backend

    if preferred:
        backends.sort(key=lambda item: 0 if item[0] == preferred else 1)

    for name, cmd_str in backends:
        code, out, err = run_adb(["shell", cmd_str], serial=serial, timeout=2.5)
        combined = f"{out} {err}".lower()
        bad = any(w in combined for w in ("unknown", "error", "usage:", "exception", "can't find", "not found"))
        if code == 0 and not bad:
            with _alert_lock:
                _vib_backend = name
            return


def _sanitize_notif_arg(text):
    cleaned = text.strip().lower()
    if cleaned.startswith("-"):
        return f"temp {cleaned}"
    return cleaned


def phone_alert(serial, title, body, pattern="gentle", enabled=True, blocking=False):
    global _posted_phone_notif, _last_alert_thread
    if not enabled or not serial:
        return

    t_low = _sanitize_notif_arg(title)
    b_low = _sanitize_notif_arg(body)

    def _send():
        global _posted_phone_notif
        notif_cmd = (
            f"cmd notification post -S bigtext "
            f"-t {shlex.quote(t_low)} {NOTIF_TAG} {shlex.quote(b_low)}"
        )
        run_adb(["shell", notif_cmd], serial=serial, timeout=2.5)
        with _alert_lock:
            _posted_phone_notif = True
        _run_phone_vibrate(serial, pattern)

    if blocking:
        _send()
    else:
        t = threading.Thread(target=_send, daemon=True)
        with _alert_lock:
            _last_alert_thread = t
            _posted_phone_notif = True
        t.start()


def clear_phone_notif(serial):
    with _alert_lock:
        t = _last_alert_thread
        posted = _posted_phone_notif
    if t and t.is_alive():
        t.join(timeout=1.5)
    if not (posted and serial):
        return
    code, out, err = run_adb(["shell", f"cmd notification cancel {NOTIF_TAG}"], serial=serial, timeout=1.5)
    if code == 0 and "unknown command" not in f"{out} {err}".lower():
        return
    lcode, lout, _ = run_adb(["shell", "cmd notification list"], serial=serial, timeout=2.0)
    if lcode == 0 and lout:
        for line in lout.splitlines():
            key = line.strip()
            if f"|{NOTIF_TAG}|" in key:
                run_adb(["shell", f"cmd notification snooze --for 86400000 {shlex.quote(key)}"], serial=serial, timeout=1.5)


class ScreenDimmer:
    """Optionally dims the OLED screen during enrollment to cut heat over the FP sensor, restoring cleanly on exit."""

    def __init__(self, serial, enabled=False):
        self.serial = serial
        self.enabled = enabled
        self.saved_mode = None
        self.saved_level = None
        self.dimmed = False

    def dim(self, serial=None):
        if not self.enabled or self.dimmed:
            return
        if serial:
            self.serial = serial
        if not self.serial:
            return
        code, out, _ = run_adb(
            [
                "shell",
                'echo "M=$(settings get system screen_brightness_mode 2>/dev/null)"; '
                'echo "B=$(settings get system screen_brightness 2>/dev/null)"',
            ],
            serial=self.serial,
            timeout=2.5,
        )
        if code == 0 and out:
            for line in out.splitlines():
                if line.startswith("M=") and line[2:].strip().isdigit():
                    self.saved_mode = line[2:].strip()
                elif line.startswith("B=") and line[2:].strip().isdigit():
                    self.saved_level = line[2:].strip()
        run_adb(
            [
                "shell",
                "settings put system screen_brightness_mode 0; settings put system screen_brightness 12",
            ],
            serial=self.serial,
            timeout=2.5,
        )
        self.dimmed = True

    def restore(self, serial=None):
        if not self.dimmed:
            return
        target = serial or self.serial
        if not target:
            return
        cmds = []
        if self.saved_level is not None:
            cmds.append(f"settings put system screen_brightness {self.saved_level}")
        if self.saved_mode is not None:
            cmds.append(f"settings put system screen_brightness_mode {self.saved_mode}")
        if cmds:
            run_adb(["shell", "; ".join(cmds)], serial=target, timeout=2.5)
        self.dimmed = False


def parse_phone_alert_state(out):
    def _int_after(prefix):
        m = re.search(rf"^{prefix}=(-?\d+)\s*$", out, re.MULTILINE)
        return int(m.group(1)) if m else None

    def _stream_vol(tag):
        m = re.search(rf"{tag}_START(.*?){tag}_END", out, re.DOTALL)
        if not m:
            return None
        vm = re.search(r"volume is (\d+) in range \[\d+\.\.(\d+)\]", m.group(1))
        return (int(vm.group(1)), int(vm.group(2))) if vm else None

    return {
        "ringer_mode": _int_after("RINGER"),
        "zen_mode": _int_after("ZEN"),
        "all_sound_off": _int_after("ALL_OFF"),
        "vibrate_on": _int_after("VIB_ON"),
        "vib_notif": _int_after("VIB_NOTIF"),
        "vib_ring": _int_after("VIB_RING"),
        "ring_vol": _stream_vol("VOL_RING"),
        "notif_vol": _stream_vol("VOL_NOTIF"),
    }


def format_phone_alert_summary(state):
    rm = state["ringer_mode"]
    zen = state["zen_mode"]
    rv = state["ring_vol"]
    nv = state["notif_vol"]
    vn = state["vib_notif"]
    vr = state["vib_ring"]
    von = state["vibrate_on"]

    rm_names = {0: "silent", 1: "vibrate", 2: "sound"}
    parts = []
    if rm in rm_names:
        parts.append(f"ringer={rm_names[rm]}")
    if rv:
        parts.append(f"ring={rv[0]}/{rv[1]}")
    if nv:
        parts.append(f"notif={nv[0]}/{nv[1]}")
    if vn is not None:
        parts.append(f"vib={vn}")
    elif von is not None:
        parts.append(f"vib={'on' if von else 'off'}")
    if zen is not None and zen > 0:
        parts.append(f"dnd={zen}")

    warnings = []
    if state["all_sound_off"] == 1:
        warnings.append("accessibility 'mute all sounds' is ON (all_sound_off=1) — phone won't make sound")
    if zen is not None and zen > 0:
        warnings.append(f"do not disturb is ON (zen_mode={zen}) — phone banners/sound may be suppressed")

    if rm == 0:
        warnings.append("phone is in SILENT mode — notification won't ding (pc beep + forced buzz only)")
    elif rm == 1:
        warnings.append("phone is in VIBRATE-ONLY mode — notification won't ding (buzz + pc beep only)")
    else:
        zeros = []
        if rv and rv[0] == 0:
            zeros.append(f"ringtone 0/{rv[1]}")
        if nv and nv[0] == 0:
            zeros.append(f"notification 0/{nv[1]}")
        if zeros:
            warnings.append(f"phone volume is all the way down ({', '.join(zeros)})")

    if von == 0:
        warnings.append("master vibration is OFF (vibrate_on=0) — phone buzz may be suppressed")
    elif vn == 0 and (vr is None or vr == 0):
        warnings.append("phone vibration intensity is 0 (ring & notif) — forced buzz may feel weak/off")
    elif vn == 0:
        warnings.append("notification vibration intensity is 0")

    return ", ".join(parts), warnings


def probe_phone_alert_state(serial):
    probe_cmd = (
        'echo "RINGER=$(settings get global mode_ringer 2>/dev/null)"; '
        'echo "ZEN=$(settings get global zen_mode 2>/dev/null)"; '
        'echo "ALL_OFF=$(settings get system all_sound_off 2>/dev/null)"; '
        'echo "VIB_ON=$(settings get system vibrate_on 2>/dev/null)"; '
        'VN=$(settings get system SEM_VIBRATION_NOTIFICATION_INTENSITY 2>/dev/null); '
        'if [ -z "$VN" ] || [ "$VN" = "null" ]; then '
        '  VN=$(settings get system notification_vibration_intensity 2>/dev/null); '
        'fi; '
        'echo "VIB_NOTIF=$VN"; '
        'VR=$(settings get system VIB_RECVCALL_MAGNITUDE 2>/dev/null); '
        'if [ -z "$VR" ] || [ "$VR" = "null" ]; then '
        '  VR=$(settings get system ring_vibration_intensity 2>/dev/null); '
        'fi; '
        'echo "VIB_RING=$VR"; '
        'echo "VOL_RING_START"; cmd media_session volume --stream 2 --get 2>&1; echo "VOL_RING_END"; '
        'echo "VOL_NOTIF_START"; cmd media_session volume --stream 5 --get 2>&1; echo "VOL_NOTIF_END"'
    )
    code, out, _ = run_adb(["shell", probe_cmd], serial=serial, timeout=3.5)
    if code != 0 or not out:
        return None
    return parse_phone_alert_state(out)


def parse_adb_devices_output(out):
    devices = []
    started = False
    for raw_line in out.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if not started:
            if line.lower().startswith("list of devices attached"):
                started = True
            continue
        if line.startswith("*"):
            continue
        parts = line.split()
        if len(parts) >= 2:
            devices.append((parts[0], parts[1], " ".join(parts[2:])))
    return devices


def parse_adb_devices():
    code, out, _ = run_adb(["devices", "-l"], timeout=4.0)
    if code != 0:
        return []
    return parse_adb_devices_output(out)


def split_host_port(text, default_port=TCP_PORT):
    text = text.strip()
    if not text:
        return None, None
    if text.startswith("["):
        m = re.match(r"^\[([^\]]+)\](?::(\d+))?$", text)
        if not m:
            return None, None
        host, port_s = m.group(1), m.group(2)
    elif text.count(":") == 1:
        host, port_s = text.split(":", 1)
    else:
        host, port_s = text, None

    try:
        ip = str(ipaddress.ip_address(host))
    except ValueError:
        return None, None

    if port_s is None:
        return ip, default_port
    if not port_s.isdigit():
        return None, None
    port = int(port_s)
    if not (1 <= port <= 65535):
        return None, None
    return ip, port


def format_tcp_target(ip, port=TCP_PORT):
    return f"[{ip}]:{port}" if ":" in ip else f"{ip}:{port}"


def is_tcp_serial(serial):
    if not serial:
        return False
    ip, port = split_host_port(serial, default_port=None)
    return ip is not None and port is not None


def is_wireless_serial(serial):
    return bool(serial) and (is_tcp_serial(serial) or "._adb-tls-connect._tcp" in serial)


def is_phone_responsive(serial, tries=2):
    for attempt in range(tries):
        code, out, _ = run_adb(["shell", "echo", "ok"], serial=serial, timeout=3.0)
        if code == 0 and out.strip() == "ok":
            return True
        if attempt < tries - 1:
            time.sleep(0.35)
    return False


def get_hw_serial(serial):
    code, out, _ = run_adb(["shell", "getprop", "ro.serialno"], serial=serial, timeout=3.0)
    return out.strip() if code == 0 and out.strip() else None


def probe_device_info(serial):
    probe_cmd = (
        'echo "HW=$(getprop ro.serialno)"; '
        'echo "DEV=$(settings get global device_name 2>/dev/null)"; '
        'echo "MKT=$(getprop ro.product.marketname)"; '
        'echo "MAN=$(getprop ro.product.manufacturer)"; '
        'echo "MOD=$(getprop ro.product.model)"; '
        'echo "REL=$(getprop ro.build.version.release)"; '
        'BAT=$(cat /sys/class/power_supply/battery/capacity 2>/dev/null); '
        '[ -z "$BAT" ] && BAT=$(dumpsys battery 2>/dev/null | sed -n "s/^[[:space:]]*level:[[:space:]]*\\([0-9][0-9]*\\).*/\\1/p" | head -n 1); '
        'echo "BAT=$BAT"'
    )
    code, out, _ = run_adb(["shell", probe_cmd], serial=serial, timeout=3.5)
    info = {}
    if code == 0 and out:
        for line in out.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                v = v.strip()
                if v and v.lower() != "null":
                    info[k.strip()] = v

    model = info.get("MKT") or info.get("MOD") or "android device"
    manuf = info.get("MAN", "")
    if manuf and not model.lower().startswith(manuf.lower()):
        model = f"{manuf.lower()} {model.lower()}"
    else:
        model = model.lower()

    dev_name = info.get("DEV")
    if dev_name and dev_name.lower() != model and dev_name.lower() != info.get("MOD", "").lower():
        label = f"{dev_name.lower()} ({model})"
    else:
        label = model

    bat_pct = int(info["BAT"]) if info.get("BAT", "").isdigit() else None
    extras = []
    if info.get("REL"):
        extras.append(f"android {info['REL']}")
    if bat_pct is not None:
        extras.append(f"{bat_pct}%")
    if extras:
        label = f"{label} — {', '.join(extras)}"

    return {
        "hw_serial": info.get("HW") or serial,
        "label": label,
        "battery_pct": bat_pct,
    }


def get_wifi_ips(serial):
    code, out, _ = run_adb(["shell", "ip", "-4", "-o", "addr", "show"], serial=serial, timeout=4.0)
    if code != 0 or not out:
        return []

    ignored_prefixes = ("lo", "tun", "rmnet", "ccmni", "dummy", "v4-", "sit", "p2p")
    candidates = []
    for line in out.splitlines():
        m = re.match(r"^\d+:\s+(\S+)\s+inet\s+(\d+\.\d+\.\d+\.\d+)/", line.strip())
        if not m:
            continue
        iface, ip = m.group(1), m.group(2)
        if iface.startswith(ignored_prefixes) or ip.startswith("127."):
            continue
        priority = 0 if iface.startswith(("wlan", "wifi", "swlan")) else 1
        candidates.append((priority, iface, ip))

    candidates.sort()
    return [(iface, ip) for _, iface, ip in candidates]


def connect_tcp(target, retries=4):
    st_code, state, _ = run_adb(["get-state"], serial=target, timeout=2.0)
    if st_code == 0 and state == "device" and is_phone_responsive(target, tries=1):
        return True

    run_adb(["disconnect", target], timeout=3.0)
    for attempt in range(retries):
        code, out, err = run_adb(["connect", target], timeout=3.0)
        combined = f"{out} {err}".lower()
        if code == 0 and ("connected to" in combined or "already connected" in combined):
            st_code, state, _ = run_adb(["get-state"], serial=target, timeout=2.5)
            if st_code == 0 and state == "device":
                return True
        if attempt < retries - 1:
            time.sleep(0.8)
    return False


def setup_tcpip(serial, preferred_ip=None):
    was_usb = not is_wireless_serial(serial)
    if is_tcp_serial(serial):
        ip, port = split_host_port(serial)
        if port == TCP_PORT:
            return serial, ip, True

    target_port = TCP_PORT
    if preferred_ip:
        p_ip, p_port = split_host_port(preferred_ip, default_port=TCP_PORT)
        if p_ip:
            ips = [("manual", p_ip)]
            target_port = p_port
        else:
            ips = get_wifi_ips(serial)
    else:
        ips = get_wifi_ips(serial)

    if not ips:
        print("[!] couldn't find a wifi ip on the phone (wifi off?) — staying on current connection.")
        return serial, None, is_wireless_serial(serial)

    existing = {s for s, st, _ in parse_adb_devices() if st == "device"}
    for _, ip in ips:
        target = format_tcp_target(ip, target_port)
        if target in existing:
            print(f"[*] wireless adb already active on {target}")
            return target, ip, True

    print(f"[*] enabling adb over tcp/ip on port {target_port}...")
    code, _, err = run_adb(["tcpip", str(target_port)], serial=serial, timeout=6.0)
    if code != 0:
        print(f"[!] failed to enable tcpip {target_port} ({(err or 'unknown error').lower()}) — staying on current connection.")
        return serial, None, is_wireless_serial(serial)

    time.sleep(1.5)

    for iface, ip in ips:
        target = format_tcp_target(ip, target_port)
        print(f"[*] connecting to {target} ({iface})...")
        if connect_tcp(target, retries=5):
            if was_usb:
                print(f"[*] locked onto wireless adb ({target}) — unplug usb now so charging doesn't warm the battery.")
            else:
                print(f"[*] switched to persistent wireless adb ({target}).")
            return target, ip, True

    print(f"[!] couldn't reach port {target_port} over wifi (different subnet, firewall, or ap isolation?).")
    print("[*] waiting for original connection to come back...")
    for _ in range(10):
        st_code, state, _ = run_adb(["get-state"], serial=serial, timeout=2.0)
        if st_code == 0 and state == "device":
            return serial, None, is_wireless_serial(serial)
        time.sleep(0.5)
    return serial, None, is_wireless_serial(serial)


def build_device_choices(force_usb=False):
    raw = parse_adb_devices()
    grouped = {}
    problems = []

    for serial, state, details in raw:
        if state != "device":
            problems.append((serial, state, details))
            continue

        info = probe_device_info(serial)
        key = info["hw_serial"]
        if key not in grouped:
            grouped[key] = {
                "hw_serial": key,
                "label": info["label"],
                "usb": None,
                "tcp": None,
            }
        if is_wireless_serial(serial):
            if grouped[key]["tcp"] is None or is_tcp_serial(serial):
                grouped[key]["tcp"] = serial
        else:
            grouped[key]["usb"] = serial

    choices = []
    for entry in grouped.values():
        if entry["tcp"] and entry["usb"]:
            chosen = entry["usb"] if force_usb else entry["tcp"]
            transport = f"usb + wifi ({entry['tcp']})"
        elif entry["tcp"]:
            chosen = entry["tcp"]
            transport = f"wifi ({entry['tcp']})"
        else:
            chosen = entry["usb"]
            transport = f"usb ({entry['usb']})"

        choices.append({
            "serial": chosen,
            "hw_serial": entry["hw_serial"],
            "label": entry["label"],
            "transport": transport,
        })

    return choices, problems


def pick_device(explicit_serial=None, preferred_ip=None, force_usb=False, force_pick=False):
    if not shutil.which("adb"):
        print("[!] adb not found in path. install android platform-tools first.")
        sys.exit(1)

    if explicit_serial:
        if is_tcp_serial(explicit_serial):
            connect_tcp(explicit_serial, retries=2)
        st_code, state, err = run_adb(["get-state"], serial=explicit_serial, timeout=3.0)
        if st_code == 0 and state == "device":
            return explicit_serial
        print(f"[!] specified device {explicit_serial} isn't ready ({(err or state or 'not found').lower()}).")
        sys.exit(1)

    if preferred_ip:
        ip, port = split_host_port(preferred_ip, default_port=TCP_PORT)
        if not ip:
            print(f"[!] invalid --ip value: {preferred_ip}")
            sys.exit(1)
        target = format_tcp_target(ip, port)
        print(f"[*] trying direct connect to {target}...")
        if connect_tcp(target, retries=3):
            return target
        print(f"[!] couldn't reach {target}, scanning connected devices instead...")

    warned_empty = False
    while True:
        choices, problems = build_device_choices(force_usb=force_usb)

        if not choices and not problems:
            if not warned_empty:
                print("[*] no adb devices yet — plug your phone in via usb with debugging on (or pass --ip <addr>)...")
                warned_empty = True
            time.sleep(0.8)
            continue

        if len(choices) == 1 and not problems and not force_pick:
            dev = choices[0]
            print(f"[*] found {dev['label']} via {dev['transport']} — using it automatically.")
            return dev["serial"]

        if not sys.stdin.isatty():
            if len(choices) == 1:
                return choices[0]["serial"]
            print("[!] multiple or unready devices in non-interactive mode; pass --serial <id>.")
            sys.exit(1)

        print("\n[*] devices found:")
        for idx, dev in enumerate(choices, start=1):
            print(f"  [{idx}] {dev['label']}  |  {dev['transport']}")

        for serial, state, _ in problems:
            if state == "unauthorized":
                hint = "unauthorized — tap 'allow' on your phone, then hit r"
            elif state == "offline":
                hint = "offline — unplug/replug or type its ip to reconnect"
            else:
                hint = state.lower()
            print(f"  [!] {serial}  |  {hint}")

        if not choices:
            prompt = "\nno ready phones yet — press enter/r to refresh, or type a wifi ip: "
        elif len(choices) == 1:
            prompt = "\nwhich phone is yours? [enter=1 / r=refresh / ip]: "
        else:
            prompt = f"\nwhich phone is yours? [1-{len(choices)} / r=refresh / ip]: "

        try:
            ans = input(prompt).strip()
        except EOFError:
            if choices:
                return choices[0]["serial"]
            sys.exit(1)

        if ans == "" and len(choices) == 1:
            return choices[0]["serial"]

        if ans.lower() in ("r", "refresh", ""):
            warned_empty = False
            continue

        if ans.isdigit():
            pick = int(ans)
            if 1 <= pick <= len(choices):
                return choices[pick - 1]["serial"]
            print(f"[!] pick a number between 1 and {len(choices)}.")
            continue

        ip, port = split_host_port(ans, default_port=TCP_PORT)
        if ip:
            target = format_tcp_target(ip, port)
            print(f"[*] connecting to {target}...")
            if connect_tcp(target, retries=3):
                return target
            print(f"[!] couldn't connect to {target} (make sure tcpip {port} is enabled on it).")
            continue

        print("[!] didn't recognize that — type a number, 'r' to refresh, or an ip like 192.168.1.42.")


def decode_dt_be32(b64_text):
    raw = base64.b64decode("".join(b64_text.split()))
    if not raw or len(raw) % 4 != 0:
        return None
    return list(struct.unpack(f">{len(raw) // 4}i", raw))


def build_adc_lut(adc_vals, data_vals):
    """Build a normalized ascending-(adc, temp_c) lookup table from DT arrays."""
    if not adc_vals or not data_vals or len(adc_vals) != len(data_vals) or len(adc_vals) < 4:
        return None
    max_abs_t = max(abs(t) for t in data_vals)
    t_scale = 1000.0 if max_abs_t >= 5000 else (10.0 if max_abs_t >= 150 else 1.0)
    pairs = sorted((float(a), float(t) / t_scale) for a, t in zip(adc_vals, data_vals))
    if any(pairs[i][0] >= pairs[i + 1][0] for i in range(len(pairs) - 1)):
        return None
    return pairs


def interpolate_adc_lut(adc_val, lut):
    """Exact piecewise linear interpolation matching sec_battery NTC LUT at full float precision."""
    if adc_val <= lut[0][0]:
        return lut[0][1]
    if adc_val >= lut[-1][0]:
        return lut[-1][1]
    lo, hi = 0, len(lut) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if lut[mid][0] <= adc_val:
            lo = mid
        else:
            hi = mid
    a0, t0 = lut[lo]
    a1, t1 = lut[hi]
    return t0 + ((adc_val - a0) / (a1 - a0)) * (t1 - t0)


def probe_samsung_live_sensors(serial, root_info=None, ref_temp=None, prefer_usb_sensor=False):
    """
    Probes Samsung's LIVE hardware VADC thermistors + exact Device Tree calibration tables:
      1) batt_temp_adc (triggered via batt_temp_raw) + DT LUT -> live ~0.003°C std (back WPC coil)
      2) iio:device*/in_temp_usb_thm_input + DT USB LUT -> live ~0.003°C std (bottom PCB right next to QFS4008 FP!)
      3) batt_temp_raw -> live 0.1°C fallback
    """
    found = []
    root_tag = f", {root_info['manager']}" if root_info else ""

    probe_cmd = (
        'ADC_PATH=/sys/class/power_supply/battery/batt_temp_adc; '
        'RAW_PATH=/sys/class/power_supply/battery/batt_temp_raw; '
        'USB_IIO=$(ls /sys/bus/iio/devices/iio:device*/in_temp_usb_thm_input 2>/dev/null | head -n 1); '
        'USB_SYS=/sys/class/power_supply/battery/usb_temp; '
        'DT_DIR=/sys/firmware/devicetree/base/samsung_mobile_device/battery; '
        'if [ ! -f "$DT_DIR/battery,temp_table_adc" ]; then '
        '  FOUND=$(find /sys/firmware/devicetree/base -maxdepth 4 -name "battery,temp_table_adc" 2>/dev/null | head -n 1); '
        '  [ -n "$FOUND" ] && DT_DIR=${FOUND%/*}; '
        'fi; '
        'RAW=$(cat "$RAW_PATH" 2>/dev/null); [ -z "$RAW" ] && RAW=$(cat "$RAW_PATH" 2>/dev/null); '
        'ADC=$(cat "$ADC_PATH" 2>/dev/null); [ -z "$ADC" ] && ADC=$(cat "$ADC_PATH" 2>/dev/null); '
        'UIIO=""; [ -n "$USB_IIO" ] && UIIO=$(cat "$USB_IIO" 2>/dev/null); '
        'USYS=$(cat "$USB_SYS" 2>/dev/null); '
        'echo "RAW=$RAW"; '
        'echo "ADC=$ADC"; '
        'echo "USB_IIO_PATH=$USB_IIO"; '
        'echo "UIIO=$UIIO"; '
        'echo "USYS=$USYS"; '
        'if [ -f "$DT_DIR/battery,temp_table_adc" ] && [ -f "$DT_DIR/battery,temp_table_data" ]; then '
        '  echo "LUT_ADC=$(base64 "$DT_DIR/battery,temp_table_adc" 2>/dev/null | tr -d "\\r\\n")"; '
        '  echo "LUT_DATA=$(base64 "$DT_DIR/battery,temp_table_data" 2>/dev/null | tr -d "\\r\\n")"; '
        'fi; '
        'if [ -f "$DT_DIR/battery,usb_temp_table_adc" ] && [ -f "$DT_DIR/battery,usb_temp_table_data" ]; then '
        '  echo "ULUT_ADC=$(base64 "$DT_DIR/battery,usb_temp_table_adc" 2>/dev/null | tr -d "\\r\\n")"; '
        '  echo "ULUT_DATA=$(base64 "$DT_DIR/battery,usb_temp_table_data" 2>/dev/null | tr -d "\\r\\n")"; '
        'fi'
    )
    code, out, _ = run_shell(serial, probe_cmd, root_info=root_info, timeout=4.5)
    if code != 0 or not out:
        return found

    kv = {}
    for line in out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            kv[k.strip()] = v.strip()

    has_raw_trigger = bool(kv.get("RAW"))
    batt_lut = None
    batt_temp = None
    if kv.get("ADC") and kv.get("LUT_ADC") and kv.get("LUT_DATA"):
        try:
            adc_now = float(kv["ADC"])
            lut = build_adc_lut(decode_dt_be32(kv["LUT_ADC"]), decode_dt_be32(kv["LUT_DATA"]))
            if lut:
                t = interpolate_adc_lut(adc_now, lut)
                if -20.0 <= t <= 85.0 and (ref_temp is None or abs(t - ref_temp) <= 10.0):
                    batt_lut = lut
                    batt_temp = t
        except Exception:
            pass

    usb_iio_path = kv.get("USB_IIO_PATH") or None
    usb_lut = None
    usb_temp = None
    if usb_iio_path and kv.get("UIIO") and kv.get("ULUT_ADC") and kv.get("ULUT_DATA"):
        try:
            u_now = float(kv["UIIO"])
            ulut = build_adc_lut(decode_dt_be32(kv["ULUT_ADC"]), decode_dt_be32(kv["ULUT_DATA"]))
            if ulut:
                ut = interpolate_adc_lut(u_now, ulut)
                if -20.0 <= ut <= 85.0:
                    usb_lut = ulut
                    usb_temp = ut
        except Exception:
            pass

    usb_aux_path = usb_iio_path if usb_lut else ("/sys/class/power_supply/battery/usb_temp" if kv.get("USYS") else None)
    usb_aux_lut = usb_lut if usb_lut else None

    batt_sensor = None
    if batt_lut is not None:
        batt_sensor = {
            "mode": "sysfs_lut",
            "path": "/sys/class/power_supply/battery/batt_temp_adc",
            "trigger_path": "/sys/class/power_supply/battery/batt_temp_raw" if has_raw_trigger else None,
            "aux_path": usb_aux_path,
            "aux_trigger_path": None,
            "aux_lut": usb_aux_lut,
            "aux_label": "usb",
            "scale": 1.0,
            "lut": batt_lut,
            "hal_name": None,
            "use_root": bool(root_info),
            "temp": batt_temp,
            "zone": None,
            "label": f"batt_temp_adc (live 0.001°c dt-lut{root_tag})",
        }

    usb_sensor = None
    if usb_lut is not None:
        usb_sensor = {
            "mode": "sysfs_lut",
            "path": usb_iio_path,
            "trigger_path": None,
            "aux_path": "/sys/class/power_supply/battery/batt_temp_adc" if batt_lut else None,
            "aux_trigger_path": "/sys/class/power_supply/battery/batt_temp_raw" if (batt_lut and has_raw_trigger) else None,
            "aux_lut": batt_lut,
            "aux_label": "batt",
            "scale": 1.0,
            "lut": usb_lut,
            "hal_name": None,
            "use_root": bool(root_info),
            "temp": usb_temp,
            "zone": None,
            "label": f"usb_thm_iio (live 0.001°c bottom-pcb dt-lut{root_tag})",
        }

    if prefer_usb_sensor:
        if usb_sensor:
            found.append(usb_sensor)
        if batt_sensor:
            found.append(batt_sensor)
    else:
        if batt_sensor:
            found.append(batt_sensor)
        if usb_sensor:
            found.append(usb_sensor)

    if kv.get("RAW"):
        try:
            raw_v = float(kv["RAW"])
            scale = infer_scale(raw_v, default_scale=10.0, ref_temp=ref_temp, is_power_supply=True)
            temp = raw_v / scale
            if -20.0 <= temp <= 85.0 and abs(temp) >= 0.05 and (ref_temp is None or abs(temp - ref_temp) <= 10.0):
                found.append({
                    "mode": "sysfs",
                    "path": "/sys/class/power_supply/battery/batt_temp_raw",
                    "trigger_path": None,
                    "aux_path": usb_aux_path,
                    "aux_trigger_path": None,
                    "aux_lut": usb_aux_lut,
                    "aux_label": "usb",
                    "scale": scale,
                    "lut": None,
                    "hal_name": None,
                    "use_root": bool(root_info),
                    "temp": temp,
                    "zone": None,
                    "label": f"power_supply/batt_temp_raw (live {scale_resolution_label(scale)}{root_tag})",
                })
        except ValueError:
            pass

    return found


def infer_scale(raw_val, default_scale=1000.0, ref_temp=None, is_power_supply=False):
    abs_v = abs(raw_val)
    if abs_v == 0:
        return default_scale

    if abs(raw_val - round(raw_val)) > 1e-6 and abs_v < 150:
        return 1.0

    if is_power_supply:
        if abs_v >= 1_000_000:
            return 1_000_000.0
        if abs_v >= 5000:
            return 1000.0
        if abs_v >= 1000:
            if ref_temp is not None and abs(raw_val / 100.0 - ref_temp) < abs(raw_val / 1000.0 - ref_temp):
                return 100.0
            return 1000.0
        return 10.0

    if abs_v >= 1_000_000:
        return 1_000_000.0
    if abs_v >= 5000:
        return 1000.0
    if abs_v >= 1000:
        if ref_temp is not None:
            if abs(raw_val / 1000.0 - ref_temp) <= abs(raw_val / 100.0 - ref_temp):
                return 1000.0
            return 100.0
        return 1000.0
    if abs_v >= 100:
        if ref_temp is not None and ref_temp < 4.0 and abs(raw_val / 1000.0 - ref_temp) < abs(raw_val / 10.0 - ref_temp):
            return 1000.0
        return 10.0
    if ref_temp is not None and ref_temp < 12.0:
        if abs(raw_val / 10.0 - ref_temp) < abs(raw_val - ref_temp):
            return 10.0
    if abs_v > 85:
        return 10.0
    return 1.0


def scale_resolution_label(scale, raw_val=None):
    if scale >= 1000.0:
        if raw_val is not None and abs(raw_val - round(raw_val)) < 1e-6 and int(round(raw_val)) % 100 == 0:
            return "0.1°c"
        return "0.01°c"
    if scale >= 100.0:
        return "0.01°c"
    if scale >= 10.0:
        return "0.1°c"
    return "1°c"


def get_battery_snapshot(serial):
    code, out, _ = run_adb(["shell", "dumpsys", "battery"], serial=serial, timeout=3.5)
    snap = {"temp": None, "level": None, "charger": None}
    if code != 0 or not out:
        return snap

    tm = re.search(r"temperature:\s*(-?\d+)", out)
    if tm:
        val = int(tm.group(1)) / 10.0
        if -15.0 <= val <= 80.0 and abs(val) >= 0.1:
            snap["temp"] = val

    lm = re.search(r"level:\s*(\d+)", out)
    if lm:
        snap["level"] = int(lm.group(1))

    if re.search(r"Wireless powered:\s*true", out, re.IGNORECASE):
        snap["charger"] = "wireless"
    elif re.search(r"USB powered:\s*true", out, re.IGNORECASE):
        snap["charger"] = "usb"
    elif re.search(r"AC powered:\s*true", out, re.IGNORECASE):
        snap["charger"] = "ac"

    return snap


def parse_thermalservice_temp(payload, preferred_name=None, ref_temp=None):
    section = payload
    hal_idx = payload.find("Current temperatures from HAL:")
    if hal_idx != -1:
        section = payload[hal_idx:]
        end_idx = section.find("Current cooling devices")
        if end_idx != -1:
            section = section[:end_idx]

    exact_names = {"bat", "batt", "battery", "sec-battery", "batt-therm", "battery_therm", "batt_therm"}
    bad_words = ("subbat", "sub_bat", "sub-bat", "chg", "charger", "usb", "wls", "wireless", "vbat", "virtual", "dummy")

    candidates = []
    for block in re.findall(r"Temperature\{([^}]+)\}", section):
        vm = re.search(r"mValue=([-0-9.a-zA-Z]+)", block)
        tm = re.search(r"mType=(\d+)", block)
        nm = re.search(r"mName=([^,\s}]+)", block)
        if not (vm and tm):
            continue
        try:
            val = float(vm.group(1))
        except ValueError:
            continue
        if math.isnan(val) or math.isinf(val) or not (-20.0 <= val <= 85.0):
            continue

        name = nm.group(1) if nm else "unknown"
        if preferred_name is not None:
            if name == preferred_name:
                return val, name
            continue

        if abs(val) < 0.05:
            continue

        low = name.lower()
        if any(b in low for b in bad_words):
            continue

        m_type = int(tm.group(1))
        if m_type == 2:
            prio = 0 if low in exact_names else 1
        elif "batt" in low or low == "bat":
            prio = 2
        else:
            continue

        diff = abs(val - ref_temp) if ref_temp is not None else 0.0
        if ref_temp is not None and diff > 10.0:
            continue

        candidates.append((prio, diff, name, val))

    if not candidates:
        return None, None
    candidates.sort()
    _, _, best_name, best_val = candidates[0]
    return best_val, best_name


def probe_all_thermal_zones(serial, root_info=None, ref_temp=None):
    scan_cmd = (
        'set -- /sys/class/thermal/thermal_zone*; '
        'if [ -e "$1" ]; then '
        'for z in "$@"; do '
        'v=$(cat "$z/temp" 2>/dev/null); '
        'if [ -n "$v" ]; then '
        't=$(cat "$z/type" 2>/dev/null); '
        'n=${z##*thermal_zone}; '
        'echo "$n|${t:-unknown}|$v"; '
        'fi; '
        'done; '
        'else '
        'i=0; while [ $i -lt 200 ]; do '
        'z="/sys/class/thermal/thermal_zone$i"; '
        'v=$(cat "$z/temp" 2>/dev/null); '
        'if [ -n "$v" ]; then '
        't=$(cat "$z/type" 2>/dev/null); '
        'echo "$i|${t:-unknown}|$v"; '
        'fi; '
        'i=$((i + 1)); '
        'done; '
        'fi'
    )
    code, out, _ = run_shell(serial, scan_cmd, root_info=root_info, timeout=8.0)
    results = []
    if code == 0 and out:
        for line in out.splitlines():
            if "|" not in line:
                continue
            znum_s, rest = line.split("|", 1)
            if "|" not in rest:
                continue
            ztype, raw_s = rest.rsplit("|", 1)
            try:
                znum = int(znum_s.strip())
                raw = float(raw_s.strip())
            except ValueError:
                continue
            ztype = ztype.strip()
            scale = infer_scale(raw, default_scale=1000.0, ref_temp=ref_temp)
            temp = raw / scale
            if -20.0 <= temp <= 85.0:
                results.append({
                    "zone": znum,
                    "type": ztype,
                    "raw": raw,
                    "scale": scale,
                    "temp": temp,
                })
    results.sort(key=lambda z: z["zone"])
    return results


def zone_to_sensor(z, root_info=None, suffix=""):
    res_str = scale_resolution_label(z["scale"], raw_val=z.get("raw"))
    root_tag = f", {root_info['manager']}" if root_info else ""
    extra = f", {suffix}" if suffix else ""
    return {
        "mode": "sysfs",
        "path": f"/sys/class/thermal/thermal_zone{z['zone']}/temp",
        "trigger_path": None,
        "aux_path": None,
        "aux_trigger_path": None,
        "aux_lut": None,
        "aux_label": None,
        "scale": z["scale"],
        "lut": None,
        "hal_name": None,
        "use_root": bool(root_info),
        "temp": z["temp"],
        "zone": z["zone"],
        "label": f"thermal_zone{z['zone']} ({z['type'].lower()}, {res_str}{root_tag}{extra})",
    }


def collect_sensor_candidates(serial, root_info=None, prefer_usb_sensor=False):
    snap = get_battery_snapshot(serial)
    ref_temp = snap["temp"]
    all_zones = probe_all_thermal_zones(serial, root_info=root_info, ref_temp=ref_temp)

    candidates = probe_samsung_live_sensors(
        serial, root_info=root_info, ref_temp=ref_temp, prefer_usb_sensor=prefer_usb_sensor
    )

    exact_names = {"battery", "batt", "bat", "bms", "battery_therm", "batt_therm", "battery-therm", "batt-therm", "sec-battery", "main-battery"}
    bad_words = ("subbat", "sub_bat", "sub-bat", "chg", "charger", "usb", "wls", "wireless", "vbat", "ic", "quiet", "skin", "virtual", "dummy")

    scored_zones = []
    for z in all_zones:
        if abs(z["temp"]) < 0.05:
            continue
        low = z["type"].lower()
        if any(b in low for b in bad_words):
            continue

        diff = abs(z["temp"] - ref_temp) if ref_temp is not None else 0.0
        if ref_temp is not None and diff > 10.0:
            continue

        is_true_high_res = 0 if scale_resolution_label(z["scale"], z["raw"]) == "0.01°c" else 1
        if low in exact_names:
            scored_zones.append((0, is_true_high_res, diff, z["zone"], z))
        elif "batt" in low or "bms" in low or low == "bat":
            scored_zones.append((1, is_true_high_res, diff, z["zone"], z))

    scored_zones.sort(key=lambda item: (item[0], item[1], item[2], item[3]))
    candidates.extend(zone_to_sensor(item[4], root_info=root_info) for item in scored_zones)

    ps_path = "/sys/class/power_supply/battery/temp"
    code, val, _ = run_shell(serial, f'cat "{ps_path}" 2>/dev/null', root_info=root_info, timeout=3.0)
    if code == 0 and val:
        try:
            raw = float(val.splitlines()[0].strip())
            scale = infer_scale(raw, default_scale=10.0, ref_temp=ref_temp, is_power_supply=True)
            temp = raw / scale
            if -20.0 <= temp <= 85.0 and abs(temp) >= 0.05:
                root_tag = f", {root_info['manager']}" if root_info else ""
                res_str = scale_resolution_label(scale, raw_val=raw)
                candidates.append({
                    "mode": "sysfs",
                    "path": ps_path,
                    "trigger_path": None,
                    "aux_path": None,
                    "aux_trigger_path": None,
                    "aux_lut": None,
                    "aux_label": None,
                    "scale": scale,
                    "lut": None,
                    "hal_name": None,
                    "use_root": bool(root_info),
                    "temp": temp,
                    "zone": None,
                    "label": f"power_supply/battery ({res_str}{root_tag})",
                })
        except ValueError:
            pass

    code, ts_out, _ = run_adb(["shell", "dumpsys thermalservice"], serial=serial, timeout=4.0)
    if code == 0 and ts_out:
        temp, name = parse_thermalservice_temp(ts_out, ref_temp=ref_temp)
        if temp is not None:
            candidates.append({
                "mode": "thermalservice",
                "path": None,
                "trigger_path": None,
                "aux_path": None,
                "aux_trigger_path": None,
                "aux_lut": None,
                "aux_label": None,
                "scale": 1.0,
                "lut": None,
                "hal_name": name,
                "use_root": False,
                "temp": temp,
                "zone": None,
                "label": f"dumpsys thermalservice ({name.lower()}, live hal)",
            })

    candidates.append({
        "mode": "dumpsys",
        "path": None,
        "trigger_path": None,
        "aux_path": None,
        "aux_trigger_path": None,
        "aux_lut": None,
        "aux_label": None,
        "scale": 10.0,
        "lut": None,
        "hal_name": None,
        "use_root": False,
        "temp": ref_temp,
        "zone": None,
        "label": "dumpsys battery (cached 0.1°c)",
    })

    return candidates, all_zones, ref_temp


def dump_all_sensors(serial, root_info=None, prefer_usb_sensor=False):
    candidates, all_zones, ref_temp = collect_sensor_candidates(
        serial, root_info=root_info, prefer_usb_sensor=prefer_usb_sensor
    )
    print(f"\n[*] scanning readable temp sensors on {serial}...")
    print(f"[*] access: {root_info['label'] if root_info else 'non-root (shell)'}")
    if ref_temp is not None:
        print(f"[*] reference (dumpsys battery): {ref_temp:.1f}°c")

    print("\n  recommended battery / bottom-pcb sensors:")
    for idx, c in enumerate(candidates, start=1):
        t_str = f"{c['temp']:6.2f}°c" if c["temp"] is not None else "    n/a"
        print(f"    [{idx}] {c['label']:<56} | {t_str}")

    if all_zones:
        print(f"\n  all readable thermal zones ({len(all_zones)} total):")
        for z in all_zones:
            flags = []
            low = z["type"].lower()
            if "batt" in low or low == "bat" or "bms" in low:
                flags.append("batt")
            if ref_temp is not None and abs(z["temp"] - ref_temp) <= 2.5 and abs(z["temp"]) >= 0.05:
                flags.append("near ref")
            tag = f"  <-- {', '.join(flags)}" if flags else ""
            print(f"    thermal_zone{z['zone']:<3} | {z['type'].lower():<26} | {z['temp']:6.2f}°c (raw={z['raw']:g}){tag}")
    else:
        print("\n  thermal_zone sysfs: none readable (selinux blocked — enable root for shell in kernelsu)")
    print()


def interactive_sensor_picker(candidates, all_zones, ref_temp, root_info=None):
    zone_map = {z["zone"]: z for z in all_zones}
    showing_all = False

    while True:
        if not showing_all:
            print(f"\n[*] thermal sensor options (ref: {f'{ref_temp:.1f}°c' if ref_temp is not None else 'n/a'}):")
            for idx, c in enumerate(candidates, start=1):
                t_str = f"{c['temp']:6.2f}°c" if c["temp"] is not None else "   n/a "
                print(f"  [{idx}] {c['label']:<56} | {t_str}")
            extra = f" / a=all {len(all_zones)} zones" if all_zones else ""
            prompt = f"\nwhich thermal sensor? [enter=1 / 1-{len(candidates)}{extra} / z<num>]: "
        else:
            print(f"\n[*] all {len(all_zones)} readable thermal zones (ref: {f'{ref_temp:.1f}°c' if ref_temp is not None else 'n/a'}):")
            for z in all_zones:
                near = " *" if (ref_temp is not None and abs(z["temp"] - ref_temp) <= 2.5 and abs(z["temp"]) >= 0.05) else ""
                print(f"  z{z['zone']:<3} | {z['type'].lower():<26} | {z['temp']:6.2f}°c{near}")
            prompt = "\ntype zone number (e.g. 56 or z56), or 'b' to go back: "

        try:
            ans = input(prompt).strip().lower()
        except EOFError:
            return candidates[0]

        if not showing_all:
            if ans == "":
                return candidates[0]
            if ans == "a" and all_zones:
                showing_all = True
                continue
            if ans.isdigit():
                pick = int(ans)
                if 1 <= pick <= len(candidates):
                    return candidates[pick - 1]
                print(f"[!] pick a number between 1 and {len(candidates)}.")
                continue
            if ans.startswith("z") and ans[1:].isdigit():
                znum = int(ans[1:])
                if znum in zone_map:
                    return zone_to_sensor(zone_map[znum], root_info=root_info, suffix="picked")
                print(f"[!] thermal_zone{znum} isn't readable on this phone.")
                continue
            print("[!] type a number, 'a' for all thermal zones, or z<num> (like z56).")
        else:
            if ans in ("b", "back", ""):
                showing_all = False
                continue
            cleaned = ans[1:] if ans.startswith("z") else ans
            if cleaned.isdigit():
                znum = int(cleaned)
                if znum in zone_map:
                    return zone_to_sensor(zone_map[znum], root_info=root_info, suffix="picked")
                print(f"[!] thermal_zone{znum} isn't in the readable list.")
                continue
            print("[!] type a zone number (like 56 or z56), or 'b' to go back.")


def discover_sensor(serial, root_info=None, forced_zone=None, interactive=False, prefer_usb_sensor=False):
    if forced_zone is not None:
        snap = get_battery_snapshot(serial)
        path = f"/sys/class/thermal/thermal_zone{forced_zone}/temp"
        type_path = f"/sys/class/thermal/thermal_zone{forced_zone}/type"
        code, out, _ = run_shell(
            serial,
            f'v=$(cat "{path}" 2>/dev/null); t=$(cat "{type_path}" 2>/dev/null); echo "$v|${{t:-unknown}}"',
            root_info=root_info,
            timeout=3.0,
        )
        if code == 0 and "|" in out:
            val_str, ztype = out.split("|", 1)
            try:
                raw = float(val_str.strip())
                scale = infer_scale(raw, default_scale=1000.0, ref_temp=snap["temp"])
                temp = raw / scale
                if -20.0 <= temp <= 85.0:
                    return zone_to_sensor(
                        {"zone": forced_zone, "type": ztype.strip(), "raw": raw, "scale": scale, "temp": temp},
                        root_info=root_info,
                        suffix="forced",
                    )
            except ValueError:
                pass
        print(f"[!] couldn't read thermal_zone{forced_zone}, scanning all thermals instead...")

    if not interactive:
        snap = get_battery_snapshot(serial)
        for attempt in range(2):
            live = probe_samsung_live_sensors(
                serial, root_info=root_info, ref_temp=snap["temp"], prefer_usb_sensor=prefer_usb_sensor
            )
            if live:
                return live[0]
            if attempt == 0 and root_info:
                time.sleep(0.35)

    for attempt in range(2):
        candidates, all_zones, ref_temp = collect_sensor_candidates(
            serial, root_info=root_info, prefer_usb_sensor=prefer_usb_sensor
        )
        if interactive and sys.stdin.isatty():
            return interactive_sensor_picker(candidates, all_zones, ref_temp, root_info=root_info)
        if candidates[0]["mode"] != "dumpsys" or not root_info or attempt == 1:
            return candidates[0]
        time.sleep(0.45)
        is_phone_responsive(serial, tries=1)

    return candidates[0]


def detect_sleep_cmd(serial, interval):
    for _ in range(2):
        code, _, _ = run_adb(["shell", "sleep", f"{interval:.2f}"], serial=serial, timeout=3.0)
        if code == 0:
            return f"sleep {interval:.2f}", interval
        if code != -1:
            break

    usec = int(interval * 1_000_000)
    code, _, _ = run_adb(["shell", "usleep", str(usec)], serial=serial, timeout=3.0)
    if code == 0:
        return f"usleep {usec}", interval

    return "sleep 1", 1.0


class TempStream:
    """
    runs one persistent shell loop (inside a single root shell when rooted)
    and feeds live primary + auxiliary DT-LUT readings into a bounded queue.
    """

    def __init__(self, serial, sensor, sleep_cmd, root_info=None):
        self.serial = serial
        self.sensor = sensor
        self.sleep_cmd = sleep_cmd
        self.root_info = root_info if sensor.get("use_root") else None
        self.proc = None
        self.q = queue.Queue(maxsize=256)
        self._stop = threading.Event()
        self._thread = None

    def _enqueue(self, item):
        try:
            self.q.put_nowait(item)
        except queue.Full:
            try:
                self.q.get_nowait()
            except queue.Empty:
                pass
            try:
                self.q.put_nowait(item)
            except queue.Full:
                pass

    def start(self):
        mode = self.sensor["mode"]
        trap_hdr = "trap 'exit 0' INT TERM HUP PIPE; "
        if mode in ("sysfs", "sysfs_lut"):
            p = shlex.quote(self.sensor["path"])
            trig = self.sensor.get("trigger_path")
            trig_cmd = f"cat {shlex.quote(trig)} >/dev/null 2>&1; " if trig else ""
            aux = self.sensor.get("aux_path")
            aux_trig = self.sensor.get("aux_trigger_path")
            aux_trig_cmd = f"cat {shlex.quote(aux_trig)} >/dev/null 2>&1; " if aux_trig else ""
            aux_cmd = f"{aux_trig_cmd}x=$(cat {shlex.quote(aux)} 2>/dev/null); " if aux else "x=''; "
            remote_cmd = (
                f"{trap_hdr}"
                f"while true; do "
                f"{trig_cmd}"
                f"v=$(cat {p} 2>/dev/null); "
                f"{aux_cmd}"
                f"s=$(cat /sys/class/power_supply/battery/status 2>/dev/null); "
                f"u=0; w=0; "
                f'if [ "$s" = "Charging" ]; then '
                f"u=$(cat /sys/class/power_supply/usb/online 2>/dev/null); "
                f"w=$(cat /sys/class/power_supply/wireless/online 2>/dev/null); "
                f"fi; "
                f'echo "SYS|$v|$s|$u|$w|$x" || exit 0; '
                f"{self.sleep_cmd}; "
                f"done"
            )
        elif mode == "thermalservice":
            remote_cmd = (
                f"{trap_hdr}"
                f"while true; do "
                f"dumpsys thermalservice 2>/dev/null || exit 1; "
                f'echo "CHG=$(cat /sys/class/power_supply/battery/status 2>/dev/null)"; '
                f'echo "---END---" || exit 0; '
                f"{self.sleep_cmd}; "
                f"done"
            )
        else:
            remote_cmd = (
                f"{trap_hdr}"
                f"while true; do "
                f"dumpsys battery 2>/dev/null || exit 1; "
                f'echo "---END---" || exit 0; '
                f"{self.sleep_cmd}; "
                f"done"
            )

        wrapped = wrap_root_cmd(remote_cmd, self.root_info)
        self.proc = subprocess.Popen(
            ["adb", "-s", self.serial, "shell", wrapped],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def _reader(self):
        buf = []
        mode = self.sensor["mode"]
        try:
            for raw_line in self.proc.stdout:
                if self._stop.is_set():
                    break
                line = raw_line.strip()
                if mode in ("sysfs", "sysfs_lut"):
                    if line.startswith("SYS|"):
                        self._enqueue((time.monotonic(), line))
                else:
                    if line == "---END---":
                        self._enqueue((time.monotonic(), "\n".join(buf)))
                        buf.clear()
                    else:
                        buf.append(line)
        except Exception:
            pass
        finally:
            self._enqueue(None)

    def _parse_item(self, ts, payload):
        mode = self.sensor["mode"]

        if mode in ("sysfs", "sysfs_lut"):
            parts = payload.split("|")
            if len(parts) < 3 or not parts[1]:
                return ts, None, None, None
            try:
                raw_num = float(parts[1])
            except ValueError:
                return ts, None, None, None
            if mode == "sysfs_lut":
                temp = interpolate_adc_lut(raw_num, self.sensor["lut"])
            else:
                temp = raw_num / self.sensor["scale"]
            status_str = parts[2].strip().lower()
            usb_on = len(parts) > 3 and parts[3].strip() == "1"
            wls_on = len(parts) > 4 and parts[4].strip() == "1"
            aux_temp = None
            if len(parts) > 5 and parts[5].strip():
                try:
                    raw_aux = float(parts[5].strip())
                    aux_lut = self.sensor.get("aux_lut")
                    if aux_lut:
                        cand_aux = interpolate_adc_lut(raw_aux, aux_lut)
                    else:
                        aux_scale = infer_scale(raw_aux, default_scale=10.0, ref_temp=temp, is_power_supply=True)
                        cand_aux = raw_aux / aux_scale
                    if -20.0 <= cand_aux <= 85.0 and abs(cand_aux) >= 0.05:
                        aux_temp = cand_aux
                except ValueError:
                    pass
            charger = None
            if status_str == "charging":
                if wls_on:
                    charger = "wireless"
                elif usb_on:
                    charger = "usb"
                else:
                    charger = "ac"
            return ts, temp, charger, aux_temp

        if mode == "thermalservice":
            temp, _ = parse_thermalservice_temp(payload, preferred_name=self.sensor["hal_name"])
            c_match = re.search(r"^CHG=(.+)$", payload, re.MULTILINE)
            charger = "yes" if (c_match and c_match.group(1).strip().lower() == "charging") else None
            return ts, temp, charger, None

        t_match = re.search(r"temperature:\s*(-?\d+)", payload)
        s_match = re.search(r"status:\s*(\d+)", payload)
        temp = int(t_match.group(1)) / 10.0 if t_match else None
        charger = None
        if s_match and s_match.group(1) == "2":
            if re.search(r"Wireless powered:\s*true", payload, re.IGNORECASE):
                charger = "wireless"
            elif re.search(r"USB powered:\s*true", payload, re.IGNORECASE):
                charger = "usb"
            else:
                charger = "ac"
        return ts, temp, charger, None

    def read_batch(self, timeout=6.0):
        first = self.q.get(timeout=timeout)
        raw_items = [first]
        while True:
            try:
                raw_items.append(self.q.get_nowait())
            except queue.Empty:
                break

        parsed = []
        eof_seen = False
        for item in raw_items:
            if item is None:
                eof_seen = True
                break
            ts, payload = item
            parsed.append(self._parse_item(ts, payload))

        if eof_seen and not parsed:
            raise ConnectionError("adb stream closed (eof)")
        return parsed, eof_seen

    def stop(self):
        self._stop.set()
        if self.proc:
            try:
                self.proc.terminate()
                self.proc.wait(timeout=1.0)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
            try:
                if self.proc.stdout:
                    self.proc.stdout.close()
            except Exception:
                pass
            self.proc = None


def parse_fingerprint_output(out):
    count = None
    total = 0
    found_user_obj = False
    for obj in re.findall(r"\{[^{}]+\}", out):
        if re.search(r'"(?:userId|id)"\s*:\s*\d+', obj):
            cm = re.search(r'"count"\s*:\s*(\d+)', obj)
            if cm:
                total += int(cm.group(1))
                found_user_obj = True
    if found_user_obj:
        count = total
    else:
        m = re.search(r'"count"\s*:\s*(\d+)', out)
        if m:
            count = int(m.group(1))
        else:
            m = re.search(r"\benrolled\s*[:=]\s*(\d+)", out, re.IGNORECASE)
            if m:
                count = int(m.group(1))

    max_m = re.search(r"Max Template\s*:\s*(\d+)", out, re.IGNORECASE)
    max_templates = int(max_m.group(1)) if max_m else None

    is_enrolling = False
    op_m = re.search(r"Current operation:\s*(.+)", out)
    if op_m:
        op_str = op_m.group(1).strip().lower()
        if op_str != "null" and ("enroll" in op_str or "fingerprint" in op_str):
            is_enrolling = True

    st_m = re.search(r"latest sensor status\s*:\s*(\S+)", out, re.IGNORECASE)
    sensor_status = st_m.group(1).strip() if st_m else None

    return count, max_templates, is_enrolling, sensor_status


def get_fp_cbge_count(serial, root_info=None):
    if not root_info:
        return None
    code, out, _ = run_shell(
        serial,
        "cat /sys/class/fingerprint/fingerprint/cbgecnt 2>/dev/null",
        root_info=root_info,
        timeout=2.0,
    )
    if code == 0 and out.strip().isdigit():
        return int(out.strip())
    return None


def get_fingerprint_info(serial, root_info=None):
    code, out, _ = run_adb(["shell", "dumpsys", "fingerprint"], serial=serial, timeout=3.0)
    if code != 0 or not out:
        return None, None, False, None, None
    cnt, max_t, enrolling, st = parse_fingerprint_output(out)
    cbge = get_fp_cbge_count(serial, root_info=root_info)
    return cnt, max_t, enrolling, st, cbge


class EnrollWatcher:
    """Polls lockscreen + active enrollment state + template count + QFS4008 cbgecnt off the main thread."""

    def __init__(self, serial, initial_count, root_info=None, check_lock=False, fp_interval=4.0):
        self.serial = serial
        self.initial_count = initial_count
        self.root_info = root_info
        self.fp_interval = fp_interval
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._check_lock = check_lock
        self._unlocked_event = False
        self._saved_count = None
        self._is_enrolling = False
        self._sensor_status = None
        self._cbge_count = None
        self._thread = threading.Thread(target=self._loop, daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        if self._thread.is_alive():
            self._thread.join(timeout=0.5)

    def _loop(self):
        last_lock = 0.0
        last_fp = 0.0
        while not self._stop.is_set():
            now = time.monotonic()
            if self._check_lock and (now - last_lock) >= 1.5:
                last_lock = now
                if not is_device_locked(self.serial):
                    with self._lock:
                        self._check_lock = False
                        self._unlocked_event = True
            if (now - last_fp) >= self.fp_interval:
                last_fp = now
                cnt, _, enrolling, st, cbge = get_fingerprint_info(self.serial, root_info=self.root_info)
                with self._lock:
                    self._is_enrolling = enrolling
                    if st is not None:
                        self._sensor_status = st
                    if cbge is not None:
                        self._cbge_count = cbge
                    if self.initial_count is not None and cnt is not None and cnt > self.initial_count:
                        self._saved_count = cnt
                        return
            self._stop.wait(0.25)

    def poll_events(self):
        with self._lock:
            unlocked = self._unlocked_event
            self._unlocked_event = False
            saved = self._saved_count
            enrolling = self._is_enrolling
            sensor_status = self._sensor_status
            cbge = self._cbge_count
        return unlocked, saved, enrolling, sensor_status, cbge


def is_screen_on(serial):
    code, out, _ = run_adb(["shell", "dumpsys", "power"], serial=serial, timeout=2.5)
    if code != 0:
        return None
    if re.search(r"mWakefulness=Awake|Display Power:\s*state=ON", out):
        return True
    if re.search(r"mWakefulness=Asleep|mWakefulness=Dozing|Display Power:\s*state=OFF", out):
        return False
    return None


def is_device_locked(serial):
    code, out, _ = run_adb(["shell", "dumpsys", "window"], serial=serial, timeout=2.5)
    if code != 0:
        return False
    return bool(
        re.search(
            r"mDreamingLockscreen=true|isStatusBarKeyguard=true|mShowingLockscreen=true"
            r"|isKeyguardShowing=true|mKeyguardShowing=true",
            out,
        )
    )


def wake_and_launch_enrollment(serial):
    run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"], serial=serial, timeout=2.5)
    locked = is_device_locked(serial)

    intents = [
        "android.settings.FINGERPRINT_ENROLL",
        "android.settings.BIOMETRIC_ENROLL",
    ]
    last_err = ""
    for action in intents:
        code, out, err = run_adb(["shell", "am", "start", "-a", action], serial=serial, timeout=4.0)
        combined = f"{out} {err}"
        if code == 0 and "error:" not in combined.lower() and "exception" not in combined.lower():
            return True, locked, ""
        last_err = combined.strip().lower()

    return False, locked, last_err


def reconnect_device(target_serial, known_ip, hw_serial, allow_tcpip):
    print(f"\n[!] disconnected from {target_serial} — waiting for it to come back (keeping armed state)...")
    while True:
        if is_tcp_serial(target_serial):
            if connect_tcp(target_serial, retries=1):
                print(f"[*] reconnected to {target_serial}.")
                return target_serial
        else:
            code, state, _ = run_adb(["get-state"], serial=target_serial, timeout=2.0)
            if code == 0 and state == "device":
                print(f"[*] reconnected to {target_serial}.")
                return target_serial

        for dev, st, _ in parse_adb_devices():
            if st != "device" or dev == target_serial:
                continue
            if hw_serial and get_hw_serial(dev) != hw_serial:
                continue
            if not is_wireless_serial(dev) and allow_tcpip:
                print(f"[*] spotted your phone on usb ({dev}) — re-enabling tcpip {TCP_PORT}...")
                new_serial, _, _ = setup_tcpip(dev, preferred_ip=known_ip)
                return new_serial
            if dev != target_serial:
                print(f"[*] reconnected via {dev}.")
                return dev

        time.sleep(0.5)


def render_bar(temp, t_min, t_max, cool):
    bar_len = 16
    lo = min(cool, t_min) - 5.0
    hi = max(t_max + 8.0, lo + 10.0)
    ratio = max(0.0, min(1.0, (temp - lo) / (hi - lo)))
    filled = int(ratio * bar_len)
    ch = "=" if (t_min <= temp <= t_max) else "#"
    return ch * filled + "-" * (bar_len - filled)


def render_sparkline(temps, width=10):
    if not temps:
        return " " * width
    pts = list(temps)[-width:]
    lo = min(pts)
    hi = max(pts)
    span = hi - lo
    if span < 0.05:
        out = _SPARK_CHARS[3] * len(pts)
    else:
        n = len(_SPARK_CHARS) - 1
        out = "".join(_SPARK_CHARS[min(n, max(0, int(round(((v - lo) / span) * n))))] for v in pts)
    return out.rjust(width)


def compute_rate(history, half_life=6.0):
    if len(history) < 4:
        return None
    t_now = history[-1][0]
    if (t_now - history[0][0]) < 3.0:
        return None

    for i in range(1, len(history)):
        if abs(history[i][1] - history[i - 1][1]) > 2.0:
            return None

    lam = math.log(2.0) / half_life
    sw = st = sy = stt = sty = 0.0
    for t, y in history:
        x = t - t_now
        w = math.exp(lam * x)
        sw += w
        st += w * x
        sy += w * y
        stt += w * x * x
        sty += w * x * y

    denom = sw * stt - st * st
    if denom <= 1e-9:
        return None
    return ((sw * sty - st * sy) / denom) * 60.0


def visible_len(text):
    return len(_ANSI_RE.sub("", text))


def truncate_ansi(text, max_visible):
    out = []
    vis = 0
    i = 0
    n = len(text)
    saw_ansi = False
    while i < n and vis < max_visible:
        if text[i] == "\x1b":
            m = _ANSI_RE.match(text, i)
            if m:
                out.append(m.group(0))
                saw_ansi = True
                i = m.end()
                continue
        out.append(text[i])
        vis += 1
        i += 1
    if saw_ansi:
        out.append("\x1b[0m")
    return "".join(out), vis


def write_status_line(text):
    cols = shutil.get_terminal_size((80, 24)).columns
    max_len = max(20, cols - 1)
    clipped, vis = truncate_ansi(text, max_len)
    pad = " " * max(0, max_len - vis)
    sys.stdout.write("\r" + clipped + pad)
    sys.stdout.flush()


def format_duration(seconds):
    seconds = max(0, int(seconds))
    m, s = divmod(seconds, 60)
    h, m = divmod(m, 60)
    if h:
        return f"{h}h{m:02d}m{s:02d}s"
    if m:
        return f"{m}m{s:02d}s"
    return f"{s}s"


def format_easy_hud(C, temp, aux_temp, aux_label, rate, t_min, t_max, cool, armed, triggered, pre_alerted, is_enrolling, eta_sec, win_sec, charger):
    if rate is None:
        pace = ""
    elif rate > 6.0:
        pace = "warming FAST"
    elif rate > 0.25:
        pace = "warming up"
    elif rate < -4.0:
        pace = "cooling fast"
    elif rate < -0.25:
        pace = "cooling"
    else:
        pace = "steady"

    if triggered:
        if t_min <= temp <= t_max:
            headroom = t_max - temp
            tag = "ENROLLING" if is_enrolling else "ENROLL NOW!"
            left = f" (~{int(win_sec)}s left)" if (win_sec is not None and win_sec < 120) else ""
            cue = f"{tag} — {headroom:.2f}° headroom{left}"
            col = Color.GREEN
        elif temp > t_max:
            over = temp - t_max
            tag = "ENROLLING / TOO WARM" if is_enrolling else "TOO WARM"
            cue = f"{tag} (+{over:.2f}° over) — cool bottom back"
            col = Color.RED
        else:
            under = t_min - temp
            tag = "ENROLLING / CHILLY" if is_enrolling else "A BIT COOL"
            cue = f"{tag} (-{under:.2f}° under) — let it warm slightly"
            col = Color.CYAN
    elif not armed:
        need = temp - cool
        if need <= 0.0:
            cue = f"ARMING... (below {cool:.1f}°)"
            col = Color.CYAN
        else:
            cue = f"COOL DOWN — need {need:.1f}° more (under {cool:.1f}°)"
            col = Color.RED if temp > t_max + 2.0 else Color.YELLOW
    elif temp < t_min:
        gap = t_min - temp
        if pre_alerted:
            eta_txt = f"~{int(eta_sec)}s" if (eta_sec is not None and eta_sec < 600) else "soon"
            cue = f"GET READY ({eta_txt}) — unlock phone now!"
            col = Color.YELLOW
        elif rate is not None and rate < -0.25:
            cue = f"ARMED (pull off cold!) — {gap:.2f}° below target"
            col = Color.CYAN
        else:
            eta_txt = f"~{int(eta_sec)}s" if (eta_sec is not None and eta_sec < 600) else f"{gap:.2f}° to go"
            cue = f"WARMING UP ({eta_txt})"
            col = Color.CYAN
    elif temp > t_max:
        cue = f"OVERSHOT (+{temp - t_max:.2f}°) — cool under {cool:.1f}° again"
        col = Color.RED
    else:
        cue = "IN TARGET WINDOW!"
        col = Color.GREEN

    aux_str = f"  |  {aux_label} {aux_temp:5.2f}°" if (aux_temp is not None and aux_label) else ""
    pace_str = f"  ({pace})" if pace else ""
    chg_str = f"  [UNPLUG {charger.upper()}!]" if charger else ""

    temp_blk = C.wrap(f" {temp:5.2f}°C ", Color.BOLD, col)
    cue_blk = C.wrap(cue, Color.BOLD, col)
    return f"{temp_blk} | {cue_blk}{aux_str}{pace_str}{chg_str}"


def print_phone_alert_status(serial, enabled):
    if not enabled:
        print("[*] phone alerts: off")
        return
    alert_state = probe_phone_alert_state(serial)
    if alert_state:
        summary, alert_warns = format_phone_alert_summary(alert_state)
        print(f"[*] phone alerts: on ({summary})" if summary else "[*] phone alerts: on (vibrate + notification)")
        for w in alert_warns:
            print(f"[!] {w}")
    else:
        print("[*] phone alerts: on (vibrate + notification)")


def main():
    configure_console()

    parser = argparse.ArgumentParser(description="real-time adb thermal monitor for fingerprint enrollment.")
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""), help="explicit adb device serial")
    parser.add_argument("--ip", default=None, help="phone wifi ip (connects straight to :5555)")
    parser.add_argument("--usb", action="store_true", help="stay on usb and skip tcpip 5555")
    parser.add_argument("--pick", action="store_true", help="always show device picker even with 1 phone")
    parser.add_argument("--pick-sensor", action="store_true", help="choose which thermal sensor/zone to monitor")
    parser.add_argument("--usb-sensor", action="store_true", help="target live bottom-PCB usb_thm sensor (right next to FP) instead of battery")
    parser.add_argument("--su", default=None, help="custom temp-root su binary path (e.g. /data/local/tmp/su)")
    parser.add_argument("--no-root", action="store_true", help="skip root/kernelsu detection")
    parser.add_argument("--no-phone-alerts", action="store_true", help="disable phone-side vibration and notifications")
    parser.add_argument("--no-color", action="store_true", help="disable ANSI colors in live HUD")
    parser.add_argument("--easy", "--simple", dest="easy_hud", action="store_true", help="clean plain-english HUD (easier to read at a glance)")
    parser.add_argument("--dim", action="store_true", help="auto-dim OLED brightness while enrolling to cut sensor heat (restores on exit)")
    parser.add_argument("--sensors", action="store_true", help="list all readable temp sensors on the phone and exit")
    parser.add_argument("--test-alert", action="store_true", help="send a test buzz + banner + sensor check and exit")
    parser.add_argument("--log", default=None, metavar="FILE.CSV", help="log live readings to a CSV file")
    parser.add_argument("--min", dest="t_min", type=float, default=DEFAULT_MIN, help="target window min °c")
    parser.add_argument("--max", dest="t_max", type=float, default=DEFAULT_MAX, help="target window max °c")
    parser.add_argument("--cool", type=float, default=None, help="cool below this °c to arm (default: 22.0 or min - 1.4)")
    parser.add_argument("--baseline", type=float, default=None, help="reference °c for delta display")
    parser.add_argument("--interval", type=float, default=None, help="poll interval in seconds (auto: 0.2s usb / 0.4s wifi / 0.5s dumpsys)")
    parser.add_argument("--zone", type=int, default=None, help="force a specific thermal_zone number")
    args = parser.parse_args()

    use_color = (not args.no_color) and sys.stdout.isatty() and ("NO_COLOR" not in os.environ)
    C = Color(enabled=use_color)

    for name, val in [("--min", args.t_min), ("--max", args.t_max)]:
        if not math.isfinite(val):
            print(f"[!] {name} must be a finite number.")
            sys.exit(1)

    if args.t_min >= args.t_max:
        print(f"[!] --min ({args.t_min}) has to be lower than --max ({args.t_max}).")
        sys.exit(1)

    if args.cool is None:
        args.cool = DEFAULT_COOL if DEFAULT_COOL < args.t_min else round(args.t_min - 1.4, 2)
    else:
        if not math.isfinite(args.cool):
            print("[!] --cool must be a finite number.")
            sys.exit(1)
        if args.cool >= args.t_min:
            print(f"[!] --cool ({args.cool}) must be strictly lower than --min ({args.t_min}) to avoid re-arm loops.")
            sys.exit(1)

    if args.baseline is None:
        baseline = DEFAULT_BASELINE if (args.t_min == DEFAULT_MIN and args.t_max == DEFAULT_MAX) else (args.t_min + args.t_max) / 2.0
    else:
        if not math.isfinite(args.baseline):
            print("[!] --baseline must be a finite number.")
            sys.exit(1)
        baseline = args.baseline

    if args.interval is not None and (not math.isfinite(args.interval) or args.interval <= 0):
        print("[!] --interval must be a positive number.")
        sys.exit(1)

    if args.zone is not None and args.zone < 0:
        print("[!] --zone must be >= 0.")
        sys.exit(1)

    use_phone_alerts = not args.no_phone_alerts

    serial = pick_device(
        explicit_serial=args.serial or None,
        preferred_ip=args.ip,
        force_usb=args.usb,
        force_pick=args.pick,
    )

    hw_serial = get_hw_serial(serial)
    known_ip = args.ip

    if not args.usb:
        serial, detected_ip, _ = setup_tcpip(serial, preferred_ip=args.ip)
        if detected_ip:
            known_ip = detected_ip

    if not is_phone_responsive(serial, tries=2):
        print(f"[!] {serial} wasn't responding to startup ping — refreshing connection...")
        serial = reconnect_device(serial, known_ip, hw_serial, allow_tcpip=not args.usb)

    root_info, root_hint = detect_root(serial, custom_su=args.su, disabled=args.no_root)

    if args.sensors:
        if root_hint:
            print(f"[!] {root_hint}")
        dump_all_sensors(serial, root_info=root_info, prefer_usb_sensor=args.usb_sensor)
        return

    dev_info = probe_device_info(serial)
    sensor = discover_sensor(
        serial,
        root_info=root_info,
        forced_zone=args.zone,
        interactive=args.pick_sensor,
        prefer_usb_sensor=args.usb_sensor,
    )
    pinned_zone = args.zone if args.zone is not None else (sensor.get("zone") if args.pick_sensor else None)

    if args.test_alert:
        print(f"\n[*] device: {dev_info['label']} via {serial}")
        print(f"[*] access: {root_info['label'] if root_info else 'non-root (shell)'}")
        if root_hint:
            print(f"[!] {root_hint}")
        print(f"[*] sensor: {sensor['label']}")
        print_phone_alert_status(serial, use_phone_alerts)
        print("[*] firing test pc beep + desktop notif + phone vibration/notification...")
        pc_alert_sound(urgent=False, title="Temp Monitor Test", body=f"Sensor: {sensor['label']}")
        phone_alert(
            serial,
            "temp monitor test",
            f"sensor: {sensor['label']}",
            pattern="gentle",
            enabled=use_phone_alerts,
            blocking=True,
        )
        print("[*] done.")
        return

    def default_interval_for(cur_serial, cur_sensor):
        if cur_sensor["mode"] in ("sysfs", "sysfs_lut"):
            return DEFAULT_WIFI_INTERVAL if is_wireless_serial(cur_serial) else DEFAULT_USB_INTERVAL
        return DEFAULT_DUMPSYS_INTERVAL

    desired_interval = args.interval if args.interval is not None else default_interval_for(serial, sensor)
    sleep_cmd, actual_interval = detect_sleep_cmd(serial, max(0.05, desired_interval))
    initial_count, max_templates, _, init_fp_status, init_cbge = get_fingerprint_info(serial, root_info=root_info)

    csv_file = None
    csv_writer = None
    if args.log:
        csv_file = open(args.log, "w", newline="", encoding="utf-8")
        csv_writer = csv.writer(csv_file)
        aux_col = f"{sensor.get('aux_label') or 'aux'}_temp_c"
        csv_writer.writerow(["timestamp", "elapsed_s", "primary_temp_c", aux_col, "rate_c_per_min", "state", "enrolling", "cbgecnt", "charger"])
        csv_file.flush()

    dimmer = ScreenDimmer(serial, enabled=args.dim)

    print(f"\n[*] monitoring: {dev_info['label']} via {serial}")
    print(f"[*] access: {root_info['label'] if root_info else 'non-root (shell)'}")
    if root_hint:
        print(f"[!] {root_hint}")
    aux_mode_str = "live 0.001°c" if sensor.get("aux_lut") else "0.1°c"
    aux_note = f" + {sensor['aux_label']} ({aux_mode_str})" if sensor.get("aux_path") else ""
    print(f"[*] sensor: {sensor['label']}{aux_note} @ every {actual_interval:.2f}s")
    if sensor["mode"] == "dumpsys":
        print("[!] note: fell back to cached dumpsys battery (slow when screen is off). run --sensors to inspect.")
    fp_str = f"{initial_count}/{max_templates}" if (initial_count is not None and max_templates is not None) else (str(initial_count) if initial_count is not None else "unknown")
    fp_meta = []
    if init_fp_status:
        fp_meta.append(f"status={init_fp_status}")
    if init_cbge is not None:
        fp_meta.append(f"cbgecnt={init_cbge}")
    meta_note = f" ({', '.join(fp_meta)})" if fp_meta else ""
    print(f"[*] registered fingerprints: {fp_str}{meta_note}")
    if initial_count is not None and max_templates is not None and initial_count >= max_templates:
        print(f"[!] fingerprint slots are full ({fp_str}) — delete one before enrolling or it won't save.")
    print(f"[*] target window: {args.t_min:.2f}°c - {args.t_max:.2f}°c (cool under {args.cool:.1f}°c first)")
    print_phone_alert_status(serial, use_phone_alerts)
    if args.easy_hud:
        print("[*] hud mode: easy (plain-english)")
    if args.dim:
        print("[*] oled dim: on (auto-dims while enrolling, restores on exit)")
    if args.log:
        print(f"[*] csv logging: {args.log}")
    if dev_info["battery_pct"] is not None and dev_info["battery_pct"] <= 15:
        print(f"[!] battery is low ({dev_info['battery_pct']}%) — make sure it won't die on reboot.")
    print("[*] press ctrl+c to quit.\n")

    session_start = time.monotonic()
    samples_count = 0
    trigger_count = 0
    time_in_window_sec = 0.0
    prev_sample_ts = None

    armed = False
    first_read = True
    pre_alerted = False
    triggered = False
    waiting_for_unlock = False
    keep_final_notif = False
    is_enrolling = False
    was_enrolling = False
    last_fp_status = init_fp_status
    last_cbge = init_cbge

    in_window_streak = 0
    window_enter_ts = None
    cool_streak = 0
    overshoot_streak = 0
    bad_reads = 0
    silent_timeouts = 0
    min_temp_seen = None
    max_temp_seen = None

    warned_charging = False
    warned_cold = False
    warned_stale = False
    warned_heating_while_cooling = False
    warned_warm_during_enroll = False
    warned_cool_during_enroll = False
    last_heat_warn_ts = -999.0

    history = deque()
    spark_buf = deque(maxlen=12)
    last_temp_change_ts = time.monotonic()
    last_seen_temp = None

    min_dwell_sec = 0.18
    stream = None
    watcher = None

    def stop_watcher():
        nonlocal watcher
        if watcher:
            watcher.stop()
            watcher = None

    def get_read_timeout(cur_serial, cur_interval):
        base = 10.0 if is_wireless_serial(cur_serial) else 3.0
        return max(base, cur_interval * 12)

    read_timeout = get_read_timeout(serial, actual_interval)

    def recover_after_drop():
        nonlocal serial, root_info, sensor, sleep_cmd, actual_interval, read_timeout
        nonlocal initial_count, max_templates, last_temp_change_ts, warned_stale
        nonlocal window_enter_ts, watcher, prev_sample_ts
        stop_watcher()
        serial = reconnect_device(serial, known_ip, hw_serial, allow_tcpip=not args.usb)
        root_info, _ = detect_root(serial, custom_su=args.su, disabled=args.no_root)
        sensor = discover_sensor(
            serial, root_info=root_info, forced_zone=pinned_zone, interactive=False, prefer_usb_sensor=args.usb_sensor
        )
        desired = args.interval if args.interval is not None else default_interval_for(serial, sensor)
        sleep_cmd, actual_interval = detect_sleep_cmd(serial, max(0.05, desired))
        read_timeout = get_read_timeout(serial, actual_interval)
        if initial_count is None:
            initial_count, max_templates, _, _, _ = get_fingerprint_info(serial, root_info=root_info)
        last_temp_change_ts = time.monotonic()
        warned_stale = False
        window_enter_ts = None
        prev_sample_ts = None
        if triggered:
            fp_poll = 4.0 if is_wireless_serial(serial) else 2.0
            watcher = EnrollWatcher(serial, initial_count, root_info=root_info, check_lock=waiting_for_unlock, fp_interval=fp_poll)
            watcher.start()
        access_str = root_info["label"] if root_info else "non-root"
        print(f"[*] resumed ({access_str}): {sensor['label']} @ {actual_interval:.2f}s")

    try:
        while True:
            if stream is None:
                stream = TempStream(serial, sensor, sleep_cmd, root_info=root_info)
                stream.start()
                silent_timeouts = 0

            try:
                batch, eof_seen = stream.read_batch(timeout=read_timeout)
                silent_timeouts = 0
            except queue.Empty:
                if is_phone_responsive(serial, tries=2):
                    silent_timeouts += 1
                    if silent_timeouts >= 2:
                        stream.stop()
                        stream = None
                    continue

                stream.stop()
                stream = None
                history.clear()
                in_window_streak = 0
                window_enter_ts = None
                recover_after_drop()
                continue
            except ConnectionError:
                stream.stop()
                stream = None
                history.clear()
                in_window_streak = 0
                window_enter_ts = None
                recover_after_drop()
                continue

            if eof_seen:
                stream.stop()
                stream = None

            latest = None
            for b_ts, b_temp, b_charger, b_aux in batch:
                if b_temp is None or not (-15.0 <= b_temp <= 85.0) or abs(b_temp) < 0.05:
                    bad_reads += 1
                    continue
                bad_reads = 0
                samples_count += 1
                if prev_sample_ts is not None and args.t_min <= b_temp <= args.t_max:
                    dt_s = b_ts - prev_sample_ts
                    if 0.0 < dt_s < 5.0:
                        time_in_window_sec += dt_s
                prev_sample_ts = b_ts
                if min_temp_seen is None or b_temp < min_temp_seen:
                    min_temp_seen = b_temp
                if max_temp_seen is None or b_temp > max_temp_seen:
                    max_temp_seen = b_temp
                history.append((b_ts, b_temp))
                while history and (b_ts - history[0][0]) > 20.0:
                    history.popleft()
                spark_buf.append(b_temp)
                latest = (b_ts, b_temp, b_charger, b_aux)

            if latest is None:
                if bad_reads >= 5:
                    print("\n[!] sensor started returning junk/0°c — rediscovering...")
                    if stream:
                        stream.stop()
                        stream = None
                    bad_reads = 0
                    root_info, _ = detect_root(serial, custom_su=args.su, disabled=args.no_root)
                    sensor = discover_sensor(
                        serial, root_info=root_info, forced_zone=pinned_zone, interactive=False, prefer_usb_sensor=args.usb_sensor
                    )
                    print(f"[*] switched to: {sensor['label']}")
                continue

            ts, temp, charger, aux_temp = latest
            aux_label = sensor.get("aux_label")

            if last_seen_temp is None or abs(temp - last_seen_temp) > 0.001:
                last_seen_temp = temp
                last_temp_change_ts = ts
                warned_stale = False
            elif (ts - last_temp_change_ts) > 30.0 and not warned_stale and not triggered:
                scr = is_screen_on(serial)
                snap = get_battery_snapshot(serial)
                if snap["temp"] is not None and abs(snap["temp"] - temp) >= 1.5:
                    print(f"\n[!] sensor stuck at {temp:.2f}°c while dumpsys battery reads {snap['temp']:.1f}°c — check --pick-sensor.")
                elif scr is False:
                    print("\n[!] temp hasn't budged in 30s while screen is off — sensor may be cached in doze (tap power to wake).")
                else:
                    print("\n[!] temp hasn't budged in 30s — thermal reading looks flat.")
                warned_stale = True

            if charger and not warned_charging:
                print(f"\n[!] phone is charging ({charger}) — take it off power or heat will fight your cooldown.")
                warned_charging = True
            elif not charger:
                warned_charging = False

            if temp < 10.0 and not warned_cold:
                print("\n[!] under 10°c — pull it out of the cold so you don't get condensation inside.")
                phone_alert(
                    serial,
                    "too cold (<10°c)",
                    f"{temp:.2f}°c — pull phone off cold before condensation forms",
                    pattern="gentle",
                    enabled=use_phone_alerts,
                )
                warned_cold = True
            elif temp >= 12.0:
                warned_cold = False

            if first_read:
                first_read = False
                if temp < args.t_min:
                    armed = True
                    print(f"[*] already below target ({temp:.2f}°c) — armed! let it warm into the window.")

            if temp <= args.cool:
                cool_streak += 1
                if cool_streak >= 2:
                    if triggered:
                        if not is_enrolling:
                            print("\n[*] cooled back down — re-arming for another shot.")
                            stop_watcher()
                            dimmer.restore(serial)
                            triggered = False
                            pre_alerted = False
                            waiting_for_unlock = False
                            warned_warm_during_enroll = False
                            warned_cool_during_enroll = False
                            in_window_streak = 0
                            window_enter_ts = None
                            armed = True
                            phone_alert(
                                serial,
                                "cooled & re-armed",
                                f"{temp:.2f}°c — pull off cold now and let it glide up gently",
                                pattern="ready",
                                enabled=use_phone_alerts,
                            )
                    elif not armed:
                        print("\n[*] cooled enough — armed! pull it off the cold and let it warm gently.")
                        armed = True
                        pre_alerted = False
                        pc_alert_sound(
                            urgent=False,
                            title="Cooled Enough — Armed!",
                            body=f"{temp:.2f}°C — pull phone off cold & let it warm into window",
                        )
                        phone_alert(
                            serial,
                            "cooled enough — armed!",
                            f"{temp:.2f}°c — pull phone off cold now and let it glide up",
                            pattern="ready",
                            enabled=use_phone_alerts,
                        )
            else:
                cool_streak = 0

            rate = compute_rate(history)

            if not armed and not charger and rate is not None and rate > 0.8 and temp > args.cool + 1.0:
                if not warned_heating_while_cooling and (ts - last_heat_warn_ts) >= 60.0:
                    print("\n[!] phone is heating up instead of cooling — close heavy apps / turn screen off.")
                    warned_heating_while_cooling = True
                    last_heat_warn_ts = ts
            elif rate is not None and rate <= 0.1:
                warned_heating_while_cooling = False

            eta_str = ""
            eta_sec = None
            win_sec = None
            if rate is not None and rate > 0.12:
                if armed and not triggered and temp < args.t_min:
                    eta_sec = ((args.t_min - temp) / rate) * 60.0
                    win_sec = ((args.t_max - args.t_min) / rate) * 60.0
                    if eta_sec < 600:
                        eta_str = f"eta ~{int(eta_sec)}s"
                        if win_sec < 120:
                            eta_str += f" ({int(win_sec)}s win)"
                elif args.t_min <= temp <= args.t_max:
                    win_sec = ((args.t_max - temp) / rate) * 60.0

            if armed and not triggered and not pre_alerted and temp < args.t_min:
                warming_or_unknown = rate is None or rate >= 0.0
                close_enough_for_eta = (args.t_min - temp) <= 1.50 and (eta_sec is not None and eta_sec <= 15)
                if warming_or_unknown and ((args.t_min - temp) <= 0.40 or close_enough_for_eta):
                    pre_alerted = True
                    fast_note = f" — fast rebound (~{int(win_sec)}s window!)" if (win_sec is not None and win_sec < 8) else ""
                    eta_note = f" ({eta_str})" if eta_str else ""
                    dim_tip = "" if args.dim else ", dim screen"
                    pc_alert_sound(
                        urgent=False,
                        title="Almost at target temp",
                        body=f"{temp:.2f}°C{eta_note} — grab{dim_tip} & unlock phone now{fast_note}",
                    )
                    phone_alert(
                        serial,
                        "almost ready — unlock now",
                        f"{temp:.2f}°c{eta_note} — grab{dim_tip} & unlock before window opens",
                        pattern="gentle",
                        enabled=use_phone_alerts,
                    )
                    print(f"\n[*] heads up — almost at target temp! grab{dim_tip} and unlock your phone now.{fast_note}")

            delta = temp - baseline
            bar = render_bar(temp, args.t_min, args.t_max, args.cool)
            spark = render_sparkline(spark_buf, width=10)
            if rate is None:
                trend, rate_str = " ", "  --  "
            else:
                trend = "^" if rate > 0.15 else ("v" if rate < -0.15 else "=")
                rate_str = f"{rate:+4.1f}°/m"
            min_str = f"min {min_temp_seen:4.1f}°" if min_temp_seen is not None else ""
            aux_str = f" {aux_label} {aux_temp:5.2f}°" if (aux_temp is not None and aux_label) else ""
            chg_tag = f" [chg:{charger}]" if charger else ""

            if triggered:
                if args.t_min <= temp <= args.t_max:
                    left = f" (~{int(win_sec)}s left)" if (win_sec is not None and win_sec < 120) else ""
                    base_st = "enrolling" if is_enrolling else "enroll now"
                    status = f"{base_st}{left}"
                    state_color = Color.GREEN
                elif temp > args.t_max:
                    status = "enrolling (warm!)" if is_enrolling else "drifted warm!"
                    state_color = Color.RED
                else:
                    status = "enrolling (cool)" if is_enrolling else "dipped cool"
                    state_color = Color.CYAN
            elif not armed:
                status = f"cool <{args.cool:.1f}°c first"
                state_color = Color.RED if temp > args.t_max + 2.0 else Color.DIM
            elif temp < args.t_min:
                status = f"warming {eta_str}".strip()
                state_color = Color.YELLOW if pre_alerted else Color.CYAN
                overshoot_streak = 0
            elif temp > args.t_max:
                status = "overshot (cool again)"
                state_color = Color.RED
                overshoot_streak += 1
                if overshoot_streak >= 5 or temp > args.t_max + 0.5:
                    armed = False
                    pre_alerted = False
                    overshoot_streak = 0
                    in_window_streak = 0
                    window_enter_ts = None
                    print(f"\n[!] overshot target window ({temp:.2f}°c) — disarmed; cool under {args.cool:.1f}°c again.")
            else:
                status = "in window"
                state_color = Color.GREEN
                overshoot_streak = 0

            if csv_writer:
                csv_writer.writerow([
                    datetime.now().isoformat(timespec="milliseconds"),
                    f"{ts - session_start:.2f}",
                    f"{temp:.4f}",
                    f"{aux_temp:.4f}" if aux_temp is not None else "",
                    f"{rate:.2f}" if rate is not None else "",
                    status,
                    "1" if is_enrolling else "0",
                    last_cbge if last_cbge is not None else "",
                    charger or "",
                ])
                csv_file.flush()

            if args.easy_hud:
                line = format_easy_hud(
                    C, temp, aux_temp, aux_label, rate,
                    args.t_min, args.t_max, args.cool,
                    armed, triggered, pre_alerted, is_enrolling,
                    eta_sec, win_sec, charger,
                )
            else:
                bar_c = C.wrap(f"[{bar}]", state_color)
                temp_c = C.wrap(f"{temp:5.2f}°c{trend}", Color.BOLD, state_color)
                spark_c = C.wrap(spark, Color.DIM if state_color == Color.DIM else state_color)
                status_c = C.wrap(f"{status:<22}", state_color)
                line = f"{bar_c} {spark_c} {temp_c} ({delta:+5.2f}) {rate_str} | {status_c}{aux_str} {min_str}{chg_tag}"
            write_status_line(line)

            if armed and not triggered:
                if args.t_min <= temp <= args.t_max and (rate is None or rate >= -1.0):
                    if in_window_streak == 0:
                        window_enter_ts = ts
                    in_window_streak += 1
                    dwell = ts - window_enter_ts if window_enter_ts is not None else 0.0
                    if in_window_streak >= 2 and dwell >= min_dwell_sec:
                        triggered = True
                        trigger_count += 1
                        warned_warm_during_enroll = False
                        warned_cool_during_enroll = False
                        win_hint = f", ~{int(win_sec)}s win" if (win_sec is not None and win_sec < 120) else ""
                        aux_hint = f", {aux_label} {aux_temp:.2f}°c" if (aux_temp is not None and aux_label) else ""
                        pc_alert_sound(
                            urgent=True,
                            title="TARGET TEMP HIT — ENROLL NOW!",
                            body=f"{temp:.2f}°C{aux_hint}{win_hint} — keep bottom cool & tap steady",
                        )
                        phone_alert(
                            serial,
                            "target hit — enroll now!",
                            f"{temp:.2f}°c{aux_hint}{win_hint} — rest lower back on cool surface while tapping",
                            pattern="urgent",
                            enabled=use_phone_alerts,
                        )
                        print(f"\n\n[*] target hit ({temp:.2f}°c{aux_hint}) — opening fingerprint enrollment...")
                        dimmer.dim(serial)
                        ok, locked, err = wake_and_launch_enrollment(serial)
                        if not ok:
                            print(f"[!] auto-launch failed ({err or 'unknown'}). open fingerprint settings manually.")
                        if locked:
                            waiting_for_unlock = True
                            print("[!] screen is locked — unlock your phone now (i'll pop enrollment right after).")
                        stop_watcher()
                        fp_poll = 4.0 if is_wireless_serial(serial) else 2.0
                        watcher = EnrollWatcher(serial, initial_count, root_info=root_info, check_lock=waiting_for_unlock, fp_interval=fp_poll)
                        watcher.start()
                        print("[*] keeping live temp up while you register to 100%...\n")
                else:
                    in_window_streak = 0
                    window_enter_ts = None

            if triggered:
                aux_hint = f" ({aux_label} {aux_temp:.2f}°c)" if (aux_temp is not None and aux_label) else ""
                if temp > args.t_max and not warned_warm_during_enroll:
                    warned_warm_during_enroll = True
                    warned_cool_during_enroll = False
                    over = temp - args.t_max
                    phone_alert(
                        serial,
                        f"getting warm ({temp:.2f}°c)",
                        f"+{over:.2f}° over target{aux_hint} — rest lower back on cool surface",
                        pattern="warn",
                        enabled=use_phone_alerts,
                    )
                elif temp < args.t_min - 0.30 and not warned_cool_during_enroll and is_enrolling:
                    warned_cool_during_enroll = True
                    warned_warm_during_enroll = False
                    under = args.t_min - temp
                    phone_alert(
                        serial,
                        f"getting chilly ({temp:.2f}°c)",
                        f"-{under:.2f}° under target{aux_hint} — lift off cold slightly",
                        pattern="cool",
                        enabled=use_phone_alerts,
                    )
                elif args.t_min <= temp <= args.t_max:
                    if warned_warm_during_enroll or warned_cool_during_enroll:
                        phone_alert(
                            serial,
                            "back in sweet spot!",
                            f"{temp:.2f}°c{aux_hint} — good to keep tapping",
                            pattern="ready",
                            enabled=use_phone_alerts,
                        )
                    warned_warm_during_enroll = False
                    warned_cool_during_enroll = False

                if watcher:
                    unlocked_now, new_count, enrolling_now, fp_status, cbge_now = watcher.poll_events()
                    if cbge_now is not None and last_cbge is not None and cbge_now > last_cbge:
                        print(f"\n[!] fp calibration fault (cbgecnt {last_cbge} -> {cbge_now}) at {temp:.2f}°c{aux_hint}")
                    if cbge_now is not None:
                        last_cbge = cbge_now

                    if fp_status and fp_status != last_fp_status:
                        print(f"\n[*] fingerprint sensor status changed: {last_fp_status} -> {fp_status} (at {temp:.2f}°c{aux_hint})")
                        last_fp_status = fp_status

                    if enrolling_now and not was_enrolling:
                        print("\n[*] active enrollment detected — pausing auto-rearm so your progress won't be interrupted.")
                    elif was_enrolling and not enrolling_now and new_count is None:
                        print(f"\n[*] enrollment screen closed without saving (at {temp:.2f}°c{aux_hint}).")
                    is_enrolling = enrolling_now
                    was_enrolling = enrolling_now

                    if unlocked_now and not is_enrolling:
                        waiting_for_unlock = False
                        print("\n[*] unlocked — popping enrollment screen...")
                        wake_and_launch_enrollment(serial)

                    if new_count is not None:
                        keep_final_notif = True
                        dimmer.restore(serial)
                        pc_alert_sound(
                            urgent=False,
                            title="Fingerprint Saved!",
                            body=f"Templates {initial_count} -> {new_count} at {temp:.2f}°C{aux_hint}",
                        )
                        phone_alert(
                            serial,
                            "fingerprint saved!",
                            f"slots {initial_count} -> {new_count} at {temp:.2f}°c{aux_hint}. reboot & test!",
                            pattern="done",
                            enabled=use_phone_alerts,
                            blocking=True,
                        )
                        print(f"\n\n[*] nice! fingerprint saved ({initial_count} -> {new_count}) at {temp:.2f}°c{aux_hint}.")
                        print("[*] reboot your phone and test unlocking.")
                        break

    except KeyboardInterrupt:
        print("\n[*] stopped.")
    finally:
        stop_watcher()
        if stream:
            stream.stop()
        dimmer.restore(serial)
        if csv_file:
            try:
                csv_file.close()
            except Exception:
                pass
        if samples_count > 0:
            elapsed = format_duration(time.monotonic() - session_start)
            print(
                f"[*] session summary: {elapsed} | {samples_count} reads | "
                f"range {min_temp_seen:.2f}°c–{max_temp_seen:.2f}°c | "
                f"in-window {time_in_window_sec:.1f}s | triggers {trigger_count}"
            )
        if not keep_final_notif:
            clear_phone_notif(serial)


if __name__ == "__main__":
    main()

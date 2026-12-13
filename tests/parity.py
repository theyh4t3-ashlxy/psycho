import base64, importlib.util, random, shlex, struct, subprocess, sys, tempfile, os
from collections import deque

spec = importlib.util.spec_from_file_location("recover", sys.argv[1])
py = importlib.util.module_from_spec(spec)
spec.loader.exec_module(py)

cmds, expect = [], []
def add(line, want, extra=None):
    cmds.append(line + "\n" + (extra or ""))
    expect.append(want)

random.seed(7)
f6 = lambda v: "none" if v is None else f"{v:.6f}"

for _ in range(600):
    raw = random.choice([0, random.uniform(-50, 120), random.randint(0, 9000), random.randint(1000, 90000), random.randint(1_000_000, 9_000_000), random.uniform(0, 4), 100.0, 85.5, 1234.0, -300.0])
    ref = random.choice([None, random.uniform(-5, 45), 2.0, 11.0])
    ps = random.choice([False, True])
    d = random.choice([1.0, 10.0, 1000.0])
    add(f"infer {raw!r} {d} {'none' if ref is None else repr(ref)} {int(ps)}", f6(py.infer_scale(raw, default_scale=d, ref_temp=ref, is_power_supply=ps)))

for scale in (1.0, 10.0, 100.0, 1000.0, 1_000_000.0):
    for raw in (None, 24000.0, 24100.0, 24123.0, 24200.5):
        add(f"label {scale} {'none' if raw is None else raw}", py.scale_resolution_label(scale, raw_val=raw))

for _ in range(150):
    n = random.randint(0, 120)
    t0 = random.uniform(0, 50)
    pts, t, y = [], t0, random.uniform(15, 30)
    for i in range(n):
        t += random.uniform(0.05, 0.5)
        y += random.uniform(-0.05, 0.1) + (random.uniform(-3, 3) if random.random() < 0.01 else 0)
        pts.append((t, y))
    r = py.compute_rate(deque(pts))
    add(f"rate {n}", f6(r), "".join(f"{a!r} {b!r}\n" for a, b in pts))

for text in ["192.168.1.5", "192.168.1.5:5555", "192.168.1.5:0", "192.168.1.5:70000", "[fe80::1]:5555", "[::1]", "::1", "fe80::1", "10.0.0.1:abc", "phone.local:5555", "  10.1.2.3:5555  ", "[]:5", "[::1]x", "1.2.3", "001.2.3.4", "999.1.1.1", "[2001:db8::2]:123", "1.2.3.4:", "a:b:c"]:
    for dp in (5555, None):
        ip, port = py.split_host_port(text, default_port=dp)
        add(f"split {text} {'none' if dp is None else dp}", "none" if ip is None else f"{ip} {0 if port is None else port}")

for s in ["abc", "a b", "it's", "", "a/b.c-d_e=f:g,h@i%j+k", "$x", "a;b", "日本", "x\ty"]:
    add(f"quote {s}", shlex.quote(s))

def rb(vals): return base64.b64encode(struct.pack(f">{len(vals)}i", *vals)).decode()
for _ in range(60):
    n = random.randint(3, 40)
    adc = sorted(random.sample(range(200, 3500), n))
    if random.random() < 0.1: adc[1] = adc[0]
    scale = random.choice([1000, 10, 1])
    data = [int((45 - i * 70.0 / n) * scale) for i in range(n)]
    lut = py.build_adc_lut(py.decode_dt_be32(rb(adc)), py.decode_dt_be32(rb(data)))
    for x in (adc[0] - 50, adc[0], (adc[0] + adc[-1]) / 2, adc[-1] + 10, random.uniform(adc[0], adc[-1])):
        want = "none" if lut is None else f6(py.interpolate_adc_lut(x, lut))
        add(f"lut {rb(adc)} {rb(data)} {x!r}", want)

tmp = tempfile.mkdtemp()
fps = [
    '{"userId":0,"count":2}\nMax Template: 5\nCurrent operation: null\nlatest sensor status: IDLE\n',
    'FingerprintService {"prints":[{"id":0,"count":1},{"id":10,"count":2}]}\nMax Template : 4\nCurrent operation: EnrollClient\nlatest sensor status : ready\n',
    '{"count": 3}\nenrolled: 3\n',
    'enrolled=7\n',
    'nothing useful here\n',
    '{"x":1} {"id":4,"foo":2,"count":9} {"userId":1}\n',
    'Current operation: AuthenticationClient fingerprint\n',
    'Current operation:\nMax Template:2\n',
    'xenrolled: 5\n',
]
for i, t in enumerate(fps):
    p = os.path.join(tmp, f"fp{i}"); open(p, "w").write(t)
    c, m, e, s = py.parse_fingerprint_output(t)
    add(f"fp {p}", f"{'None' if c is None else c} {'max' if m is not None else 'nomax'} {'-' if m is None else m} {int(e)} {'None' if s is None else s}")

tsx = [
 "Current temperatures from HAL:\n\tTemperature{mValue=31.5, mType=2, mName=battery, mStatus=0}\n\tTemperature{mValue=40.0, mType=0, mName=CPU0, mStatus=0}\n\tTemperature{mValue=29.0, mType=2, mName=usb_therm, mStatus=0}\nCurrent cooling devices from HAL:\n\tCoolingDevice{mValue=1, mType=1, mName=thing}\n",
 "Current temperatures from HAL:\n\tTemperature{mValue=NaN, mType=2, mName=battery, mStatus=0}\n\tTemperature{mValue=25.25, mType=3, mName=batt_something, mStatus=0}\n\tTemperature{mValue=24.0, mType=2, mName=BAT, mStatus=0}\n",
 "Temperature{mValue=22.0, mType=2, mName=sub_batt, mStatus=0} Temperature{mValue=100.0, mType=2, mName=battery}",
]
for i, t in enumerate(tsx):
    p = os.path.join(tmp, f"ts{i}"); open(p, "w").write(t)
    for pref, ref in ((None, None), (None, 24.0), ("battery", None), ("BAT", None), ("nope", None)):
        v, n = py.parse_thermalservice_temp(t, preferred_name=pref, ref_temp=ref)
        add(f"ts {p} {'none' if pref is None else pref} {'none' if ref is None else ref}", "none" if v is None else f"{v:.4f} {n}")

dev = ["List of devices attached\nABC123\tdevice usb:1 product:x\n192.168.1.5:5555\toffline\n* daemon started\nXYZ\tunauthorized\n", "adb server is out of date\nList of devices attached\n\n", "List of devices attached\nonly-serial\n"]
for i, t in enumerate(dev):
    p = os.path.join(tmp, f"dev{i}"); open(p, "w").write(t)
    got = py.parse_adb_devices_output(t)
    add(f"devices {p}", "".join(f"{a},{b};" for a, b, _ in got))

proc = subprocess.run(["./tests/parity"], input="".join(cmds), capture_output=True, text=True, cwd=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
got = proc.stdout.split("\n")
bad = 0
for i, (c, want) in enumerate(zip(cmds, expect)):
    g = got[i] if i < len(got) else "<missing>"
    if g != want:
        bad += 1
        if bad <= 15: print("MISMATCH", c.splitlines()[0][:110], "| want:", want, "| got:", g)
print(f"{len(expect)} cases, {bad} mismatches")
sys.exit(1 if bad else 0)

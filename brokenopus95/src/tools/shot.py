#!/usr/bin/env python3
"""Boot the image headless, drive it over QMP (absolute mouse, keys), take
screenshots, then stop.
    shot.py [--seconds 20] [--at 8,15] [--out /tmp/shot] [--screen 1024x768]
            [--click "t:x,y;..."] [--rclick ...] [--dclick ...] [--drag "t:x,y,dx,dy;..."]
            [--move "t:x,y;..."] [--keys "t:ctrl-alt-delete;..."] [--type "t:text;..."] [qemu args]
PNG screenshots go to <out>_<t>.png and the serial log to <out>.log."""
import argparse, json, os, socket, subprocess, time, zlib, struct

ap = argparse.ArgumentParser()
ap.add_argument("--seconds", type=float, default=20)
ap.add_argument("--at", default="")
ap.add_argument("--out", default="/tmp/shot")
ap.add_argument("--screen", default="1024x768")
for n in ("click", "rclick", "dclick", "drag", "move", "keys", "type"):
    ap.add_argument("--" + n, default="")
args, extra = ap.parse_known_args()
SW, SH = map(int, args.screen.split("x"))
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
qmp_path = args.out + ".qmp"
if os.path.exists(qmp_path):
    os.unlink(qmp_path)
env = dict(os.environ)
env["SERIAL"] = "file:" + args.out + ".log"
p = subprocess.Popen([os.path.join(root, "tools", "run.sh"), "-display", "none", "-qmp",
                      "unix:%s,server,nowait" % qmp_path] + extra, env=env, stdout=subprocess.DEVNULL,
                     stderr=subprocess.STDOUT)
s = None
for _ in range(200):
    try:
        s = socket.socket(socket.AF_UNIX)
        s.connect(qmp_path)
        break
    except OSError:
        time.sleep(0.05)
f = s.makefile("rw")
f.readline()

def qmp(cmd, **a):
    msg = {"execute": cmd}
    if a:
        msg["arguments"] = a
    f.write(json.dumps(msg) + "\n")
    f.flush()
    while True:
        line = f.readline()
        if not line:
            return None
        r = json.loads(line)
        if "return" in r or "error" in r:
            return r

qmp("qmp_capabilities")

def ppm_to_png(src, dst):
    data = open(src, "rb").read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    pix = parts[3]
    raw = b"".join(b"\x00" + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)

def move(x, y):
    qmp("input-send-event", events=[
        {"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (SW - 1))}},
        {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (SH - 1))}}])
    time.sleep(0.05)

def button(b, down):
    qmp("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": b}}])
    time.sleep(0.05)

KEYMAP = {" ": "spc", "\n": "ret", ".": "dot", ",": "comma", "/": "slash", "\\": "backslash", "-": "minus",
          "=": "equal", ";": "semicolon", "'": "apostrophe", ":": "shift-semicolon", "_": "shift-minus",
          "?": "shift-slash", "!": "shift-1", "*": "shift-8", '"': "shift-apostrophe"}

def key(combo):
    # "up@2000" holds the key for 2000 ms
    combo, _, hold = combo.partition("@")
    keys = [{"type": "qcode", "data": k} for k in combo.split("-")]
    if hold:
        qmp("send-key", keys=keys, **{"hold-time": int(hold)})
    else:
        qmp("send-key", keys=keys)
    time.sleep(0.05)

events = []
def add(kind, spec):
    for e in [x for x in spec.split(";") if x]:
        t, rest = e.split(":", 1)
        events.append((float(t), kind, rest))
for t in [x for x in args.at.split(",") if x]:
    events.append((float(t), "shot", t))
for n in ("click", "rclick", "dclick", "drag", "move", "keys", "type"):
    add(n, getattr(args, n))
events.sort(key=lambda e: e[0])
start = time.time()
for t, kind, v in events:
    while time.time() - start < t:
        time.sleep(0.02)
    if kind == "shot":
        ppm = "%s_%s.ppm" % (args.out, v)
        qmp("screendump", filename=ppm)
        if os.path.exists(ppm):
            ppm_to_png(ppm, "%s_%s.png" % (args.out, v))
            os.unlink(ppm)
    elif kind in ("click", "rclick", "dclick", "move"):
        x, y = [int(a) for a in v.split(",")]
        move(x, y)
        if kind != "move":
            b = "right" if kind == "rclick" else "left"
            for _ in range(2 if kind == "dclick" else 1):
                button(b, True)
                button(b, False)
    elif kind == "drag":
        x, y, dx, dy = [int(a) for a in v.split(",")]
        move(x, y)
        button("left", True)
        for i in range(1, 11):
            move(x + dx * i // 10, y + dy * i // 10)
        button("left", False)
    elif kind == "keys":
        key(v)
    elif kind == "type":
        for ch in v:
            if ch.isalpha():
                key(("shift-" if ch.isupper() else "") + ch.lower())
            elif ch.isdigit():
                key(ch)
            elif ch in KEYMAP:
                key(KEYMAP[ch])
while time.time() - start < args.seconds:
    time.sleep(0.1)
try:
    qmp("quit")
except Exception:
    pass
try:
    p.wait(5)
except subprocess.TimeoutExpired:
    p.kill()

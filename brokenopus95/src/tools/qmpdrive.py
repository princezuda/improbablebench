#!/usr/bin/env python3
"""Boot the image headless and drive it from a script over QMP: keys, typing,
mouse, screenshots, and disk changes in the floppy and CD drives, each step
waiting for a time or for a line in the serial log.

    qmpdrive.py SCRIPT [--out build/drive] [--screen 1024x768] [qemu args]

Environment as tools/run.sh (IMG, FLOPPY, FLOPPYB, CDROM, AUDIODEV, ...).
The serial log goes to <out>.log, screenshots to <out>_<name>.png.

Script lines ('#' starts a comment):
    sleep <s>                       wait
    at <s>                          wait until <s> seconds after boot
    waitlog <regex> [timeout s]     wait for a new serial log line matching it
    type <text>                     type the text (the rest of the line, verbatim)
    key <combo>[@ms] ...            QEMU key names, e.g. ret, esc, shift-a, ctrl-alt-delete, up@500
    click|dclick|rclick|move <x>,<y>
    drag <x>,<y>,<dx>,<dy>
    shot <name>                     screenshot
    shots <name> <every s> <count>  a series of screenshots
    change <drive> <image> [ro]     put a disk in: drive is floppy0, floppy1 or ide1-cd0
    eject <drive>
    monitor <command>               any QEMU monitor command
    quit
"""
import argparse
import json
import os
import re
import shlex
import socket
import struct
import subprocess
import sys
import time
import zlib

ap = argparse.ArgumentParser()
ap.add_argument("script")
ap.add_argument("--out", default="build/drive")
ap.add_argument("--screen", default="1024x768")
args, extra = ap.parse_known_args()
SW, SH = map(int, args.screen.split("x"))
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
out = os.path.abspath(args.out)
qmp_path = out + ".qmp"
log_path = out + ".log"
for p in (qmp_path, log_path):
    if os.path.exists(p):
        os.unlink(p)
env = dict(os.environ)
env["SERIAL"] = "file:" + log_path
proc = subprocess.Popen([os.path.join(root, "tools", "run.sh"), "-display", "none", "-qmp",
                         "unix:%s,server,nowait" % qmp_path] + extra, env=env, stdout=subprocess.DEVNULL,
                        stderr=subprocess.STDOUT)
s = None
for _ in range(400):
    try:
        s = socket.socket(socket.AF_UNIX)
        s.connect(qmp_path)
        break
    except OSError:
        s = None
        time.sleep(0.05)
if not s:
    sys.exit("no QMP socket")
f = s.makefile("rw")
f.readline()
T0 = time.time()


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


def say(msg):
    print("[%7.1f] %s" % (time.time() - T0, msg), flush=True)


def hmp(line):
    r = qmp("human-monitor-command", **{"command-line": line})
    say("monitor: %s -> %s" % (line, ((r or {}).get("return") or (r or {}).get("error") or "").strip() or "ok"))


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


def shot(name):
    ppm = "%s_%s.ppm" % (out, name)
    qmp("screendump", filename=ppm)
    if os.path.exists(ppm):
        ppm_to_png(ppm, "%s_%s.png" % (out, name))
        os.unlink(ppm)
        say("shot %s_%s.png" % (out, name))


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
          "?": "shift-slash", "!": "shift-1", "*": "shift-8", '"': "shift-apostrophe", "[": "bracket_left",
          "]": "bracket_right", "<": "shift-comma", ">": "shift-dot", "+": "shift-equal"}


def key(combo):
    combo, _, hold = combo.partition("@")
    keys = [{"type": "qcode", "data": k} for k in combo.split("-")]
    if hold:
        qmp("send-key", keys=keys, **{"hold-time": int(hold)})
    else:
        qmp("send-key", keys=keys)
    time.sleep(0.06)


log_pos = [0]


def waitlog(rx, timeout):
    end = time.time() + timeout
    pat = re.compile(rx)
    while time.time() < end:
        try:
            with open(log_path, "rb") as lf:
                lf.seek(log_pos[0])
                data = lf.read()
        except OSError:
            data = b""
        text = data.decode("latin-1")
        lines = text.split("\n")
        consumed = 0
        for ln in lines[:-1]:
            consumed += len(ln) + 1
            if pat.search(ln):
                log_pos[0] += consumed
                say("log: " + ln.strip()[:150])
                return True
        log_pos[0] += consumed
        if proc.poll() is not None:
            return False
        time.sleep(0.2)
    say("waitlog timed out: " + rx)
    return False


for raw in open(args.script):
    line = raw.rstrip("\n")
    if not line.strip() or line.lstrip().startswith("#"):
        continue
    cmd, _, rest = line.strip().partition(" ")
    if cmd == "sleep":
        time.sleep(float(rest))
    elif cmd == "at":
        while time.time() - T0 < float(rest):
            time.sleep(0.05)
    elif cmd == "waitlog":
        m = re.match(r"(.*?)(?:\s+(\d+(?:\.\d+)?))?$", rest)
        waitlog(m.group(1), float(m.group(2) or 60))
    elif cmd == "type":
        for ch in rest:
            if ch.isalpha():
                key(("shift-" if ch.isupper() else "") + ch.lower())
            elif ch.isdigit():
                key(ch)
            elif ch in KEYMAP:
                key(KEYMAP[ch])
    elif cmd == "key":
        for k in rest.split():
            key(k)
    elif cmd in ("click", "dclick", "rclick", "move"):
        x, y = [int(a) for a in rest.split(",")]
        move(x, y)
        if cmd != "move":
            b = "right" if cmd == "rclick" else "left"
            for _ in range(2 if cmd == "dclick" else 1):
                button(b, True)
                button(b, False)
    elif cmd == "drag":
        x, y, dx, dy = [int(a) for a in rest.split(",")]
        move(x, y)
        button("left", True)
        for i in range(1, 11):
            move(x + dx * i // 10, y + dy * i // 10)
        button("left", False)
    elif cmd == "shot":
        shot(rest.strip())
    elif cmd == "shots":
        name, every, count = rest.split()
        for i in range(int(count)):
            shot("%s%02d" % (name, i))
            time.sleep(float(every))
    elif cmd == "change":
        w = shlex.split(rest)
        hmp("change %s %s raw %s" % (w[0], os.path.abspath(w[1]),
                                     "read-only" if len(w) > 2 and w[2] == "ro" else "read-write"))
    elif cmd == "eject":
        hmp("eject -f %s" % rest.strip())
    elif cmd == "monitor":
        hmp(rest)
    elif cmd == "quit":
        break
    else:
        sys.exit("unknown script command: " + line)
try:
    qmp("quit")
except Exception:
    pass
try:
    proc.wait(10)
except subprocess.TimeoutExpired:
    proc.kill()

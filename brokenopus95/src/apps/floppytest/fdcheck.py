#!/usr/bin/env python3
"""Run the Infinity 95 floppy disk test end to end and check it.

    python3 apps/floppytest/fdcheck.py [--no-build] [--out DIR] [--timeout S]

1. builds the test disks with tools/mkfloppy.py (nothing from outside the
   repository): PA/PB (1.44 MB, labels PHYS_A / PHYS_B), P720 (720 KB), POLD
   (a DOS 3.3 disk without a serial number), BLANK (unformatted), PWP (to be
   inserted write protected), and for D:\\FLOPPY the virtual-drive images V1,
   V2 (1.44 MB) and V720, and a file that is not an image
2. make image TESTCFG=FLOPPYTEST.CFG DROOT=<out>/droot
3. boots QEMU with PA in the floppy drive A: (FLOPPY=), serial to a log and a
   QMP socket; every "floppytest: host: change A <disk> [ro]" or
   "floppytest: host: eject A" in the log becomes a monitor command
   ("change floppy0 <image> raw read-write|read-only", "eject -f floppy0";
   QEMU's default would keep the previous disk's write protection)
4. checks the log: every check "ok", 0 failures, no kernel panic.
"""
import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mkfloppy  # noqa: E402


def pattern(n, seed):
    return bytes(((i * 7 + (i >> 8) * 13 + seed) & 0xFF) for i in range(n))


def build_disks(out):
    os.makedirs(os.path.join(out, "droot", "FLOPPY"), exist_ok=True)
    mk = mkfloppy.make_image
    mk(os.path.join(out, "PA.IMA"), 1440, "PHYS_A", {
        "HELLO.TXT": b"Hello from disk A\r\n", "BIG.BIN": pattern(200000, 1),
        "SUB/DEEP.TXT": b"Deep in a folder on disk A\r\n"}, 0x11112222)
    mk(os.path.join(out, "PB.IMA"), 1440, "PHYS_B", {"HELLO.TXT": b"Hello from disk B\r\n"}, 0x33334444)
    mk(os.path.join(out, "P720.IMA"), 720, "LOW_DENS", {"HELLO.TXT": b"Hello from a 720 KB disk\r\n"}, 0x55556666)
    mk(os.path.join(out, "POLD.IMA"), 1440, None, {"OLDDISK.TXT": b"Made by DOS 3.3\r\n",
                                                   "DATA.BIN": pattern(70000, 5)}, 0, old=True)
    mkfloppy.blank_image(os.path.join(out, "BLANK.IMA"), 1440)
    mk(os.path.join(out, "PWP.IMA"), 1440, "PHYS_WP", {"HELLO.TXT": b"Hello from a write-protected disk\r\n"},
       0x77778888)
    fl = os.path.join(out, "droot", "FLOPPY")
    mk(os.path.join(fl, "V1.IMA"), 1440, "VIRT_ONE", {"HELLO.TXT": b"virtual one\r\n"}, 0x0A0A0001)
    mk(os.path.join(fl, "V2.IMA"), 1440, "VIRT_TWO", {"HELLO.TXT": b"virtual two\r\n"}, 0x0A0A0002)
    mk(os.path.join(fl, "V720.IMA"), 720, "VIRT_720", {"HELLO.TXT": b"virtual 720\r\n"}, 0x0A0A0003)
    with open(os.path.join(fl, "NOTANIMG.TXT"), "wb") as f:
        f.write(b"This is not a floppy disk image.\r\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "floppytest"))
    ap.add_argument("--timeout", type=float, default=300)
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    build_disks(out)
    if not args.no_build:
        subprocess.check_call(["make", "-s", "image", "TESTCFG=FLOPPYTEST.CFG", "DROOT=" + os.path.join(out, "droot")],
                              cwd=ROOT, stdout=subprocess.DEVNULL)
    log, qmp_path = os.path.join(out, "serial.log"), os.path.join(out, "qmp.sock")
    for p in (log, qmp_path):
        if os.path.exists(p):
            os.unlink(p)
    env = dict(os.environ, FLOPPY=os.path.join(out, "PA.IMA"), SERIAL="file:" + log)
    q = subprocess.Popen([os.path.join(ROOT, "tools", "run.sh"), "-display", "none", "-qmp",
                          "unix:%s,server,nowait" % qmp_path], env=env, cwd=ROOT, stdout=subprocess.DEVNULL,
                         stderr=subprocess.STDOUT)
    s = None
    for _ in range(200):
        try:
            s = socket.socket(socket.AF_UNIX)
            s.connect(qmp_path)
            break
        except OSError:
            s = None
            time.sleep(0.05)
    if not s:
        print("no QMP socket")
        q.kill()
        return 2
    f = s.makefile("rw")
    f.readline()

    def qmp(cmd, **a):
        f.write(json.dumps({"execute": cmd, "arguments": a} if a else {"execute": cmd}) + "\n")
        f.flush()
        while True:
            r = json.loads(f.readline())
            if "return" in r or "error" in r:
                return r
    qmp("qmp_capabilities")

    def hmp(line):
        r = qmp("human-monitor-command", **{"command-line": line})
        print("monitor: %s -> %s" % (line, (r.get("return") or r.get("error") or "").strip() or "ok"))

    start, done, finished = time.time(), 0, False
    while time.time() - start < args.timeout:
        time.sleep(0.2)
        text = open(log, errors="replace").read() if os.path.exists(log) else ""
        cmds = re.findall(r"floppytest: host: (.+?)\s*$", text, re.M)
        for c in cmds[done:]:
            w = c.split()
            time.sleep(0.3)
            if w[0] == "change":
                img = os.path.join(out, w[2] + ".IMA")
                hmp("change floppy0 %s raw %s" % (img, "read-only" if len(w) > 3 and w[3] == "ro" else "read-write"))
            elif w[0] == "eject":
                hmp("eject -f floppy0")
            done += 1
        if "floppytest: finished" in text or "KERNEL PANIC" in text:
            finished = True
            time.sleep(1.0)
            break
    try:
        qmp("quit")
    except Exception:
        pass
    q.wait(timeout=20)
    text = open(log, errors="replace").read()
    results = re.findall(r"floppytest: (.+?)\s+(ok|FAILED)\s*$", text, re.M)
    failed = [r[0].strip() for r in results if r[1] == "FAILED"]
    m = re.search(r"floppytest: finished, (\d+) checks, (\d+) failures", text)
    print("log: %d checks, %d ok, %d failed%s" % (len(results), len(results) - len(failed), len(failed),
                                                  "" if finished else " (did not finish)"))
    for x in failed:
        print("  FAILED: " + x)
    # the DOS program's own lines (DOS.LOG goes to the serial port too)
    for line in re.findall(r"^.*(?:INT 1[13E]h|INT 2[145]h).*FAIL.*$", text, re.M):
        print("  DOS: " + line.strip())
    if "KERNEL PANIC" in text:
        print("  KERNEL PANIC in the log")
    bad = len(failed) + (0 if m and finished else 1) + ("KERNEL PANIC" in text)
    print("RESULT: %s" % ("PASS" if not bad else "FAIL (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

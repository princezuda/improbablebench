#!/usr/bin/env python3
"""Run the Infinity 95 CD-ROM test end to end and check it.

    python3 apps/cdtest/cdcheck.py [--no-build] [--no-eject] [--out DIR]

1. tools/mkiso.py testset build/cdtest (the test ISO, and for D: the .iso /
   .cue/.bin images, manifests and the audio track table)
2. make image TESTCFG="CDTEST.CFG=eject" DROOT=build/cdtest/droot
3. boots QEMU with the ISO in the ATAPI drive (CDROM=), audio to a WAV file,
   serial to a log, and a QMP socket; when CDTEST.EXE logs "waiting for
   eject" it ejects the disc through the monitor, on "waiting for insert" it
   puts it back, and on "finished" it stops QEMU
4. checks the log (every check "ok", 0 failures) and the recording: the tone
   of track 2 (500 Hz) and track 3 (750 Hz) where CDTEST marked their start,
   and silence after the stop - so the audio provably went from the virtual
   disc's .bin through READ CD and the kernel mixer to the Sound Blaster.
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
sys.path.insert(0, os.path.join(ROOT, "apps", "sndtest"))
import sndcheck  # noqa: E402  (read_wav, analyse)

EXPECT = [("cd track 2 500Hz start", 500.0, 0.35, 1.0), ("cd track 3 750Hz start", 750.0, 0.35, 0.6)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--no-eject", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "cdtest"))
    ap.add_argument("--timeout", type=float, default=240)
    args = ap.parse_args()
    out = args.out
    if not args.no_build:
        subprocess.check_call([sys.executable, os.path.join(ROOT, "tools", "mkiso.py"), "testset", out])
        cfg = "CDTEST.CFG" if args.no_eject else "CDTEST.CFG=eject"
        subprocess.check_call(["make", "-s", "image", "TESTCFG=" + cfg, "DROOT=" + os.path.join(out, "droot")],
                              cwd=ROOT, stdout=subprocess.DEVNULL)
    iso = os.path.join(out, "cd.iso")
    log, wav, qmp_path = os.path.join(out, "serial.log"), os.path.join(out, "audio.wav"), os.path.join(out, "qmp.sock")
    for p in (log, wav, qmp_path):
        if os.path.exists(p):
            os.unlink(p)
    env = dict(os.environ, CDROM=iso, SERIAL="file:" + log, AUDIODEV="wav,path=" + wav)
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

    start, done_eject, done_insert, finished = time.time(), False, False, False
    while time.time() - start < args.timeout:
        time.sleep(0.2)
        text = open(log, errors="replace").read() if os.path.exists(log) else ""
        if not done_eject and "cdtest: waiting for eject" in text:
            time.sleep(0.5)
            hmp("eject -f ide1-cd0")
            done_eject = True
        if not done_insert and "cdtest: waiting for insert" in text:
            time.sleep(0.5)
            hmp("change ide1-cd0 %s raw" % iso)
            done_insert = True
        if "cdtest: finished" in text or "KERNEL PANIC" in text:
            finished = True
            time.sleep(1.0)
            break
    try:
        qmp("quit")
    except Exception:
        pass
    q.wait(timeout=20)
    text = open(log, errors="replace").read()
    results = re.findall(r"cdtest: (.+?)\s+(ok|FAILED)\s*$", text, re.M)
    failed = [r[0].strip() for r in results if r[1] == "FAILED"]
    m = re.search(r"cdtest: finished, (\d+) checks, (\d+) failures", text)
    print("log: %d checks, %d ok, %d failed%s" % (len(results), len(results) - len(failed), len(failed),
                                                  "" if finished else " (did not finish)"))
    for x in failed:
        print("  FAILED: " + x)
    if "KERNEL PANIC" in text:
        print("  KERNEL PANIC in the log")
    bad = len(failed) + (0 if m and finished else 1) + ("KERNEL PANIC" in text)
    # the recording
    rate, mono = sndcheck.read_wav(wav)
    marks = {mm.group(1): int(mm.group(2)) for mm in re.finditer(r"cdtest: (.+?) at frame (\d+)", text)}
    print("recording: %.1f s at %d Hz" % (len(mono) / rate, rate))
    for what, hz, off, length in EXPECT:
        if what not in marks:
            print("  %-26s not in the log  FAIL" % what)
            bad += 1
            continue
        a = marks[what] + int(off * rate)
        db, fr = sndcheck.analyse(mono[a:a + int(length * rate)], rate)
        ok = db > -40 and abs(fr - hz) / hz < 0.02
        print("  %-26s level %6.1f dBFS, dominant %7.2f Hz (expected %g)  %s" % (what, db, fr, hz,
                                                                               "ok" if ok else "FAIL"))
        bad += not ok
    if "cd stop" in marks:
        a = marks["cd stop"] + int(0.4 * rate)
        db, _ = sndcheck.analyse(mono[a:a + int(0.5 * rate)], rate)
        ok = db < -60
        print("  %-26s level %6.1f dBFS after the stop  %s" % ("cd stop", db, "ok" if ok else "FAIL"))
        bad += not ok
    print("RESULT: %s" % ("PASS" if not bad else "FAIL (%d)" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

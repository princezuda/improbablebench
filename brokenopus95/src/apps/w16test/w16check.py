#!/usr/bin/env python3
"""Check the notes KQ7TEST plays, in a W16TEST recording.

    AUDIODEV=wav,path=/tmp/w.wav SERIAL=file:/tmp/w.log timeout 200 tools/run.sh -display none
    python3 apps/w16test/w16check.py /tmp/w.wav /tmp/w.log

W16TEST logs "w16test: kq7 run at N bpp at frame F" (F the output frame
being heard) just before it starts KQ7TEST, and the serial log stamps every
line with the kernel time, so a KQ7TEST line's place in the recording is
F + (its time - the mark's time) * rate. In each of the two runs (true
colour, then 256 colours) KQ7TEST plays, through 16-bit MMSYSTEM:

    midiOutShortMsg   C5 523 Hz, E5 659 Hz, G5 784 Hz from "midi note 72/76/79 start"
    the MCI sequencer A4 440 Hz 0-400 ms, D5 587 Hz 500-900 ms of KQ7.MID,
                      by mciSendString ("sequencer string play start") and by
                      mciSendCommand MCI_PLAY with MCI_WAIT ("sequencer command play start")

Each note's window must show its pitch as the dominant frequency.
Pure Python (the FFT helpers of apps/sndtest/sndcheck.py).
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sndtest"))
import sndcheck  # noqa: E402

STAMP_RE = re.compile(r"^\[\s*(\d+\.\d+)\]")
RUN_RE = re.compile(r"w16test: kq7 run at (\d+) bpp at frame (\d+)")
NOTE_RE = re.compile(r"KQ7TEST: (midi note \d+ start|sequencer string play start|sequencer command play start)")
SHORT = {"midi note 72 start": ("C5", 523.25), "midi note 76 start": ("E5", 659.26),
         "midi note 79 start": ("G5", 783.99)}
SEQ = [("A4", 440.00, 0), ("D5", 587.33, 500)]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    rate, mono = sndcheck.read_wav(sys.argv[1])
    runs = []                   # [bpp, mark frame, mark time, {event: time}]
    for line in open(sys.argv[2], errors="replace"):
        st = STAMP_RE.match(line)
        if not st:
            continue
        t = float(st.group(1))
        m = RUN_RE.search(line)
        if m:
            runs.append([int(m.group(1)), int(m.group(2)), t, {}])
            continue
        m = NOTE_RE.search(line)
        if m and runs:
            runs[-1][3].setdefault(m.group(1), t)
    print("recording: %.2f s at %d Hz, %d KQ7TEST runs" % (len(mono) / rate, rate, len(runs)))
    failures = checked = 0

    def verdict(what, ok, text):
        nonlocal failures, checked
        checked += 1
        failures += not ok
        print("  %-40s %s  %s" % (what, text, "ok" if ok else "FAIL"))

    def check(what, frame0, t0, t, a_ms, b_ms, hz):
        start = frame0 + int((t - t0) * rate)
        s = mono[start + a_ms * rate // 1000:start + b_ms * rate // 1000]
        if len(s) < rate // 20:
            verdict(what, False, "beyond the end of the recording")
            return
        db, f = sndcheck.analyse(s, rate)
        err = (f - hz) / hz * 100
        verdict(what, db > -50 and abs(err) <= 2, "%6.1f dBFS %8.2f Hz (expected %7.2f, %+.2f%%)" % (db, f, hz, err))

    if len(runs) != 2:
        verdict("two KQ7TEST runs in the log", False, "%d found" % len(runs))
    for bpp, frame0, t0, ev in runs:
        for key, (name, hz) in SHORT.items():
            if key not in ev:
                verdict("%d bpp %s" % (bpp, key), False, "not in the log")
                continue
            check("%d bpp midiOutShortMsg %s" % (bpp, name), frame0, t0, ev[key], 100, 350, hz)
        for key, how in (("sequencer string play start", "mciSendString"),
                         ("sequencer command play start", "mciSendCommand")):
            if key not in ev:
                verdict("%d bpp %s" % (bpp, key), False, "not in the log")
                continue
            for name, hz, at in SEQ:
                check("%d bpp %s %s" % (bpp, how, name), frame0, t0, ev[key], at + 100, at + 350, hz)
    print("%d checked, %d failed" % (checked, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

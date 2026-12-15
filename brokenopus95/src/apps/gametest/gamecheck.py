#!/usr/bin/env python3
"""Check the recording of GAMETEST's sound phase.

Boot an image with C:\\INFINITY\\GAMETEST.CFG (e.g. containing "sound"),
recording the audio and the serial log:

    AUDIODEV=wav,path=/tmp/g.wav SERIAL=file:/tmp/g.log timeout 90 tools/run.sh -display none
    python3 apps/gametest/gamecheck.py /tmp/g.wav /tmp/g.log

GAMETEST logs "gametest: <step> at frame N" with N the output frame being
heard as the step starts. The Format 1 MIDI file it plays three ways
(midiOutShortMsg from a 1 ms timer, midiStream, the MCI sequencer) has five
notes on two channels from two tracks and a tempo change at tick 360:

    A4 440 Hz 0-417 ms, E5 659 Hz 500-917, C5 523 Hz 1000-1417,
    G5 784 Hz 1500-2333 (60 bpm from here), D5 587 Hz 2500-3333

Each note's window must show its pitch as the dominant frequency, and G5 must
still sound 500-800 ms after it starts (it would have ended at 417 ms had the
tempo change been missed). The mixing step plays a 1000 Hz waveOut stream
refilled from WOM_DONE, a looping 330 Hz DirectSound buffer, and from "mix
shot start" a 440 Hz buffer played at double rate (880 Hz): each tone must be
present where it should be and absent where it should not, and the waveOut
stream must not drop out in any 50 ms window. Pure Python (shares the FFT
helpers with apps/sndtest/sndcheck.py).
"""
import math
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sndtest"))
import sndcheck  # noqa: E402

MARK_RE = re.compile(r"gametest: (.+?) at frame (\d+)")
NOTES = [  # (name, Hz, start ms, end ms)
    ("A4", 440.00, 0, 417),
    ("E5", 659.26, 500, 917),
    ("C5", 523.25, 1000, 1417),
    ("G5", 783.99, 1500, 2333),
    ("D5", 587.33, 2500, 3333),
]


def tone(samples, rate, hz):
    """amplitude of a sine at hz in samples (Goertzel over a Hann window), full scale 32768"""
    n = len(samples)
    if n < 64:
        return 0.0
    w = 2 * math.pi * hz / rate
    coeff = 2 * math.cos(w)
    s1 = s2 = 0.0
    wsum = 0.0
    for i, x in enumerate(samples):
        h = 0.5 - 0.5 * math.cos(2 * math.pi * i / (n - 1))
        wsum += h
        s0 = x * h + coeff * s1 - s2
        s2 = s1
        s1 = s0
    power = s1 * s1 + s2 * s2 - coeff * s1 * s2
    return 2 * math.sqrt(max(power, 0.0)) / wsum


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    rate, mono = sndcheck.read_wav(sys.argv[1])
    marks = {}
    for line in open(sys.argv[2], errors="replace"):
        m = MARK_RE.search(line)
        if m:
            marks.setdefault(m.group(1), int(m.group(2)))
    print("recording: %.2f s at %d Hz, %d marks" % (len(mono) / rate, rate, len(marks)))
    failures = 0
    checked = 0

    def seg(mark, a_ms, b_ms):
        s = marks[mark] + a_ms * rate // 1000
        return mono[s:marks[mark] + b_ms * rate // 1000]

    def verdict(what, ok, text):
        nonlocal failures, checked
        checked += 1
        failures += not ok
        print("  %-34s %s  %s" % (what, text, "ok" if ok else "FAIL"))

    for path, notes in (("smf shortmsg start", NOTES), ("smf stream start", NOTES), ("smf mci start", NOTES),
                        ("smf mci loop start", NOTES[:2])):
        if path not in marks:
            verdict(path, False, "not in the log")
            continue
        for name, hz, a, b in notes:
            s = seg(path, a + 100, a + 350)
            if len(s) < rate // 20:
                verdict("%s %s" % (path, name), False, "beyond the end of the recording")
                continue
            db, f = sndcheck.analyse(s, rate)
            err = (f - hz) / hz * 100
            verdict("%s %s" % (path[4:-6], name), db > -50 and abs(err) <= 2,
                    "%6.1f dBFS %8.2f Hz (expected %7.2f, %+.2f%%)" % (db, f, hz, err))
            if name == "G5":
                s = seg(path, a + 500, a + 800)
                db, f = sndcheck.analyse(s, rate)
                err = (f - hz) / hz * 100
                verdict("%s G5 held at 60 bpm" % path[4:-6], db > -50 and abs(err) <= 2,
                        "%6.1f dBFS %8.2f Hz 500-800 ms in" % (db, f))

    if "mix start" in marks and "mix shot start" in marks:
        s = seg("mix start", 300, 900)
        a1000, a330, a880 = tone(s, rate, 1000), tone(s, rate, 330), tone(s, rate, 880)
        verdict("mix: waveOut 1000 + dsound 330", a1000 > 300 and a330 > 300 and a880 < 0.1 * min(a1000, a330),
                "1000 Hz %5.0f, 330 Hz %5.0f, 880 Hz %5.0f" % (a1000, a330, a880))
        s = seg("mix shot start", 80, 420)
        a1000, a330, a880 = tone(s, rate, 1000), tone(s, rate, 330), tone(s, rate, 880)
        verdict("mix: + dsound 440 at double rate", a1000 > 300 and a330 > 300 and a880 > 300,
                "1000 Hz %5.0f, 330 Hz %5.0f, 880 Hz %5.0f" % (a1000, a330, a880))
        s = seg("mix shot start", 650, 950)
        a880 = tone(s, rate, 880)
        a1000 = tone(s, rate, 1000)
        verdict("mix: one-shot over after 0.5 s", a880 < 0.1 * a1000, "880 Hz %5.0f, 1000 Hz %5.0f" % (a880, a1000))
        levels = []
        for k in range(40):
            levels.append(tone(seg("mix start", 200 + 50 * k, 250 + 50 * k), rate, 1000))
        med = sorted(levels)[len(levels) // 2]
        worst = min(levels)
        verdict("mix: waveOut stream never drops out", med > 300 and worst > 0.6 * med,
                "1000 Hz per 50 ms: median %5.0f, lowest %5.0f" % (med, worst))
    else:
        verdict("mix", False, "marks missing")
    print("%d checked, %d failed" % (checked, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

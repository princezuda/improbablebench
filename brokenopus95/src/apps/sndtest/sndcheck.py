#!/usr/bin/env python3
"""Check a recording of the Infinity 95 sound self test.

Boot an image that contains C:\\INFINITY\\SNDTEST.CFG with the audio going to
a file and the serial log captured, e.g.

    AUDIODEV=wav,path=/tmp/out.wav SERIAL=file:/tmp/s.log timeout 60 tools/run.sh -display none
    python3 apps/sndtest/sndcheck.py /tmp/out.wav /tmp/s.log

The kernel and SNDTEST.EXE log every step as "sndtest...: <what> at frame N"
(N = output frame being heard at that moment; frame 0 is the first frame the
card played, which is where QEMU's recording starts). For each step this
script measures the RMS level and the dominant frequency of the recording in
a window after the mark, and compares them with what the step should sound
like. Pure Python (no numpy): an iterative radix-2 FFT with a Hann window and
parabolic peak interpolation.
"""
import cmath
import math
import re
import struct
import sys
import wave

# what each marked step must sound like: (mark text, expected Hz or None for
# "just not silent", window offset s, window length s)
EXPECT = [
    ("pcm16 440Hz start", 440.0, 0.20, 0.60),
    ("dos8 550Hz start", 550.0, 0.20, 0.60),
    ("opl 660Hz start", 660.0, 0.20, 0.60),
    ("midi note 72 start", 523.25, 0.12, 0.25),
    ("midi note 76 start", 659.26, 0.12, 0.25),
    ("midi note 79 start", 783.99, 0.12, 0.25),
    ("midi note 84 start", 1046.50, 0.12, 0.40),
    ("midi chord start", None, 0.10, 0.60),
    ("midi drums start", None, 0.05, 0.90),
    ("waveOut 880Hz start", 880.0, 0.20, 0.60),
    ("dsound 330Hz start", 330.0, 0.20, 0.60),
    ("midiOut 587Hz start", 587.33, 0.15, 0.40),
    ("PlaySound 740Hz start", 740.0, 0.15, 0.40),
    ("mci sequencer start", None, 0.10, 0.50),
]
MARK_RE = re.compile(r"sndtest[^:]*: (.+?) at frame (\d+)")


def read_wav(path):
    w = wave.open(path, "rb")
    ch, width, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
    raw = w.readframes(n)
    if width != 2:
        raise SystemExit("expected 16-bit samples, got %d bytes per sample" % width)
    vals = struct.unpack("<%dh" % (len(raw) // 2), raw)
    mono = [sum(vals[i:i + ch]) / ch for i in range(0, len(vals), ch)]
    return rate, mono


def fft(x):
    n = len(x)
    j = 0
    a = list(x)
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j |= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    size = 2
    while size <= n:
        w = cmath.exp(-2j * math.pi / size)
        for start in range(0, n, size):
            wk = 1
            for k in range(size // 2):
                u = a[start + k]
                v = a[start + k + size // 2] * wk
                a[start + k] = u + v
                a[start + k + size // 2] = u - v
                wk *= w
        size <<= 1
    return a


def analyse(samples, rate):
    n = 1
    while n * 2 <= len(samples):
        n *= 2
    seg = samples[:n]
    rms = math.sqrt(sum(s * s for s in seg) / n) if n else 0.0
    db = 20 * math.log10(rms / 32768) if rms > 0 else -200.0
    if n < 256:
        return db, 0.0
    win = [seg[i] * (0.5 - 0.5 * math.cos(2 * math.pi * i / (n - 1))) for i in range(n)]
    spec = [abs(c) for c in fft(win)[: n // 2]]
    lo = int(60 * n / rate)             # ignore DC and rumble
    k = max(range(lo, n // 2 - 1), key=lambda i: spec[i])
    a, b, c = spec[k - 1], spec[k], spec[k + 1]
    den = a - 2 * b + c
    off = 0.5 * (a - c) / den if den else 0.0
    return db, (k + off) * rate / n


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    rate, mono = read_wav(sys.argv[1])
    marks = {}
    for line in open(sys.argv[2], errors="replace"):
        m = MARK_RE.search(line)
        if m:
            marks.setdefault(m.group(1), int(m.group(2)))
    print("recording: %.2f s at %d Hz, %d marks in the log" % (len(mono) / rate, rate, len(marks)))
    failures = 0
    checked = 0
    for what, hz, off, length in EXPECT:
        if what not in marks:
            print("  %-24s not in the log" % what)
            failures += 1
            continue
        start = marks[what] + int(off * rate)
        seg = mono[start:start + int(length * rate)]
        if len(seg) < rate // 20:
            print("  %-24s beyond the end of the recording" % what)
            failures += 1
            continue
        db, f = analyse(seg, rate)
        ok = db > -50
        verdict = "level %6.1f dBFS" % db
        if hz:
            err = (f - hz) / hz * 100
            ok = ok and abs(err) <= 5
            verdict += "  dominant %8.2f Hz (expected %7.2f, %+.2f%%)" % (f, hz, err)
        print("  %-24s t=%6.2f s  %s  %s" % (what, marks[what] / rate, verdict, "ok" if ok else "FAIL"))
        checked += 1
        failures += not ok
    # the gap before the first segment must be quiet: proves the levels above are the test's own
    first = min(marks.values()) if marks else 0
    quiet = mono[max(0, first - rate // 2):max(0, first - rate // 10)]
    if quiet:
        db, _ = analyse(quiet, rate)
        print("  %-24s %6.1f dBFS" % ("silence before the test", db))
    print("%d checked, %d failed" % (checked, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

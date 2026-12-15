#!/usr/bin/env python3
"""Check what the game-technique DOS tests produced (apps/dostest/run_dosgames.sh).

    gamecheck.py SERIAL_LOG WAV FRAME_DIR

1. Verdicts: every "dostest: <program> ... ok" line of DOSTEST.EXE, and the
   "check <name>: ok|FAIL" lines the programs send to the debug port.
2. Frames: every BMP a program saved is compared pixel for pixel with this
   script's own rendering of what the program drew (the same formulas, the
   same palette). A frame is either right or it is a failure.
3. Sound: the programs log "mark: <text> at frame N" (N = the output frame
   being heard at that moment). For each expected mark the recording after it
   is analysed (Hann window, radix-2 FFT, parabolic peak interpolation, as in
   apps/sndtest/sndcheck.py) and the expected tones must be there.
4. Measurements: "val <name> <number>" lines are printed, and the ones with a
   known correct range are checked here too.
Exit code 0 when everything passed. Pure Python, no numpy.
"""
import math
import os
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sndtest"))
import sndcheck  # noqa: E402  (fft, read_wav)


def rgb6(r, g, b):
    return ((r << 2) | (r >> 4), (g << 2) | (g >> 4), (b << 2) | (b >> 4))


# ------------------------------------------------------------------ BMP
def read_bmp(path):
    d = open(path, "rb").read()
    if d[:2] != b"BM":
        raise ValueError("not a BMP")
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    if bpp != 24:
        raise ValueError("expected 24 bpp")
    rowb = (w * 3 + 3) & ~3
    rows = []
    for y in range(h):
        base = off + (h - 1 - y) * rowb
        r = []
        for x in range(w):
            b, g, rr = d[base + x * 3], d[base + x * 3 + 1], d[base + x * 3 + 2]
            r.append((rr, g, b))
        rows.append(r)
    return w, h, rows


def compare(rows, w, h, ref):
    """ref(x, y) -> (r, g, b); returns (mismatches, first mismatch text)"""
    bad = 0
    first = ""
    for y in range(h):
        for x in range(w):
            want = ref(x, y)
            if want is not None and rows[y][x] != want:
                if not bad:
                    first = "first at (%d,%d): got %s want %s" % (x, y, rows[y][x], want)
                bad += 1
    return bad, first


# ------------------------------------------------------------------ KEENGFX
def keen_pal():
    return [rgb6((c * 4) & 63, (c * 13 + 7) & 63, (c * 29 + 3) & 63) for c in range(16)]


def keen_tile_colour(t, px, py):
    return (t + (px >> 2) + ((py >> 2) << 1) + (((px ^ py) & 1) << 3)) & 15


def keen_play(vx, vy):
    if vy >= 224:
        return 0
    dx, dy = vx - 40, vy - 50
    if 0 <= dx < 16 and 0 <= dy < 16 and abs(2 * dx - 15) + abs(2 * dy - 15) <= 14:
        return (dx + dy) & 15
    tx, ty = vx >> 4, vy >> 4
    return keen_tile_colour((tx * 7 + ty * 3) & 15, vx & 15, vy & 15)


def keen_status(x, y):
    xb, i = x >> 3, x & 7
    if i < 4:
        return ((xb + (y >> 3)) & 7) | 8
    return (xb * 3 + y) & 7


def keen_frame(sx, sy, compat):
    pal = keen_pal()

    def ref(x, y):
        if y < 160:
            return pal[keen_play(sx + x, sy + y)]
        return pal[keen_status(x if compat else x + (sx & 7), y - 160)]

    return (320, 200, ref)


# ------------------------------------------------------------------ WOLFGFX
def wolf_pal6():
    return [(i >> 2, (5 * i) & 63, (255 - i) >> 2) for i in range(256)]


def wolf_view(x, y):
    h = 16 + (x * 37) % 140
    top = (160 - h) // 2
    if y < top:
        return 25
    if y >= top + h:
        return 26
    return 64 + ((y - top + x) & 127)


def wolf_bar(x, y):
    return 128 + (((x >> 3) ^ (y >> 2)) & 63)


def wolf_frame(which, fade):
    pal = [rgb6(*[(v * (8 - fade)) >> 3 for v in e]) for e in wolf_pal6()]
    if which == 1:
        return (320, 200, lambda x, y: pal[wolf_view(x, y) if y < 160 else wolf_bar(x, y - 160)])
    return (320, 200, lambda x, y: pal[(x + 2 * y) & 255])


# ------------------------------------------------------------------ LEMM
EGA16 = [(0, 0, 0), (0, 0, 42), (0, 42, 0), (0, 42, 42), (42, 0, 0), (42, 0, 42), (42, 21, 0), (42, 42, 42),
         (21, 21, 21), (21, 21, 63), (21, 63, 21), (21, 63, 63), (63, 21, 21), (63, 21, 63), (63, 63, 21), (63, 63, 63)]
RGBI = [0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF]


def lem_level(x, y):
    if y <= 100 + (7 * x) % 60:
        return (y >> 3) + 16
    return ((x ^ y) & 0x3F) + 64


def lem_pal13():
    return [rgb6((7 * i) & 63, (11 * i) & 63, (13 * i) & 63) for i in range(256)]


CURSOR = [0xFF00, 0x8100, 0x9900, 0xBD00, 0xBD00, 0x9900, 0x8100, 0xFF00]


def lem1():
    pal = lem_pal13()
    return (320, 200, lambda x, y: pal[lem_level(x, y)])


def lem2():
    pal = lem_pal13()

    def ref(x, y):
        cx, cy = x - 99, y - 78
        if 0 <= cx < 16 and 0 <= cy < 8:
            return (255, 255, 255) if (CURSOR[cy] >> (15 - cx)) & 1 else (0, 0, 0)
        return pal[lem_level(x, y)]
    return (320, 200, ref)


def lem3():
    pal = [rgb6(*c) for c in EGA16]

    def ref(x, y):
        xb, i = x >> 3, x & 7
        if y < 160:
            return pal[((xb + (y >> 4)) & 15) if i < 4 else ((xb * 3 + y) & 15)]
        if y < 320:
            on = (i % 2 == 0) if y % 2 == 0 else (i % 2 == 1)
            return pal[(y >> 3) & 15 if on else 0]
        if 3 <= i <= 6:
            return pal[(y >> 2) & 15]
        if y >= 400 and i in (0, 7):
            return pal[5]
        return pal[0]
    return (640, 480, ref)


def lem4():
    pal = [rgb6(*c) for c in EGA16]
    return (320, 200, lambda x, y: pal[(x // 3 + y // 5) & 15])


def lem5(vals):
    attr = [vals.get("lemm_cga_attr%d" % i, -1) for i in range(4)]
    dac = [rgb6(i, 63 - i, (5 * i) & 63) for i in range(64)]
    return (320, 200, lambda x, y: dac[attr[(x // 40 + y // 50) & 3] & 63])


def lem6():
    tp = list(range(16))
    tp[1], tp[2] = 14, 4

    def ref(x, y):
        c = RGBI[tp[((x // 20) + (y // 25) * 3) & 15]]
        return ((c >> 16) & 255, (c >> 8) & 255, c & 255)
    return (320, 200, ref)


# ------------------------------------------------------------------ OTD
def otd1():
    pal = [rgb6((3 * i) & 63, (5 * i) & 63, (7 * i) & 63) for i in range(256)]
    return (320, 200, lambda x, y: pal[((x >> 2) + 5 * (y >> 2)) & 255])


VALS = {}

FRAMES = {
    "LEM1": ("LEMM mode 13h level", lem1),
    "LEM2": ("LEMM mode 13h with the INT 33h graphics cursor", lem2),
    "LEM3": ("LEMM mode 12h write modes 2, 0 (set/reset), 3, XOR", lem3),
    "LEM4": ("LEMM EGA mode 0Dh planes through the map mask", lem4),
    "LEM5": ("LEMM CGA mode 04h, palette 1, blue background", lambda: lem5(VALS)),
    "LEM6": ("LEMM Tandy mode 09h with gate-array palette", lem6),
    "WGFX1": ("WOLFGFX Mode Y page 1: columns + latched status bar", lambda: wolf_frame(1, 0)),
    "WGFX2": ("WOLFGFX page 2 after the flip", lambda: wolf_frame(2, 0)),
    "WGFX3": ("WOLFGFX page 2, palette faded 4/8", lambda: wolf_frame(2, 4)),
    "KGFX1": ("KEENGFX scrolled to (21,37), split screen", lambda: keen_frame(21, 37, True)),
    "KGFX2": ("KEENGFX start high byte written: still (21,37)", lambda: keen_frame(21, 37, True)),
    "KGFX3": ("KEENGFX both bytes written, before the retrace: still (21,37)", lambda: keen_frame(21, 37, True)),
    "KGFX4": ("KEENGFX after the retrace: (100,67)", lambda: keen_frame(100, 67, True)),
    "KGFX5": ("KEENGFX (43,10), split screen panned too", lambda: keen_frame(43, 10, False)),
    "OTD1": ("OTD mode 13h picture and palette", otd1),
}

# ------------------------------------------------------------------ sound
# mark text -> (window offset s, window length s, [expected Hz...])
SOUNDS = {
    "keen speaker 523": (0.20, 0.25, [523.33]),
    "keen speaker 784": (0.20, 0.25, [783.96]),
    "keen adlib 440": (0.10, 0.40, [440.0]),
    "wolf mix 1": (0.10, 0.30, [440.0, 868.06]),
    "wolf mix 2": (0.10, 0.30, [659.24, 868.06]),
    "sci mpu 440": (0.15, 0.35, [440.0]),
    "sci mpu 659": (0.15, 0.35, [659.26]),
    "sci adlib 330": (0.10, 0.40, [330.0]),
    "otd sb 600": (0.20, 0.50, [600.0]),
}

# measurement name -> (low, high)
RANGES = {
    "keengfx_retrace_hz_x100": (6938, 7078),
    "keensnd_out2_period_pit": (2257, 2303),
    "wolfsnd_block_interval_pit": (87090, 88850),
    "sci_irq0_60hz_3s": (178, 182),
    "sci_handles_open": (30, 30),
    "otd_sb_irqs_2s": (19, 24),
    "otd_mouse_x": (336, 336),
    "otd_mouse_y": (104, 104),
}


def spectrum_peaks(samples, rate):
    n = 1
    while n * 2 <= len(samples):
        n *= 2
    seg = samples[:n]
    rms = math.sqrt(sum(s * s for s in seg) / n) if n else 0.0
    db = 20 * math.log10(rms / 32768) if rms > 0 else -200.0
    win = [seg[i] * (0.5 - 0.5 * math.cos(2 * math.pi * i / (n - 1))) for i in range(n)]
    spec = [abs(c) for c in sndcheck.fft(win)[: n // 2]]
    return db, spec, n


def peak_near(spec, n, rate, hz, tol=0.02):
    lo = max(1, int(hz * (1 - tol) * n / rate))
    hi = min(len(spec) - 2, int(hz * (1 + tol) * n / rate) + 1)
    k = max(range(lo, hi + 1), key=lambda i: spec[i])
    a, b, c = spec[k - 1], spec[k], spec[k + 1]
    den = a - 2 * b + c
    off = 0.5 * (a - c) / den if den else 0.0
    return (k + off) * rate / n, b


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    logp, wavp, fdir = sys.argv[1:]
    log = open(logp, errors="replace").read().splitlines() if os.path.exists(logp) else []
    failures = 0
    checked = 0

    # 1. verdicts
    for l in log:
        m = re.search(r"dostest: (\S+)\s+(.*)$", l)
        if m and (m.group(2).endswith(" ok") or m.group(2).endswith("FAILED") or m.group(2) == "ok"):
            ok = not m.group(2).endswith("FAILED")
            print("  %-60s %s" % ("%s %s" % (m.group(1), m.group(2)[:48]), "ok" if ok else "FAIL"))
            checked += 1
            failures += not ok
    fin = [l for l in log if "dostest: finished" in l]
    if not fin:
        print("  DOSTEST.EXE did not finish")
        failures += 1
    fails = [l for l in log if re.search(r"debug: check .*: FAIL", l)]
    for l in fails:
        print("  " + l.split("debug: ", 1)[1])
    print("  %d program checks reported, %d failed" % (sum(1 for l in log if "debug: check " in l), len(fails)))

    # 4. measurements
    for l in log:
        m = re.search(r"vm \d+ (\S+): debug: val (\S+) (\d+)", l)
        if m:
            name, v = m.group(2), int(m.group(3))
            VALS[name] = v
            if name in RANGES:
                lo, hi = RANGES[name]
                ok = lo <= v <= hi
                print("  val %-32s %8d  [%d, %d] %s" % (name, v, lo, hi, "ok" if ok else "FAIL"))
                checked += 1
                failures += not ok
            else:
                print("  val %-32s %8d" % (name, v))

    # 2. frames
    for name, (what, make) in sorted(FRAMES.items()):
        path = os.path.join(fdir, name + ".BMP")
        checked += 1
        if not os.path.exists(path):
            print("  frame %-6s %-58s MISSING" % (name, what))
            failures += 1
            continue
        w, h, rows = read_bmp(path)
        ew, eh, ref = make()
        if (w, h) != (ew, eh):
            print("  frame %-6s %-58s size %dx%d, want %dx%d  FAIL" % (name, what, w, h, ew, eh))
            failures += 1
            continue
        bad, first = compare(rows, w, h, ref)
        print("  frame %-6s %-58s %s" % (name, what, "ok" if not bad else "%d pixels differ, %s  FAIL" % (bad, first)))
        failures += bad != 0

    # 3. sound
    if SOUNDS:
        if not os.path.exists(wavp):
            print("  no recording")
            failures += 1
        else:
            rate, mono = sndcheck.read_wav(wavp)
            marks = {}
            for l in log:
                m = re.search(r"debug: mark: (.+?) at frame (\d+)", l) or re.search(r": mark: (.+?) at frame (\d+)", l)
                if m:
                    marks.setdefault(m.group(1), int(m.group(2)))
            for what, (off, length, tones) in SOUNDS.items():
                checked += 1
                if what not in marks:
                    print("  sound %-40s not marked in the log  FAIL" % what)
                    failures += 1
                    continue
                s0 = marks[what] + int(off * rate)
                seg = mono[s0:s0 + int(length * rate)]
                if len(seg) < 1024:
                    print("  sound %-40s beyond the end of the recording  FAIL" % what)
                    failures += 1
                    continue
                db, spec, n = spectrum_peaks(seg, rate)
                top = max(spec[int(60 * n / rate):])
                ok = db > -50
                txt = []
                for hz in tones:
                    f, mag = peak_near(spec, n, rate, hz)
                    rel = 20 * math.log10(mag / top) if mag > 0 else -200
                    good = abs(f - hz) / hz <= 0.01 and rel > -15
                    ok = ok and good
                    txt.append("%.1f Hz (%.1f, %+.1f dB)" % (hz, f, rel))
                print("  sound %-40s level %6.1f dBFS  %s  %s" % (what, db, "  ".join(txt), "ok" if ok else "FAIL"))
                failures += not ok
    print("gamecheck: %d checked, %d failed" % (checked, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

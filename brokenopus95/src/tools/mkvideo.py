#!/usr/bin/env python3
"""Generate the Infinity 95 test media procedurally (nothing downloaded):
AVI files in every codec the video subsystem decodes, with PCM and ADPCM
audio and every index layout the parser handles, an MPEG-1 system stream
with I/P/B pictures and layer II audio, its elementary streams, a VideoCD
.DAT wrapper and a small WAV. Each file gets a reference (the encoder's own
reconstruction, i.e. exactly what a correct decoder must output) that
tools/vidcheck.c compares against.

    mkvideo.py --out build/media --ref build/mediaref
"""
import argparse
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mpegenc  # noqa: E402


def fcc(s):
    return s.encode("latin-1")


# ------------------------------------------------------------------ content
def lemniscate(t, cx, cy, a):
    th = 2 * math.pi * t
    d = 1 + math.sin(th) ** 2
    return cx + a * math.cos(th) / d, cy + a * math.sin(th) * math.cos(th) / d


def scene(i, n, w, h, pan=False):
    """a colourful frame: gradient sky (or a panning plasma), the infinity curve, a ball
    running along it and a progress bar"""
    t = i / max(1, n)
    rows = []
    bx, by = lemniscate(t, w / 2, h * 0.45, w * 0.38)
    br = max(3, h // 9)
    px, py = 1.5 * i, 0.5 * i          # pan speed: 1.5 and 0.5 pixels per frame (half-pel vectors)
    curve = set()
    for k in range(400):
        x, y = lemniscate(k / 400, w / 2, h * 0.45, w * 0.38)
        curve.add((int(x), int(y)))
    bar = int(w * t)
    for y in range(h):
        row = []
        for x in range(w):
            if pan:
                u, v = x + px, y + py
                s = math.sin(u * 0.11) + math.sin(v * 0.13) + math.sin((u + v) * 0.07)
                r = int(128 + 60 * s)
                g = int(110 + 50 * math.sin(u * 0.05 + 1))
                b = int(150 + 70 * math.sin(v * 0.06 + 2))
            else:
                f = y / h
                r = int(20 + 200 * f * f)
                g = int(40 + 120 * f)
                b = int(140 + 100 * (1 - f))
                if ((x // 8) + (y // 8)) % 2 and y > h * 0.85:
                    r, g, b = r // 2, g // 2, b // 2
            if (x, y) in curve or (x - 1, y) in curve:
                r, g, b = 255, 255, 255
            dx, dy = x - bx, y - by
            if dx * dx + dy * dy <= br * br:
                shade = 1 - (dx * dx + dy * dy) / (br * br + 1) * 0.5
                r, g, b = int(250 * shade), int(200 * shade), int(40 * shade)
            if y >= h - 4 and x < bar:
                r, g, b = 250, 90, 60
            row.append((max(0, min(255, r)), max(0, min(255, g)), max(0, min(255, b))))
        rows.append(row)
    return rows


def tone(n, rate, channels=1, f0=300.0, f1=1200.0, amp=0.6):
    """a rising tone sweep, 16-bit"""
    out = []
    ph = 0.0
    for i in range(n):
        f = f0 + (f1 - f0) * i / max(1, n)
        ph += 2 * math.pi * f / rate
        v = int(amp * 32767 * math.sin(ph))
        for c in range(channels):
            out.append(v if c == 0 else int(v * 0.5))
    return out


# ------------------------------------------------------------------ palettes
def cube_palette():
    pal = []
    for r in range(6):
        for g in range(6):
            for b in range(6):
                pal.append((r * 51, g * 51, b * 51))
    for k in range(40):
        v = int(k * 255 / 39)
        pal.append((v, v, v))
    return pal


def to_index(frame):
    return [[(int(round(r / 51)) * 36 + int(round(g / 51)) * 6 + int(round(b / 51))) for r, g, b in row]
            for row in frame]


# ------------------------------------------------------------------ AVI writer
def chunk(tag, data):
    d = fcc(tag) + struct.pack("<I", len(data)) + data
    return d + (b"\x00" if len(data) & 1 else b"")


def lst(kind, data):
    return chunk("LIST", fcc(kind) + data)


def bih(w, h, bpp, comp, palette=None, size=0):
    c = comp if isinstance(comp, int) else struct.unpack("<I", fcc(comp))[0]
    n = len(palette) if palette else 0
    d = struct.pack("<IiiHHIIiiII", 40, w, h, 1, bpp, c, size, 0, 0, n, 0)
    if palette:
        d += b"".join(struct.pack("BBBB", b, g, r, 0) for r, g, b in palette)
    return d


def wfx(tag, ch, rate, bits, align, avg, extra=b""):
    return struct.pack("<HHIIHH", tag, ch, rate, avg, align, bits) + (struct.pack("<H", len(extra)) + extra
                                                                       if tag != 1 else b"")


class AviWriter:
    """streams: dicts with type, handler, fmt, scale, rate, samplesize, chunks[(fourcc2, data, key)]"""

    def __init__(self, w, h, usec):
        self.w, self.h, self.usec = w, h, usec
        self.streams = []

    def add(self, **s):
        s.setdefault("chunks", [])
        self.streams.append(s)
        return len(self.streams) - 1

    def write(self, path, index="rel", rec=False, interleave=None):
        """index: 'rel' idx1 relative to movi, 'abs' idx1 absolute, 'none', 'odml'"""
        n = len(self.streams)
        # interleaving: one entry per step: list of (stream, chunk index)
        steps = interleave or [[(si, k)] for si in range(n) for k in range(len(self.streams[si]["chunks"]))]
        hdrl_len_guess = None

        def strl(si, indx=b""):
            s = self.streams[si]
            length = s.get("length", len(s["chunks"]))
            strh = struct.pack("<4s4sIHHIIIIIIIIhhhh", fcc(s["type"]), fcc(s["handler"]), 0, 0, 0, 0, s["scale"],
                               s["rate"], 0, length, 65536, 0xFFFFFFFF, s.get("samplesize", 0), 0, 0, self.w, self.h)
            body = chunk("strh", strh) + chunk("strf", s["fmt"])
            if indx:
                body += chunk("indx", indx)
            if s.get("name"):
                body += chunk("strn", s["name"].encode() + b"\x00")
            return lst("strl", body)

        total_frames = max(len(s["chunks"]) for s in self.streams if s["type"] == "vids")
        avih = struct.pack("<IIIIIIIIII4I", self.usec, 0, 0, 0x10 if index != "none" else 0, total_frames, 0, n,
                           65536, self.w, self.h, 0, 0, 0, 0)
        odml = index == "odml"
        # super index placeholders: fixed size so offsets can be patched
        SUPER = 4
        indx_len = 24 + 16 * SUPER

        def build_hdrl(indexes):
            body = chunk("avih", avih)
            for si in range(n):
                body += strl(si, indexes[si] if odml else b"")
            if odml:
                body += lst("odml", chunk("dmlh", struct.pack("<I", total_frames) + bytes(244)))
            return lst("hdrl", body)

        placeholder = [bytes(indx_len)] * n
        hdrl = build_hdrl(placeholder)
        head_len = 12 + len(hdrl)
        # movi (first RIFF holds the first half of the steps for odml)
        split = len(steps) // 2 if odml else len(steps)
        entries = []            # (ckid, flags, abs offset of chunk header, size)
        per_stream_ix = [[] for _ in range(n)]

        def movi_body(step_list, movi_data_start):
            out = bytearray()
            for group in step_list:
                grp = bytearray()
                base = movi_data_start + len(out) + (12 if rec else 0)
                for si, k in group:
                    tag2, data, key = self.streams[si]["chunks"][k]
                    ck = "%02d%s" % (si, tag2)
                    off = base + len(grp)
                    entries.append((ck, 0x10 if key else 0, off, len(data)))
                    if tag2 != "pc":
                        per_stream_ix[si].append((off + 8, len(data), key))
                    grp += chunk(ck, data)
                if rec:
                    out += lst("rec ", bytes(grp))
                else:
                    out += grp
            return bytes(out)

        movi1_start = head_len + 12     # after 'LIST' size 'movi'
        body1 = movi_body(steps[:split], movi1_start)
        movi1 = lst("movi", body1)
        riffs = []
        extra = b""
        if odml:
            # standard indexes after the first movi, then an AVIX RIFF with the rest
            ix_chunks = bytearray()
            ix_offsets = [[] for _ in range(n)]
            first_counts = [len(x) for x in per_stream_ix]

            def std_index(si, items):
                if not items:
                    return None
                basep = min(o for o, _, _ in items)
                d = struct.pack("<HBBI4sQI", 2, 0, 1, len(items), fcc("%02d%s" % (si, self.streams[si]["chunks"][0][0])),
                                basep, 0)
                for o, sz, key in items:
                    d += struct.pack("<II", o - basep, sz | (0 if key else 0x80000000))
                return d

            pos = head_len + len(movi1)
            for si in range(n):
                d = std_index(si, per_stream_ix[si])
                if d:
                    ix_offsets[si].append((pos, len(d) + 8, len(per_stream_ix[si])))
                    c = chunk("ix%02d" % si, d)
                    ix_chunks += c
                    pos += len(c)
            riff1_body = fcc("AVI ") + hdrl + movi1 + bytes(ix_chunks)
            riff1 = fcc("RIFF") + struct.pack("<I", len(riff1_body)) + riff1_body
            # AVIX
            before = [len(x) for x in per_stream_ix]
            avix_start = len(riff1)
            movi2_start = avix_start + 12 + 12
            body2 = movi_body(steps[split:], movi2_start)
            movi2 = lst("movi", body2)
            ix2 = bytearray()
            pos = avix_start + 12 + len(movi2)
            for si in range(n):
                items = per_stream_ix[si][before[si]:]
                d = std_index(si, items)
                if d:
                    ix_offsets[si].append((pos, len(d) + 8, len(items)))
                    c = chunk("ix%02d" % si, d)
                    ix2 += c
                    pos += len(c)
            avix_body = fcc("AVIX") + movi2 + bytes(ix2)
            riff2 = fcc("RIFF") + struct.pack("<I", len(avix_body)) + avix_body
            # patch the super indexes
            supers = []
            for si in range(n):
                d = struct.pack("<HBBI4sIII", 4, 0, 0, len(ix_offsets[si]),
                                fcc("%02d%s" % (si, self.streams[si]["chunks"][0][0])), 0, 0, 0)
                for off, size, cnt in ix_offsets[si]:
                    d += struct.pack("<QII", off, size, cnt)
                d += bytes(indx_len - len(d))
                supers.append(d)
            hdrl2 = build_hdrl(supers)
            assert len(hdrl2) == len(hdrl)
            riff1_body = fcc("AVI ") + hdrl2 + movi1 + bytes(ix_chunks)
            riff1 = fcc("RIFF") + struct.pack("<I", len(riff1_body)) + riff1_body
            data = riff1 + riff2
        else:
            idx = b""
            if index in ("rel", "abs"):
                movi_fourcc = head_len + 8
                for ck, flags, off, size in entries:
                    o = off - movi_fourcc if index == "rel" else off
                    idx += struct.pack("<4sIII", fcc(ck), flags, o, size)
                idx = chunk("idx1", idx)
            body = fcc("AVI ") + hdrl + movi1 + idx
            data = fcc("RIFF") + struct.pack("<I", len(body)) + body
        open(path, "wb").write(data)
        return len(data)


# ------------------------------------------------------------------ references
def write_vref(path, w, h, frames):
    with open(path, "wb") as f:
        f.write(struct.pack("<4sIII", b"VREF", w, h, len(frames)))
        for fr in frames:
            f.write(bytes(v for row in fr for px in row for v in px))


def write_aref(path, channels, rate, samples):
    with open(path, "wb") as f:
        f.write(struct.pack("<4sIII", b"AREF", channels, rate, len(samples) // channels))
        f.write(struct.pack("<%dh" % len(samples), *samples))


# ------------------------------------------------------------------ uncompressed
def dib_rows(frame, bpp, pal_index=None):
    h = len(frame)
    w = len(frame[0])
    out = bytearray()
    for y in range(h - 1, -1, -1):
        row = bytearray()
        for x in range(w):
            r, g, b = frame[y][x]
            if bpp == 24:
                row += bytes((b, g, r))
            elif bpp == 16:
                row += struct.pack("<H", ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3))
            elif bpp == 32:
                row += bytes((b, g, r, 0))
        while len(row) % 4:
            row.append(0)
        out += row
    return bytes(out)


def expand555(frame):
    return [[(((r >> 3) << 3) | (r >> 5), ((g >> 3) << 3) | (g >> 5), ((b >> 3) << 3) | (b >> 5)) for r, g, b in row]
            for row in frame]


# ------------------------------------------------------------------ RLE8
def rle8_encode(idx, prev):
    """idx: top-down rows of palette indices; prev: previous frame or None (key frame)"""
    h, w = len(idx), len(idx[0])
    out = bytearray()
    cx, cy = 0, 0                       # decoder position, y from the bottom

    def put_pixels(px):
        i = 0
        while i < len(px):
            run = 1
            while i + run < len(px) and px[i + run] == px[i] and run < 255:
                run += 1
            if run >= 2:
                out.extend((run, px[i]))
                i += run
                continue
            # literal stretch until the next run of 2+
            j = i
            while j < len(px) and j - i < 255 and not (j + 1 < len(px) and px[j + 1] == px[j]):
                j += 1
            lit = px[i:j] if j > i else px[i:i + 1]
            if len(lit) >= 3:
                out.extend((0, len(lit)))
                out.extend(lit)
                if len(lit) & 1:
                    out.append(0)
            else:
                for v in lit:
                    out.extend((1, v))
            i += len(lit)

    for yy in range(h):
        row = idx[h - 1 - yy]
        if prev is None:
            segs = [(0, w)]
        else:
            prow = prev[h - 1 - yy]
            segs = []
            x = 0
            while x < w:
                if row[x] == prow[x]:
                    x += 1
                    continue
                s = x
                gap = 0
                while x < w and gap < 6:
                    if row[x] != prow[x]:
                        gap = 0
                    else:
                        gap += 1
                    x += 1
                segs.append((s, x - gap))
        for s, e in segs:
            # move the decoder to (s, yy)
            if yy != cy:
                if cx > s:
                    out.extend((0, 0))  # end of line: x = 0, y + 1
                    cx, cy = 0, cy + 1
                while yy != cy or cx != s:
                    dx, dy = min(255, s - cx), min(255, yy - cy)
                    out.extend((0, 2, dx, dy))
                    cx += dx
                    cy += dy
            elif cx != s:
                while cx != s:
                    dx = min(255, s - cx)
                    out.extend((0, 2, dx, 0))
                    cx += dx
            put_pixels(list(row[s:e]))
            cx = e
        if prev is None and yy < h - 1:
            out.extend((0, 0))
            cx, cy = 0, cy + 1
    out.extend((0, 1))
    return bytes(out)


# ------------------------------------------------------------------ Microsoft Video 1
def msvc_encode(frame, prev_src, eight, pal=None, idx=None, prev_idx=None):
    """-> (data, reconstruction RGB frame). 16-bit uses RGB555; 8-bit uses palette indices."""
    h, w = len(frame), len(frame[0])
    bw, bh = w // 4, h // 4
    out = bytearray()
    recon = [list(r) for r in frame]
    skip = 0

    def flush_skip():
        nonlocal skip
        while skip:
            n = min(skip, 1023)
            out.extend((n & 0xFF, 0x84 + (n >> 8)))
            skip -= n

    def c555(r, g, b):
        return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)

    def e555(c):
        r, g, b = (c >> 10) & 31, (c >> 5) & 31, c & 31
        return ((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2))

    for by in range(bh):
        for bx in range(bw):
            # pixels in bit order: py from the bottom row of the block
            coords = [(bx * 4 + px, h - 1 - (by * 4 + py)) for py in range(4) for px in range(4)]
            if eight:
                vals = [idx[y][x] for x, y in coords]
                same_prev = prev_idx is not None and all(prev_idx[y][x] == idx[y][x] for x, y in coords)
            else:
                vals = [c555(*frame[y][x]) for x, y in coords]
                same_prev = prev_src is not None and all(c555(*prev_src[y][x]) == c555(*frame[y][x])
                                                         for x, y in coords)
            if same_prev:
                skip += 1
                for x, y in coords:
                    recon[y][x] = None      # keep the previous reconstruction
                continue
            flush_skip()
            uniq = sorted(set(vals))
            if eight:
                if len(uniq) == 1:
                    out.extend((uniq[0], 0x80))
                    rec = [uniq[0]] * 16
                else:
                    lum = [sum(pal[v]) for v in vals]
                    m = sum(lum) / 16
                    hi = [v for v, l in zip(vals, lum) if l >= m] or vals
                    lo = [v for v, l in zip(vals, lum) if l < m] or vals
                    ca = max(set(hi), key=hi.count)
                    cb = max(set(lo), key=lo.count)
                    flags = 0
                    for k in range(16):
                        v = vals[k]
                        da = sum((p - q) ** 2 for p, q in zip(pal[v], pal[ca]))
                        db = sum((p - q) ** 2 for p, q in zip(pal[v], pal[cb]))
                        if da <= db:
                            flags |= 1 << k
                    if flags & 0x8000:
                        flags ^= 0xFFFF
                        ca, cb = cb, ca
                    out.extend((flags & 0xFF, flags >> 8, ca, cb))
                    rec = [ca if (flags >> k) & 1 else cb for k in range(16)]
                for (x, y), v in zip(coords, rec):
                    recon[y][x] = pal[v]
                continue
            if len(uniq) == 1 and not (0x04 <= (uniq[0] >> 8) <= 0x07):
                word = 0x8000 | uniq[0]
                out.extend((word & 0xFF, word >> 8))
                rec = [uniq[0]] * 16
            else:
                rgb = [e555(v) for v in vals]
                use8 = (bx + by) % 5 == 0 and len(uniq) > 2
                if use8:
                    cols = []
                    flags = 0
                    for q in range(4):
                        ks = [k for k in range(16) if ((k // 4) >= 2) * 2 + ((k % 4) >= 2) == q]
                        qv = [vals[k] for k in ks]
                        lum = [sum(e555(v)) for v in qv]
                        m = sum(lum) / 4
                        hi = [v for v, l in zip(qv, lum) if l >= m] or qv
                        lo = [v for v, l in zip(qv, lum) if l < m] or qv
                        ca, cb = hi[0], lo[0]
                        qflags = 0
                        for k in ks:
                            da = sum((p - r) ** 2 for p, r in zip(e555(vals[k]), e555(ca)))
                            db = sum((p - r) ** 2 for p, r in zip(e555(vals[k]), e555(cb)))
                            if da <= db:
                                qflags |= 1 << k
                        if q == 3 and qflags & 0x8000:
                            for k in ks:
                                qflags ^= 1 << k
                            ca, cb = cb, ca
                        flags |= qflags
                        cols += [ca, cb]
                    out.extend((flags & 0xFF, flags >> 8))
                    for i, cv in enumerate(cols):
                        out += struct.pack("<H", cv | (0x8000 if i == 0 else 0))
                    rec = []
                    for k in range(16):
                        q = ((k // 4) >= 2) * 2 + ((k % 4) >= 2)
                        rec.append(cols[2 * q] if (flags >> k) & 1 else cols[2 * q + 1])
                else:
                    lum = [sum(c) for c in rgb]
                    m = sum(lum) / 16
                    hi = [c for c, l in zip(rgb, lum) if l >= m] or rgb
                    lo = [c for c, l in zip(rgb, lum) if l < m] or rgb
                    ca = c555(*[sum(c[i] for c in hi) // len(hi) for i in range(3)])
                    cb = c555(*[sum(c[i] for c in lo) // len(lo) for i in range(3)])
                    flags = 0
                    for k in range(16):
                        da = sum((p - q) ** 2 for p, q in zip(rgb[k], e555(ca)))
                        db = sum((p - q) ** 2 for p, q in zip(rgb[k], e555(cb)))
                        if da <= db:
                            flags |= 1 << k
                    if flags & 0x8000:
                        flags ^= 0xFFFF
                        ca, cb = cb, ca
                    out.extend((flags & 0xFF, flags >> 8))
                    out += struct.pack("<HH", ca, cb)
                    rec = [ca if (flags >> k) & 1 else cb for k in range(16)]
            for (x, y), v in zip(coords, rec):
                recon[y][x] = e555(v)
    flush_skip()
    out.extend((0, 0))
    return bytes(out), recon


def merge_recon(new, prev):
    return [[p if n is None else n for n, p in zip(nr, pr)] for nr, pr in zip(new, prev)]


# ------------------------------------------------------------------ Cinepak
def cv_rgb(e, colour):
    """decoder model: codebook entry -> four RGB pixels"""
    if not colour:
        return [(y, y, y) for y in e[:4]]
    u, v = e[4], e[5]
    ug = int(u / 2)
    out = []
    for y in e[:4]:
        out.append((max(0, min(255, y + 2 * v)), max(0, min(255, y - ug - v)), max(0, min(255, y + 2 * u))))
    return out


def cv_vec(pix, colour):
    """four RGB pixels -> Y0..Y3 (U V)"""
    ys = []
    su = sv = 0
    for r, g, b in pix:
        y = (2 * r + 4 * g + b) // 7
        ys.append(max(0, min(255, y)))
        su += b - y
        sv += r - y
    if not colour:
        return tuple(ys)
    u = max(-128, min(127, int(round(su / 4 / 2))))
    v = max(-128, min(127, int(round(sv / 4 / 2))))
    return tuple(ys) + (u, v)


def codebook(vectors, limit=256, colour=True):
    """bucket quantiser: mean of each occupied bucket, the most populated `limit` kept"""
    buckets = {}
    for v in vectors:
        key = tuple((c + 128) >> 4 for c in v) if colour else tuple(c >> 3 for c in v)
        b = buckets.setdefault(key, [0, [0] * len(v)])
        b[0] += 1
        for i, c in enumerate(v):
            b[1][i] += c
    items = sorted(buckets.items(), key=lambda kv: -kv[1][0])
    book = [tuple(int(round(s / b[0])) for s in b[1]) for _, b in items[:limit]]
    keymap = {k: i for i, (k, _) in enumerate(items[:limit])}

    def lookup(v):
        key = tuple((c + 128) >> 4 for c in v) if colour else tuple(c >> 3 for c in v)
        if key in keymap:
            return keymap[key]
        return min(range(len(book)), key=lambda i: sum((a - b) ** 2 for a, b in zip(book[i], v)))
    return book, lookup


def cvid_encode(frame, prev_frame, state, colour=True, strips=2, key=True, v1_only=False):
    """-> (data, recon). state: per strip codebooks from the previous frame (list of [v1, v4])"""
    h, w = len(frame), len(frame[0])
    sh = (h // strips + 3) // 4 * 4
    esz = 6 if colour else 4
    recon = [list(r) for r in (prev_frame or frame)]
    body = bytearray()
    y0 = 0
    for s in range(strips):
        y1 = min(h, y0 + sh) if s < strips - 1 else h
        blocks = [(bx, by) for by in range(y0, y1, 4) for bx in range(0, w, 4)]

        def px(x, y):
            return frame[min(y, h - 1)][min(x, w - 1)]

        def quad(bx, by, qx, qy):
            return [px(bx + qx, by + qy), px(bx + qx + 1, by + qy), px(bx + qx, by + qy + 1),
                    px(bx + qx + 1, by + qy + 1)]

        changed = []
        for bx, by in blocks:
            if key or prev_frame is None:
                changed.append(True)
                continue
            diff = 0
            for j in range(4):
                for i in range(4):
                    if by + j < h and bx + i < w:
                        a, b = frame[by + j][bx + i], prev_frame[by + j][bx + i]
                        diff += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
            changed.append(diff > 48)
        # V1 vectors: the four quadrant averages; decide V4 where they lose too much
        v1vecs, use4, v4vecs = [], [], []
        for (bx, by), ch in zip(blocks, changed):
            if not ch:
                v1vecs.append(None)
                use4.append(False)
                continue
            qs = [quad(bx, by, qx, qy) for qy in (0, 2) for qx in (0, 2)]
            avg = [tuple(sum(p[c] for p in q) // 4 for c in range(3)) for q in qs]
            v = cv_vec(avg, colour)
            err = 0
            for q, a in zip(qs, avg):
                for p in q:
                    err += sum((p[c] - a[c]) ** 2 for c in range(3))
            v1vecs.append(v)
            u4 = not v1_only and err > 1500
            use4.append(u4)
            if u4:
                v4vecs.extend(cv_vec(q, colour) for q in qs)
        old = state[s] if state[s] else [[], []]
        v1book, v1look = codebook([v for v in v1vecs if v is not None] or [tuple([0] * esz)], 256, colour)
        v4book, v4look = codebook(v4vecs or [tuple([0] * esz)], 256, colour)
        strip = bytearray()

        def full_chunk(cid, book):
            d = b"".join(bytes(c & 0xFF for c in e) for e in book)
            return struct.pack(">HH", cid, len(d) + 4) + d

        def partial_chunk(cid, book, oldbook):
            d = bytearray()
            for base in range(0, 256, 32):
                mask = 0
                ents = bytearray()
                for i in range(base, min(base + 32, len(book))):
                    if i >= len(oldbook) or oldbook[i] != book[i]:
                        mask |= 1 << (31 - (i - base))
                        ents += bytes(c & 0xFF for c in book[i])
                if base >= len(book):
                    break
                d += struct.pack(">I", mask) + ents
            return struct.pack(">HH", cid, len(d) + 4) + bytes(d)

        grey = 0 if colour else 0x0400
        if key:
            if not v1_only:
                strip += full_chunk(0x2000 | grey, v4book)
            strip += full_chunk(0x2200 | grey, v1book)
            nb1, nb4 = v1book, v4book
        else:
            # inter frames replace the books with partial updates of the entries that changed
            strip += partial_chunk(0x2100 | grey, v4book, old[1])
            strip += partial_chunk(0x2300 | grey, v1book, old[0])
            nb1 = v1book + old[0][len(v1book):]
            nb4 = v4book + old[1][len(v4book):]
        state[s] = [nb1, nb4]
        # vectors: the decoder reads a 32-bit flag word whenever it needs a flag and the
        # previous word is used up, so words sit in the stream right before the data they gate
        events = []
        for idx_b, ((bx, by), ch) in enumerate(zip(blocks, changed)):
            if not key:
                events.append(("b", 1 if ch else 0))
                if not ch:
                    continue
            if not v1_only and use4[idx_b]:
                qs = [quad(bx, by, qx, qy) for qy in (0, 2) for qx in (0, 2)]
                kind, ids = "4", [v4look(cv_vec(q, colour)) for q in qs]
            else:
                kind, ids = "1", [v1look(v1vecs[idx_b])]
            if not v1_only:
                events.append(("b", 1 if kind == "4" else 0))
            events.append(("d", bytes(ids)))
            if kind == "1":
                pixels = cv_rgb(nb1[ids[0]], colour)
                for j in range(4):
                    for i in range(4):
                        if by + j < h and bx + i < w:
                            recon[by + j][bx + i] = pixels[(j >> 1) * 2 + (i >> 1)]
            else:
                for q, (qx, qy) in enumerate([(0, 0), (2, 0), (0, 2), (2, 2)]):
                    pixels = cv_rgb(nb4[ids[q]], colour)
                    for j in range(2):
                        for i in range(2):
                            if by + qy + j < h and bx + qx + i < w:
                                recon[by + qy + j][bx + qx + i] = pixels[j * 2 + i]
        vec = bytearray()
        nbits = wpos = 0
        for t, v in events:
            if t == "b":
                if nbits % 32 == 0:
                    wpos = len(vec)
                    vec += bytes(4)
                if v:
                    vec[wpos + (nbits % 32) // 8] |= 0x80 >> (nbits % 8)
                nbits += 1
            else:
                vec += v
        cid = 0x3200 if v1_only else 0x3000 if key else 0x3100
        strip += struct.pack(">HH", cid, len(vec) + 4) + bytes(vec)
        sid = 0x1000 if key else 0x1100
        body += struct.pack(">HHHHHH", sid, len(strip) + 12, 0, 0, y1 - y0, w) + strip
        y0 = y1
    hdr = struct.pack(">B", 1) + (len(body) + 10).to_bytes(3, "big") + struct.pack(">HHH", w, h, strips)
    return hdr + bytes(body), recon


# ------------------------------------------------------------------ ADPCM
IMA_STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88,
             97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
             724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660,
             4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
             18500, 20350, 22385, 24623, 27086, 29794, 32767]
IMA_INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def clamp16(v):
    return max(-32768, min(32767, v))


def ima_encode(samples, block_align=256):
    """mono -> (blocks, decoded samples)"""
    spb = (block_align - 4) * 2 + 1
    blocks, dec = [], []
    idx = 0
    for b0 in range(0, len(samples), spb):
        blk = samples[b0:b0 + spb]
        blk += [blk[-1] if blk else 0] * (spb - len(blk))
        pred = blk[0]
        out = bytearray(struct.pack("<hBB", pred, idx, 0))
        dec.append(pred)
        nibs = []
        for s in blk[1:]:
            step = IMA_STEPS[idx]
            diff = s - pred
            nib = 8 if diff < 0 else 0
            diff = abs(diff)
            if diff >= step:
                nib |= 4
                diff -= step
            if diff >= step >> 1:
                nib |= 2
                diff -= step >> 1
            if diff >= step >> 2:
                nib |= 1
            d = step >> 3
            if nib & 1: d += step >> 2
            if nib & 2: d += step >> 1
            if nib & 4: d += step
            pred = clamp16(pred - d if nib & 8 else pred + d)
            idx = max(0, min(88, idx + IMA_INDEX[nib & 7]))
            nibs.append(nib)
            dec.append(pred)
        for i in range(0, len(nibs), 2):
            out.append(nibs[i] | (nibs[i + 1] << 4))
        blocks.append(bytes(out))
    return blocks, dec, spb


MS_ADAPT = [230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230]
MS_COEF = [(256, 0), (512, -256), (0, 0), (192, 64), (240, 0), (460, -208), (392, -232)]


def msadpcm_encode(samples, block_align=256):
    spb = (block_align - 7) * 2 + 2
    blocks, dec = [], []
    for b0 in range(0, len(samples), spb):
        blk = samples[b0:b0 + spb]
        blk += [blk[-1] if blk else 0] * (spb - len(blk))
        best = None
        for ci, (c1, c2) in enumerate(MS_COEF):
            s2, s1 = blk[0], blk[1]
            delta = max(16, abs(blk[2] - blk[1]) // 2)
            d0 = delta
            nibs, out, err = [], [s2, s1], 0
            for s in blk[2:]:
                pred = (s1 * c1 + s2 * c2) >> 8
                n = int(round((s - pred) / delta))
                n = max(-8, min(7, n))
                v = clamp16(pred + n * delta)
                err += (v - s) ** 2
                s2, s1 = s1, v
                delta = max(16, (MS_ADAPT[n & 15] * delta) >> 8)
                nibs.append(n & 15)
                out.append(v)
            if best is None or err < best[0]:
                best = (err, ci, d0, nibs, out)
        _, ci, d0, nibs, out = best
        data = bytearray(struct.pack("<BhhH", ci, d0, blk[1], blk[0] & 0xFFFF))
        data = bytearray(struct.pack("<Bhhh", ci, d0, blk[1], blk[0]))
        for i in range(0, len(nibs), 2):
            data.append((nibs[i] << 4) | (nibs[i + 1] if i + 1 < len(nibs) else 0))
        blocks.append(bytes(data))
        dec.extend(out)
    return blocks, dec, spb


def msadpcm_wfx(rate, block_align, spb):
    extra = struct.pack("<HH", spb, len(MS_COEF)) + b"".join(struct.pack("<hh", a, b) for a, b in MS_COEF)
    avg = rate * block_align // spb
    return wfx(2, 1, rate, 4, block_align, avg, extra)


# ------------------------------------------------------------------ files
def audio_chunks(data_or_blocks, frames, per_frame):
    """spread audio over frames: returns list per frame of bytes"""
    out = []
    if isinstance(data_or_blocks, list):
        k = 0
        acc = 0.0
        for f in range(frames):
            acc += per_frame
            n = int(acc) - k
            out.append(b"".join(data_or_blocks[k:k + n]))
            k += n
        if k < len(data_or_blocks):
            out[-1] += b"".join(data_or_blocks[k:])
    else:
        k = 0
        for f in range(frames):
            end = len(data_or_blocks) if f == frames - 1 else int(round((f + 1) * per_frame))
            out.append(data_or_blocks[k:end])
            k = end
    return out


def make_raw24(out, ref):
    w, h, n = 64, 48, 8
    frames = [scene(i, n, w, h) for i in range(n)]
    rate = 11025
    pcm = tone(rate * n // 10, rate, 2)
    pcm_bytes = struct.pack("<%dh" % len(pcm), *pcm)
    a = AviWriter(w, h, 100000)
    v = a.add(type="vids", handler="DIB ", fmt=bih(w, h, 24, 0), scale=1, rate=10,
              chunks=[("db", dib_rows(f, 24), True) for f in frames])
    per = (len(pcm_bytes) // 4) / n
    achunks = []
    k = 0
    for f in range(n):
        e = len(pcm_bytes) // 4 if f == n - 1 else int(round((f + 1) * per))
        achunks.append(("wb", pcm_bytes[k * 4:e * 4], True))
        k = e
    s = a.add(type="auds", handler="\0\0\0\0", fmt=wfx(1, 2, rate, 16, 4, rate * 4), scale=1, rate=rate,
              samplesize=4, length=len(pcm) // 2, chunks=achunks)
    inter = [[(0, f), (1, f)] for f in range(n)]
    size = a.write(os.path.join(out, "RAW24.AVI"), index="none", rec=True, interleave=inter)
    write_vref(os.path.join(ref, "RAW24.VREF"), w, h, frames)
    write_aref(os.path.join(ref, "RAW24.AREF"), 2, rate, pcm)
    return size


def make_rle8(out, ref):
    w, h, n = 160, 120, 16
    pal = cube_palette()
    frames = [scene(i, n, w, h) for i in range(n)]
    idx = [to_index(f) for f in frames]
    chunks, recon = [], []
    cur_pal = list(pal)
    for i in range(n):
        if i == 8:
            # palette change: the greys become a warm ramp
            for k in range(216, 256):
                v = int((k - 216) * 255 / 39)
                cur_pal[k] = (v, v // 2, 255 - v)
            pc = struct.pack("<BBH", 216, 40, 0) + b"".join(struct.pack("BBBB", r, g, b, 0) for r, g, b in cur_pal[216:])
            chunks.append(("pc", pc, False))
        data = rle8_encode(idx[i], None if i % 8 == 0 else idx[i - 1])
        chunks.append(("dc", data, i % 8 == 0))
        recon.append([[cur_pal[c] for c in row] for row in idx[i]])
    a = AviWriter(w, h, 1000000 // 12)
    a.add(type="vids", handler="mrle", fmt=bih(w, h, 8, 1, pal), scale=1, rate=12, chunks=chunks,
          length=n)
    rate = 11025
    pcm = tone(rate * n // 12, rate, 1)
    blocks, dec, spb = msadpcm_encode(pcm, 256)
    ach = [("wb", b, True) for b in blocks]
    a.add(type="auds", handler="\0\0\0\0", fmt=msadpcm_wfx(rate, 256, spb), scale=spb, rate=rate, samplesize=256,
          length=len(blocks), chunks=ach)
    vi = [(0, k) for k in range(len(chunks))]
    inter = []
    ai = 0
    for k in range(len(chunks)):
        inter.append([(0, k)])
        if ai < len(ach) and (k % 2 == 1 or k == len(chunks) - 1):
            inter.append([(1, ai)])
            ai += 1
    while ai < len(ach):
        inter.append([(1, ai)])
        ai += 1
    size = a.write(os.path.join(out, "RLE8.AVI"), index="abs", interleave=inter)
    write_vref(os.path.join(ref, "RLE8.VREF"), w, h, recon)
    write_aref(os.path.join(ref, "RLE8.AREF"), 1, rate, dec)
    return size


def make_cram16(out, ref):
    w, h, n = 160, 120, 16
    frames = [scene(i, n, w, h) for i in range(n)]
    chunks, recon = [], []
    prev = None
    prec = None
    for i in range(n):
        key = i % 8 == 0
        data, r = msvc_encode(frames[i], None if key else prev, False)
        if prec is not None:
            r = merge_recon(r, prec)
        chunks.append(("dc", data, key))
        recon.append(r)
        prev, prec = frames[i], r
    a = AviWriter(w, h, 1000000 // 12)
    a.add(type="vids", handler="CRAM", fmt=bih(w, h, 16, "CRAM"), scale=1, rate=12, chunks=chunks)
    rate = 11025
    pcm = tone(rate * n // 12, rate, 1)
    pcm8 = bytes((max(-128, min(127, s >> 8)) + 128) for s in pcm)
    per = len(pcm8) / n
    ach = audio_chunks(pcm8, n, per)
    a.add(type="auds", handler="\0\0\0\0", fmt=wfx(1, 1, rate, 8, 1, rate), scale=1, rate=rate, samplesize=1,
          length=len(pcm8), chunks=[("wb", c, True) for c in ach])
    inter = [[(0, f), (1, f)] for f in range(n)]
    size = a.write(os.path.join(out, "CRAM16.AVI"), index="rel", interleave=inter)
    write_vref(os.path.join(ref, "CRAM16.VREF"), w, h, recon)
    write_aref(os.path.join(ref, "CRAM16.AREF"), 1, rate, [(b - 128) << 8 for b in pcm8])
    return size


def make_cram8(out, ref):
    w, h, n = 160, 120, 12
    pal = cube_palette()
    frames = [scene(i, n, w, h) for i in range(n)]
    idx = [to_index(f) for f in frames]
    chunks, recon = [], []
    prec = None
    for i in range(n):
        key = i % 6 == 0
        data, r = msvc_encode(frames[i], None, True, pal, idx[i], None if key else idx[i - 1])
        if prec is not None:
            r = merge_recon(r, prec)
        chunks.append(("dc", data, key))
        recon.append(r)
        prec = r
    a = AviWriter(w, h, 100000)
    a.add(type="vids", handler="MSVC", fmt=bih(w, h, 8, "MSVC", pal), scale=1, rate=10, chunks=chunks)
    size = a.write(os.path.join(out, "CRAM8.AVI"), index="odml")
    write_vref(os.path.join(ref, "CRAM8.VREF"), w, h, recon)
    return size


def make_cinepak(out, ref, name="CINEPAK.AVI", n=45, colour=True):
    w, h = 160, 120
    frames = [scene(i, n, w, h) for i in range(n)]
    state = [None, None, None]
    chunks, recon = [], []
    prev = None
    prec = None
    for i in range(n):
        key = i % 15 == 0
        data, r = cvid_encode(frames[i], prec if not key else None, state, colour, strips=3 if colour else 2,
                              key=key, v1_only=(not colour and key))
        chunks.append(("dc", data, key))
        recon.append(r)
        prec = r
    a = AviWriter(w, h, 1000000 // 15)
    if colour:
        a.add(type="vids", handler="cvid", fmt=bih(w, h, 24, "cvid"), scale=1, rate=15, chunks=chunks)
    else:
        grey = [(v, v, v) for v in range(256)]
        a.add(type="vids", handler="cvid", fmt=bih(w, h, 8, "cvid", grey), scale=1, rate=15, chunks=chunks)
        recon = [[[(p[0], p[0], p[0]) for p in row] for row in fr] for fr in recon]
    inter = None
    if colour:
        rate = 22050
        pcm = tone(rate * n // 15, rate, 1, 220, 880)
        blocks, dec, spb = ima_encode(pcm, 512)
        a.add(type="auds", handler="\0\0\0\0", fmt=wfx(0x11, 1, rate, 4, 512, rate * 512 // spb, struct.pack("<H", spb)),
              scale=spb, rate=rate, samplesize=512, length=len(blocks), chunks=[("wb", b, True) for b in blocks])
        write_aref(os.path.join(ref, name.split(".")[0] + ".AREF"), 1, rate, dec)
        inter = []
        per = len(blocks) / n
        ai = 0
        for f in range(n):
            inter.append([(0, f)])
            want = len(blocks) if f == n - 1 else int(round((f + 1) * per))
            while ai < want:
                inter.append([(1, ai)])
                ai += 1
    size = a.write(os.path.join(out, name), index="rel", interleave=inter)
    write_vref(os.path.join(ref, name.split(".")[0] + ".VREF"), w, h, recon)
    return size


def make_yuv(out, ref):
    total = 0
    for name, fourcc in (("YUY2.AVI", "YUY2"), ("I420.AVI", "I420")):
        w, h, n = 64, 48, 6
        frames = [scene(i, n, w, h) for i in range(n)]
        chunks, recon = [], []
        for f in frames:
            Y, U, V = mpegenc.rgb_to_yuv(f, w, h, w, h)
            if fourcc == "YUY2":
                d = bytearray()
                for y in range(h):
                    for x in range(0, w, 2):
                        u = (U.p[(y // 2) * (w // 2) + x // 2])
                        v = (V.p[(y // 2) * (w // 2) + x // 2])
                        d += bytes((Y.p[y * w + x], u, Y.p[y * w + x + 1], v))
            else:
                d = bytes(Y.p) + bytes(U.p) + bytes(V.p)
            chunks.append(("dc", bytes(d), True))
            recon.append(yuv_to_rgb(Y, U, V, w, h))
        a = AviWriter(w, h, 200000)
        a.add(type="vids", handler=fourcc, fmt=bih(w, h, 16 if fourcc == "YUY2" else 12, fourcc), scale=1, rate=5,
              chunks=chunks)
        total += a.write(os.path.join(out, name), index="rel")
        write_vref(os.path.join(ref, name.split(".")[0] + ".VREF"), w, h, recon)
    return total


def yuv_px(y, u, v):
    l = (y - 16) * 76309 + 32768
    r = (l + (v - 128) * 104597) >> 16
    g = (l - (v - 128) * 53279 - (u - 128) * 25675) >> 16
    b = (l + (u - 128) * 132201) >> 16
    return (max(0, min(255, r)), max(0, min(255, g)), max(0, min(255, b)))


def yuv_to_rgb(Y, U, V, w, h):
    return [[yuv_px(Y.p[y * Y.w + x], U.p[(y // 2) * U.w + x // 2], V.p[(y // 2) * V.w + x // 2]) for x in range(w)]
            for y in range(h)]


def make_mpeg(out, ref):
    w, h, n = 176, 128, 36
    frames = [scene(i, n, w, h, pan=True) for i in range(n)]
    enc = mpegenc.VideoEncoder(w, h, rate_code=2)

    def hints(d):
        # the background pans +1.5, +0.5 pixels per frame: content moves left/up, so the
        # prediction points right/down by 3d, d half-pels
        return [[3 * d, d], [3 * d + 1, d], [3 * d - 1, d], [3 * d, d + 1]]
    es, recon, coded = enc.encode(frames, gop_len=12, hints_per_frame=hints)
    se = 0
    for fr, (Y, U, V) in zip(frames, recon):
        src = mpegenc.rgb_to_yuv(fr, w, h, w, h)[0]
        se += sum((src.p[y * w + x] - Y.p[y * Y.w + x]) ** 2 for y in range(h) for x in range(w))
    print("mkvideo: mpeg macroblocks %s, luma PSNR vs source %.1f dB" %
          (" ".join("%s=%d" % kv for kv in sorted(enc.stats.items())), 10 * math.log10(255 * 255 * w * h * n / se)))
    open(os.path.join(out, "DEMO.M1V"), "wb").write(es)
    with open(os.path.join(ref, "DEMO.YREF"), "wb") as f:
        f.write(struct.pack("<4sIII", b"YREF", w, h, n))
        for Y, U, V in recon:
            for P, pw, ph in ((Y, w, h), (U, w // 2, h // 2), (V, w // 2, h // 2)):
                f.write(bytes(P.p[y * P.w + x] for y in range(ph) for x in range(pw)))
    rate = 32000
    pcm = tone(rate * n // 24, rate, 1, 330, 990, 0.5)
    af = mpegenc.mp2_encode(pcm, rate, 64)
    open(os.path.join(out, "DEMO.MP2"), "wb").write(b"".join(af))
    write_aref(os.path.join(ref, "DEMO.AREF"), 1, rate, pcm)
    ps = mpegenc.mux(es, coded, 24, af, 1152 * 90000 // rate)
    open(os.path.join(out, "DEMO.MPG"), "wb").write(ps)
    # VideoCD: RIFF CDXA of raw mode 2 form 2 sectors (24 header bytes, 2324 data, 4 EDC)
    sectors = bytearray()
    lba = 150 + 225
    for off in range(0, len(ps), 2324):
        data = ps[off:off + 2324]
        data += bytes(2324 - len(data))
        m, s, fr = lba // 4500, (lba // 75) % 60, lba % 75
        bcd = lambda v: ((v // 10) << 4) | (v % 10)
        hdr = bytes([0] + [0xFF] * 10 + [0]) + bytes([bcd(m), bcd(s), bcd(fr), 2]) + bytes([1, 1, 0x62, 0x0F]) * 2
        sectors += hdr + data + bytes(4)
        lba += 1
    fmt = struct.pack("<IIHH6s", 0, 0, 0x1511, 0x5841, b"\x01" + bytes(5))
    body = b"CDXA" + chunk("fmt ", fmt[:16]) + b"data" + struct.pack("<I", len(sectors)) + bytes(sectors)
    open(os.path.join(out, "DEMO.DAT"), "wb").write(b"RIFF" + struct.pack("<I", len(body)) + body)
    return len(es) + len(ps)


def make_wav(out, ref):
    rate = 11025
    pcm = tone(rate // 2, rate, 1, 440, 880)
    data = struct.pack("<%dh" % len(pcm), *pcm)
    body = b"WAVE" + chunk("fmt ", wfx(1, 1, rate, 16, 2, rate * 2)) + chunk("data", data)
    open(os.path.join(out, "CHIME.WAV"), "wb").write(b"RIFF" + struct.pack("<I", len(body)) + body)
    return len(body) + 8


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--ref", required=True)
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    os.makedirs(a.ref, exist_ok=True)
    jobs = [("raw24", make_raw24), ("rle8", make_rle8), ("cram16", make_cram16), ("cram8", make_cram8),
            ("cinepak", make_cinepak), ("cvidgrey", lambda o, r: make_cinepak(o, r, "CVIDGREY.AVI", 10, False)),
            ("yuv", make_yuv), ("mpeg", make_mpeg), ("wav", make_wav)]
    total = 0
    for name, fn in jobs:
        if a.only and name not in a.only.split(","):
            continue
        size = fn(a.out, a.ref)
        total += size
        print("mkvideo: %-8s %7d bytes" % (name, size))
    print("mkvideo: %d bytes in total" % total)
    write_sums(a.out, a.ref)


def fnv_rgb(pixels):
    """FNV-1a over R, G, B of every pixel, top-down: the in-OS test (VIDTEST)
    computes the same over the 32 bpp frames the decoders hand back."""
    h = 0x811C9DC5
    for v in pixels:
        h = ((h ^ v) * 0x01000193) & 0xFFFFFFFF
    return h


def clamp255(v):
    return 0 if v < 0 else 255 if v > 255 else v


def yuv420_rgb(Y, U, V, w, h):
    """The integer conversion MCIMPEG uses (vc_yuv420_to_rgb32), as R, G, B bytes."""
    out = bytearray(w * h * 3)
    o = 0
    for j in range(h):
        for i in range(w):
            uu, vv = U[(j >> 1) * (w // 2) + (i >> 1)], V[(j >> 1) * (w // 2) + (i >> 1)]
            l = (Y[j * w + i] - 16) * 76309 + 32768
            out[o] = clamp255((l + (vv - 128) * 104597) >> 16)
            out[o + 1] = clamp255((l - (vv - 128) * 53279 - (uu - 128) * 25675) >> 16)
            out[o + 2] = clamp255((l + (uu - 128) * 132201) >> 16)
            o += 3
    return out


def write_sums(out, ref):
    """VIDSUM.TXT: '<file> <w> <h> <frames> <fnv of frame 0> <fnv of frame 1> ...'"""
    lines = []
    for f in sorted(os.listdir(ref)):
        data = open(os.path.join(ref, f), "rb").read()
        tag, w, h, n = struct.unpack("<4sIII", data[:16])
        sums = []
        if tag == b"VREF":
            size = w * h * 3
            sums = [fnv_rgb(data[16 + k * size:16 + (k + 1) * size]) for k in range(n)]
            names = [f[:-5] + ".AVI"]
        elif tag == b"YREF":
            size = w * h * 3 // 2
            for k in range(n):
                p = data[16 + k * size:16 + (k + 1) * size]
                sums.append(fnv_rgb(yuv420_rgb(p[:w * h], p[w * h:w * h * 5 // 4], p[w * h * 5 // 4:], w, h)))
            names = [f[:-5] + ".MPG", f[:-5] + ".M1V", f[:-5] + ".DAT"]
        else:
            continue
        for name in names:
            if os.path.exists(os.path.join(out, name)):
                lines.append("%s %d %d %d %s" % (name, w, h, n, " ".join("%08x" % s for s in sums)))
    with open(os.path.join(out, "VIDSUM.TXT"), "w", newline="\r\n") as fp:
        fp.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()

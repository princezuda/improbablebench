#!/usr/bin/env python3
"""Unit tests for the INFIMG codecs, run on the build host.

Builds test/native.c together with the codec sources using the host gcc,
generates test images with Pillow (and hand-written encoders for the PNG
and BMP variants Pillow cannot write: interlaced PNG, every bit depth,
RLE and bit-field BMPs, OS/2 headers), decodes them with our code and
compares the pixels with Pillow's decode. Lossless formats must match
exactly; JPEG and lossy WebP within a small tolerance.

    python3 run_tests.py [--keep DIR] [--m32]
"""
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import zlib

from PIL import Image

EXPECTED = {}
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
CODEC = ["ii_zlib.c", "ii_png.c", "ii_bmp.c", "ii_gif.c", "ii_jpeg.c", "ii_vp8l.c", "ii_vp8.c", "ii_any.c"]


def build(out):
    exe = os.path.join(out, "native")
    cmd = ["gcc", "-O2", "-g", "-Wall", "-Wno-unused-function", "-fsanitize=address,undefined", "-o", exe,
           os.path.join(HERE, "native.c")] + [os.path.join(SRC, c) for c in CODEC]
    subprocess.check_call(cmd)
    return exe


# ------------------------------------------------------------------ sample pictures
def picture(w, h, alpha=False, seed=1):
    rnd = random.Random(seed)
    im = Image.new("RGBA", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            r = (x * 255) // max(1, w - 1)
            g = (y * 255) // max(1, h - 1)
            b = ((x ^ y) * 7) & 255
            if (x // 8 + y // 8) % 5 == 0:
                r, g, b = rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)
            a = 255
            if alpha:
                a = (x * 3 + y * 5) & 255
            px[x, y] = (r, g, b, a)
    return im if alpha else im.convert("RGB")


# ------------------------------------------------------------------ PNG writer
def png_chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)


def png_write(samples, w, h, ctype, depth, interlace=False, plte=None, trns=None):
    """samples[y][x] = tuple of channel values at the given depth"""
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]

    def pack_row(vals):
        if depth >= 8:
            out = bytearray()
            for px in vals:
                for v in px:
                    out += v.to_bytes(depth // 8, "big")
            return bytes(out)
        bits = 0
        nb = 0
        out = bytearray()
        for px in vals:
            bits = (bits << depth) | px[0]
            nb += depth
            if nb == 8:
                out.append(bits)
                bits = nb = 0
        if nb:
            out.append(bits << (8 - nb))
        return bytes(out)

    raw = bytearray()
    rnd = random.Random(7)
    passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)] \
        if interlace else [(0, 0, 1, 1)]
    bpp = max(1, chans * depth // 8)
    for (x0, y0, dx, dy) in passes:
        rows = [samples[y][x0::dx] for y in range(y0, h, dy)]
        if not rows or not rows[0]:
            continue
        prev = None
        for vals in rows:
            line = bytearray(pack_row(vals))
            f = rnd.randrange(5)
            filt = bytearray(len(line))
            for i in range(len(line)):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i] if prev else 0
                c = prev[i - bpp] if prev and i >= bpp else 0
                if f == 0:
                    p = 0
                elif f == 1:
                    p = a
                elif f == 2:
                    p = b
                elif f == 3:
                    p = (a + b) // 2
                else:
                    pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                    p = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                filt[i] = (line[i] - p) & 255
            raw += bytes([f]) + filt
            prev = line
    data = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0,
                                                                 1 if interlace else 0))
    if plte:
        data += png_chunk(b"PLTE", bytes(sum(plte, ())))
    if trns is not None:
        data += png_chunk(b"tRNS", trns)
    z = zlib.compress(bytes(raw), 9)
    exp = Image.new("RGBA", (w, h))
    to8 = (lambda v: v >> 8) if depth == 16 else (lambda v: v * 255 // ((1 << depth) - 1))
    tr = None
    if trns is not None and ctype in (0, 2):
        tr = struct.unpack(">" + "H" * (len(trns) // 2), trns)
    pal_a = list(trns) if (trns is not None and ctype == 3) else []
    for y in range(h):
        for x in range(w):
            px = samples[y][x]
            if ctype == 0:
                v = to8(px[0]); c = (v, v, v, 0 if tr and px[0] == tr[0] else 255)
            elif ctype == 2:
                c = tuple(to8(v) for v in px) + (0 if tr and tuple(px) == tuple(tr) else 255,)
            elif ctype == 3:
                c = plte[px[0]] + (pal_a[px[0]] if px[0] < len(pal_a) else 255,)
            elif ctype == 4:
                v = to8(px[0]); c = (v, v, v, to8(px[1]))
            else:
                c = tuple(to8(v) for v in px)
            exp.putpixel((x, y), c)
    # split IDAT to exercise concatenation
    for i in range(0, len(z), 100):
        data += png_chunk(b"IDAT", z[i:i + 100])
    data += png_chunk(b"IEND", b"")
    EXPECTED[data] = exp
    return data


def png_cases():
    out = []
    w, h = 37, 23
    rnd = random.Random(3)
    for depth in (1, 2, 4, 8, 16):
        mx = (1 << depth) - 1
        s = [[(rnd.randrange(mx + 1),) for x in range(w)] for y in range(h)]
        for il in (False, True):
            out.append(("gray%d%s" % (depth, "i" if il else ""), png_write(s, w, h, 0, depth, il)))
        out.append(("gray%dt" % depth, png_write(s, w, h, 0, depth, False, trns=struct.pack(">H", s[0][0][0]))))
    for depth in (8, 16):
        mx = (1 << depth) - 1
        s = [[tuple(rnd.randrange(mx + 1) for _ in range(3)) for x in range(w)] for y in range(h)]
        out.append(("rgb%d" % depth, png_write(s, w, h, 2, depth)))
        out.append(("rgb%di" % depth, png_write(s, w, h, 2, depth, True)))
        out.append(("rgb%dt" % depth, png_write(s, w, h, 2, depth, trns=struct.pack(">HHH", *s[1][1]))))
        s = [[tuple(rnd.randrange(mx + 1) for _ in range(2)) for x in range(w)] for y in range(h)]
        out.append(("ga%d" % depth, png_write(s, w, h, 4, depth, True)))
        s = [[tuple(rnd.randrange(mx + 1) for _ in range(4)) for x in range(w)] for y in range(h)]
        out.append(("rgba%d" % depth, png_write(s, w, h, 6, depth)))
        out.append(("rgba%di" % depth, png_write(s, w, h, 6, depth, True)))
    for depth in (1, 2, 4, 8):
        n = 1 << depth
        plte = [(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)) for _ in range(n)]
        s = [[(rnd.randrange(n),) for x in range(w)] for y in range(h)]
        out.append(("pal%d" % depth, png_write(s, w, h, 3, depth, plte=plte)))
        out.append(("pal%dti" % depth, png_write(s, w, h, 3, depth, True, plte=plte,
                                                 trns=bytes(rnd.randrange(256) for _ in range(n // 2 + 1)))))
    # tiny images
    out.append(("tiny1x1", png_write([[(1, 2, 3, 4)]], 1, 1, 6, 8, True)))
    out.append(("tiny3x2", png_write([[(9, 9, 9)] * 3] * 2, 3, 2, 2, 8, True)))
    # a real photo-sized one through Pillow's encoder
    b = io.BytesIO()
    picture(301, 207, True).save(b, "PNG", optimize=True)
    out.append(("pil_rgba", b.getvalue()))
    return out


# ------------------------------------------------------------------ BMP writer
def bmp_file(header, pal, bits):
    off = 14 + len(header) + len(pal)
    return b"BM" + struct.pack("<IHHI", off + len(bits), 0, 0, off) + header + pal + bits


def rle_reference(d, pal, w, h, bpp):
    rows, row, p = [], [], 0
    while p < len(d) - 1:
        c, v = d[p], d[p + 1]
        p += 2
        if c:
            row += [v if bpp == 8 else ((v >> 4) if i % 2 == 0 else v & 15) for i in range(c)]
        elif v == 0:
            rows.append(row)
            row = []
        elif v == 1:
            break
        else:
            nb = v if bpp == 8 else (v + 1) // 2
            b = d[p:p + nb]
            row += [b[i] if bpp == 8 else ((b[i // 2] >> 4) if i % 2 == 0 else b[i // 2] & 15) for i in range(v)]
            p += (nb + 1) & ~1
    im = Image.new("RGBA", (w, h))
    for y, r in enumerate(rows):
        for x, i in enumerate(r[:w]):
            im.putpixel((x, h - 1 - y), (pal[i * 4 + 2], pal[i * 4 + 1], pal[i * 4], 255))
    return im


def bmp_cases():
    out = []
    rnd = random.Random(5)
    w, h = 29, 17
    for bpp in (1, 4, 8):
        n = 1 << bpp
        pal = b"".join(bytes([rnd.randrange(256), rnd.randrange(256), rnd.randrange(256), 0]) for _ in range(n))
        idx = [[rnd.randrange(n) for x in range(w)] for y in range(h)]
        stride = ((w * bpp + 31) // 32) * 4
        rows = []
        for y in range(h):
            bits = 0
            nb = 0
            row = bytearray()
            for x in range(w):
                bits = (bits << bpp) | idx[y][x]
                nb += bpp
                if nb == 8:
                    row.append(bits)
                    bits = nb = 0
            if nb:
                row.append(bits << (8 - nb))
            row += b"\0" * (stride - len(row))
            rows.append(bytes(row))
        for topdown in (False, True):
            hdr = struct.pack("<IiiHHIIiiII", 40, w, -h if topdown else h, 1, bpp, 0, 0, 2835, 2835, n, 0)
            data = b"".join(rows if topdown else rows[::-1])
            out.append(("bmp%d%s" % (bpp, "td" if topdown else ""), bmp_file(hdr, pal, data)))
        # OS/2 core header, 3-byte palette
        pal3 = b"".join(pal[i * 4:i * 4 + 3] for i in range(n))
        hdr = struct.pack("<IHHHH", 12, w, h, 1, bpp)
        out.append(("os2_%d" % bpp, bmp_file(hdr, pal3, b"".join(rows[::-1]))))
    # RLE8 and RLE4
    for comp, bpp in ((1, 8), (2, 4)):
        n = 1 << bpp
        pal = b"".join(bytes([rnd.randrange(256), rnd.randrange(256), rnd.randrange(256), 0]) for _ in range(n))
        data = bytearray()
        for y in range(h):
            x = 0
            while x < w:
                if rnd.random() < 0.5:
                    c = min(rnd.randrange(1, 9), w - x)
                    v = rnd.randrange(256) if bpp == 8 else (rnd.randrange(16) << 4) | rnd.randrange(16)
                    data += bytes([c, v])
                    x += c
                else:
                    c = min(rnd.randrange(3, 9), w - x)
                    if c < 3:
                        data += bytes([c, rnd.randrange(256)])
                        x += c
                        continue
                    if bpp == 8:
                        body = bytes(rnd.randrange(256) for _ in range(c))
                    else:
                        body = bytes(rnd.randrange(256) for _ in range((c + 1) // 2))
                    data += bytes([0, c]) + body
                    if len(body) & 1:
                        data += b"\0"
                    x += c
            data += b"\0\0"
        data += b"\0\1"
        hdr = struct.pack("<IiiHHIIiiII", 40, w, h, 1, bpp, comp, len(data), 2835, 2835, n, 0)
        f = bmp_file(hdr, pal, bytes(data))
        EXPECTED[f] = rle_reference(bytes(data), pal, w, h, bpp)
        out.append(("rle%d" % bpp, f))
    # 16-bit 555, 565 bitfields, 24, 32, 32 bitfields with alpha (V4 and V5 headers)
    pix = [[(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)) for x in range(w)]
           for y in range(h)]

    def rows_of(fn, bpp):
        stride = ((w * bpp + 31) // 32) * 4
        rows = []
        for y in range(h):
            r = b"".join(fn(*pix[y][x]) for x in range(w))
            rows.append(r + b"\0" * (stride - len(r)))
        return b"".join(rows[::-1])

    d = rows_of(lambda r, g, b, a: struct.pack("<H", (r >> 3) << 10 | (g >> 3) << 5 | b >> 3), 16)
    out.append(("bmp555", bmp_file(struct.pack("<IiiHHIIiiII", 40, w, h, 1, 16, 0, 0, 0, 0, 0, 0), b"", d)))
    d = rows_of(lambda r, g, b, a: struct.pack("<H", (r >> 3) << 11 | (g >> 2) << 5 | b >> 3), 16)
    out.append(("bmp565", bmp_file(struct.pack("<IiiHHIIiiII", 40, w, h, 1, 16, 3, 0, 0, 0, 0, 0),
                                   struct.pack("<III", 0xF800, 0x07E0, 0x001F), d)))
    d = rows_of(lambda r, g, b, a: bytes([b, g, r]), 24)
    out.append(("bmp24", bmp_file(struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, 0, 0, 0, 0, 0), b"", d)))
    d = rows_of(lambda r, g, b, a: bytes([b, g, r, 0]), 32)
    out.append(("bmp32x", bmp_file(struct.pack("<IiiHHIIiiII", 40, w, h, 1, 32, 0, 0, 0, 0, 0, 0), b"", d)))
    d = rows_of(lambda r, g, b, a: bytes([b, g, r, a]), 32)
    v4 = struct.pack("<IiiHHIIiiIIIIII", 108, w, h, 1, 32, 3, 0, 0, 0, 0, 0,
                     0xff0000, 0xff00, 0xff, 0xff000000) + b"BGRs" + b"\0" * 48
    out.append(("bmpv4a", bmp_file(v4, b"", d)))
    v5 = v4[:0] + struct.pack("<I", 124) + v4[4:] + b"\0" * 16
    out.append(("bmpv5a", bmp_file(v5, b"", d)))
    b = io.BytesIO()
    picture(64, 40).save(b, "BMP")
    out.append(("pil_bmp", b.getvalue()))
    return out


def gif_cases():
    out = []
    for inter in (False, True):
        im = picture(83, 61).convert("P", palette=Image.ADAPTIVE, colors=200)
        b = io.BytesIO()
        im.save(b, "GIF", interlace=inter, transparency=5)
        out.append(("gif%s" % ("i" if inter else ""), b.getvalue()))
    im = picture(40, 30).convert("P", palette=Image.ADAPTIVE, colors=4)
    b = io.BytesIO()
    im.save(b, "GIF")
    out.append(("gif4c", b.getvalue()))
    # big one to force full 12-bit code tables and clears
    rnd = random.Random(9)
    im = Image.new("P", (300, 200))
    im.putpalette([rnd.randrange(256) for _ in range(768)])
    im.putdata([rnd.randrange(256) for _ in range(300 * 200)])
    b = io.BytesIO()
    im.save(b, "GIF")
    out.append(("gifnoise", b.getvalue()))
    return out


def jpeg_cases():
    out = []
    base = picture(173, 129)
    for sub, name in ((0, "444"), (1, "422"), (2, "420")):
        for q in (20, 75, 95):
            for prog in (False, True):
                b = io.BytesIO()
                base.save(b, "JPEG", quality=q, subsampling=sub, progressive=prog)
                out.append(("jpg%s_q%d%s" % (name, q, "p" if prog else ""), b.getvalue()))
    b = io.BytesIO()
    base.convert("L").save(b, "JPEG", quality=80)
    out.append(("jpggray", b.getvalue()))
    b = io.BytesIO()
    base.convert("L").save(b, "JPEG", quality=80, progressive=True)
    out.append(("jpggrayp", b.getvalue()))
    b = io.BytesIO()
    base.save(b, "JPEG", quality=85, optimize=True)
    out.append(("jpgopt", b.getvalue()))
    for kw in ({"restart_marker_blocks": 7}, {"restart_marker_rows": 1}):
        try:
            b = io.BytesIO()
            base.save(b, "JPEG", quality=85, **kw)
            out.append(("jpgrst_%s" % list(kw)[0], b.getvalue()))
            b = io.BytesIO()
            base.save(b, "JPEG", quality=85, progressive=True, **kw)
            out.append(("jpgrstp_%s" % list(kw)[0], b.getvalue()))
        except TypeError:
            pass
    b = io.BytesIO()
    base.convert("CMYK").save(b, "JPEG", quality=90)
    out.append(("jpgcmyk", b.getvalue()))
    for orient in (3, 6, 8):
        ex = Image.Exif()
        ex[0x0112] = orient
        b = io.BytesIO()
        picture(60, 30).save(b, "JPEG", quality=90, exif=ex.tobytes())
        out.append(("jpgexif%d" % orient, b.getvalue()))
    b = io.BytesIO()
    picture(1, 1).save(b, "JPEG")
    out.append(("jpg1x1", b.getvalue()))
    b = io.BytesIO()
    picture(640, 480).save(b, "JPEG", quality=90, progressive=True)
    out.append(("jpgbigp", b.getvalue()))
    return out


def webp_cases():
    out = []
    for (w, h) in ((173, 129), (16, 16), (1, 1), (333, 57)):
        base = picture(w, h)
        for q in (10, 50, 90):
            b = io.BytesIO()
            base.save(b, "WEBP", quality=q)
            out.append(("webp%dx%d_q%d" % (w, h, q), b.getvalue(), "lossy"))
        b = io.BytesIO()
        base.save(b, "WEBP", lossless=True)
        out.append(("webpll%dx%d" % (w, h), b.getvalue(), "exact"))
        ba = picture(w, h, True)
        b = io.BytesIO()
        ba.save(b, "WEBP", lossless=True, exact=True)
        out.append(("webpllA%dx%d" % (w, h), b.getvalue(), "exact"))
        b = io.BytesIO()
        ba.save(b, "WEBP", quality=70, exact=True)
        out.append(("webpA%dx%d" % (w, h), b.getvalue(), "lossy"))
    # few colours: triggers colour indexing with pixel packing
    for colors in (2, 4, 16, 200):
        im = picture(97, 45).convert("P", palette=Image.ADAPTIVE, colors=colors).convert("RGB")
        b = io.BytesIO()
        im.save(b, "WEBP", lossless=True)
        out.append(("webppal%d" % colors, b.getvalue(), "exact"))
    for method in (0, 3, 6):
        b = io.BytesIO()
        picture(210, 150, True).save(b, "WEBP", lossless=True, method=method, exact=True)
        out.append(("webpllm%d" % method, b.getvalue(), "exact"))
        b = io.BytesIO()
        picture(210, 150).save(b, "WEBP", quality=60, method=method)
        out.append(("webpm%d" % method, b.getvalue(), "lossy"))
    b = io.BytesIO()
    picture(50, 40, True).save(b, "WEBP", save_all=True, append_images=[picture(50, 40, True, 2)], lossless=True)
    out.append(("webpanim", b.getvalue(), "exact"))
    b = io.BytesIO()
    picture(640, 480).save(b, "WEBP", quality=80)
    out.append(("webpbig", b.getvalue(), "lossy"))
    return out


# ------------------------------------------------------------------ run
def decode(exe, data, tmp, name):
    src = os.path.join(tmp, name + ".bin")
    dst = os.path.join(tmp, name + ".raw")
    open(src, "wb").write(data)
    r = subprocess.run([exe, "decode", src, dst], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        return None, r.stdout
    raw = open(dst, "rb").read()
    nl = raw.index(b"\n")
    w, h = map(int, raw[:nl].split())
    return (w, h, raw[nl + 1:]), r.stdout


def reference(data):
    if data in EXPECTED:
        return EXPECTED[data]
    im = Image.open(io.BytesIO(data))
    im.seek(0)
    if im.format == "JPEG":
        from PIL import ImageOps
        im = ImageOps.exif_transpose(im)
    return im.convert("RGBA")


def compare(ours, ref, mode):
    w, h, raw = ours
    if (w, h) != ref.size:
        return "size %dx%d, expected %dx%d" % (w, h, ref.size[0], ref.size[1])
    exp = ref.tobytes()  # RGBA
    diffs = []
    tot = 0
    mx = 0
    for i in range(0, len(exp), 4):
        b, g, r, a = raw[i], raw[i + 1], raw[i + 2], raw[i + 3]
        er, eg, eb, ea = exp[i], exp[i + 1], exp[i + 2], exp[i + 3]
        if mode == "exact" and ea == 0 and a == 0:
            continue
        d = max(abs(r - er), abs(g - eg), abs(b - eb), abs(a - ea))
        tot += abs(r - er) + abs(g - eg) + abs(b - eb) + abs(a - ea)
        mx = max(mx, d)
        if d and len(diffs) < 3:
            diffs.append((i // 4 % w, i // 4 // w, (r, g, b, a), (er, eg, eb, ea)))
    mean = tot / (len(exp) or 1)
    if mode == "exact" and mx:
        return "max diff %d, first %s" % (mx, diffs)
    if mode != "exact" and (mean > 2.5 or mx > 64):
        return "mean %.2f max %d, first %s" % (mean, mx, diffs)
    return None if mode == "exact" else ("ok mean %.2f max %d" % (mean, mx))


def main():
    keep = None
    if "--keep" in sys.argv:
        keep = sys.argv[sys.argv.index("--keep") + 1]
        os.makedirs(keep, exist_ok=True)
    tmp = keep or tempfile.mkdtemp(prefix="infimg")
    exe = build(tmp)
    cases = [(n, d, "exact") for n, d in png_cases() + bmp_cases() + gif_cases()]
    cases += [(n, d, "lossy") for n, d in jpeg_cases()]
    cases += webp_cases()
    fails = 0
    for name, data, mode in cases:
        ours, log = decode(exe, data, tmp, name)
        if ours is None:
            print("FAIL %-24s decode failed: %s" % (name, log.strip()[:200]))
            fails += 1
            continue
        try:
            ref = reference(data)
        except Exception as e:
            print("SKIP %-24s pillow cannot read: %s" % (name, e))
            continue
        res = compare(ours, ref, mode)
        if res and not res.startswith("ok"):
            print("FAIL %-24s %s" % (name, res))
            fails += 1
        else:
            print("pass %-24s %s" % (name, res or ""))
    # encoders: decode, re-encode, read back with Pillow
    for name, data, mode in cases[::5]:
        for fmt in ("png", "bmp"):
            src = os.path.join(tmp, name + ".bin")
            dst = os.path.join(tmp, name + "." + fmt)
            r = subprocess.run([exe, fmt, src, dst], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if r.returncode:
                print("FAIL enc %s %s: %s" % (fmt, name, r.stdout.strip()))
                fails += 1
                continue
            ours, _ = decode(exe, data, tmp, name + "_again")
            back = Image.open(dst).convert("RGBA")
            res = compare(ours, back, "exact")
            if res:
                print("FAIL enc %s %-20s %s" % (fmt, name, res))
                fails += 1
            else:
                print("pass enc %s %s" % (fmt, name))
    # robustness: truncated and damaged files must fail cleanly (the sanitizers watch)
    rnd = random.Random(11)
    crashes = 0
    for name, data, mode in cases:
        for k in range(6):
            d = bytearray(data)
            if k < 3:
                d = d[:rnd.randrange(1, len(d))]
            else:
                for _ in range(1 + k * 3):
                    d[rnd.randrange(len(d))] = rnd.randrange(256)
            src = os.path.join(tmp, "fuzz.bin")
            open(src, "wb").write(bytes(d))
            r = subprocess.run([exe, "decode", src, os.path.join(tmp, "fuzz.raw")], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, timeout=60)
            if r.returncode not in (0, 1) or "Sanitizer" in r.stdout or "runtime error" in r.stdout:
                print("CRASH %s #%d: %s" % (name, k, r.stdout[-400:]))
                open(os.path.join(tmp, "crash_%s_%d.bin" % (name, k)), "wb").write(bytes(d))
                crashes += 1
    print("fuzz: %d crashes" % crashes)
    fails += crashes
    print("%d failures in %d cases" % (fails, len(cases)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

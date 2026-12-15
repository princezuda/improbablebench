#!/usr/bin/env python3
"""Convert the 24-bit BMP frames a DOS VM test saves into PNG files next to
them (no dependencies).
    bmp2png.py FILE.BMP...
"""
import struct
import sys
import zlib


def convert(path):
    d = open(path, "rb").read()
    if d[:2] != b"BM":
        raise ValueError("not a BMP")
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    if bpp != 24:
        raise ValueError("only 24-bit BMPs")
    stride = (w * 3 + 3) & ~3
    top_down = h < 0
    h = abs(h)
    raw = bytearray()
    for y in range(h):
        row = y if top_down else h - 1 - y
        p = off + row * stride
        raw.append(0)
        for x in range(w):
            b, g, r = d[p + x * 3:p + x * 3 + 3]
            raw += bytes((r, g, b))

    def chunk(t, body):
        c = struct.pack(">I", len(body)) + t + body
        return c + struct.pack(">I", zlib.crc32(t + body) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    out = path[:-4] + ".png"
    open(out, "wb").write(png)
    print("%s: %dx%d -> %s" % (path, w, h, out))


for a in sys.argv[1:]:
    convert(a)

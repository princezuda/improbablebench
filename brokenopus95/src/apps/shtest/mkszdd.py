#!/usr/bin/env python3
"""Make the LZ32 test data for SHTEST: a plain text file, the same file
squeezed in the SZDD format of the DOS/Windows COMPRESS tool, and in KWAJ
(method 2, the same LZSS, with the original name stored in the header).

The encoder keeps the exact window the expander keeps (4096 bytes of spaces,
writing from 4096 - 16) and emits a match only after checking that expanding
it reproduces the input, so its output is correct by construction.

    python3 apps/shtest/mkszdd.py        (rewrites lztest.txt, lztest.tx_, lzkwaj.tx_)
"""
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
N = 4096
START = N - 16


def sample_text():
    lines = ["Infinity 95 LZ32 expansion test", "=" * 31, ""]
    words = ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel", "india", "juliet"]
    x = 12345
    for i in range(260):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        k = 3 + x % 7
        line = "%03d: " % i + " ".join(words[(x >> (3 * j)) % 10] for j in range(k))
        lines.append(line)
    lines.append("")
    lines.append("The end.")
    return ("\r\n".join(lines) + "\r\n").encode("ascii")


def lzss(data):
    window = bytearray(b" " * N)
    wpos = START
    out = bytearray()
    i = 0
    index = {}  # 3-byte prefix -> recent window positions

    def remember(pos):
        key = bytes(window[(pos + k) % N] for k in range(3))
        index.setdefault(key, []).append(pos)

    def try_match(p, maxlen):
        # simulate the expander copying from p while writing at wpos
        pending = {}
        length = 0
        wp = wpos
        while length < maxlen:
            src = (p + length) % N
            c = pending.get(src, window[src])
            if c != data[i + length]:
                break
            pending[wp] = c
            wp = (wp + 1) % N
            length += 1
        return length

    while i < len(data):
        ctl_at = len(out)
        out.append(0)
        ctl = 0
        for bit in range(8):
            if i >= len(data):
                break
            maxlen = min(18, len(data) - i)
            best, bestpos = 0, 0
            if maxlen >= 3:
                key = bytes(data[i:i + 3])
                cands = index.get(key, [])
                for p in reversed(cands[-64:]):
                    # the position must still hold the prefix
                    if bytes(window[(p + k) % N] for k in range(3)) != key:
                        continue
                    l = try_match(p, maxlen)
                    if l > best:
                        best, bestpos = l, p
                        if l == maxlen:
                            break
            if best >= 3:
                out.append(bestpos & 0xFF)
                out.append(((bestpos >> 4) & 0xF0) | (best - 3))
                run = best
            else:
                ctl |= 1 << bit
                out.append(data[i])
                run = 1
            for k in range(run):
                window[wpos] = data[i + k]
                # positions whose 3-byte prefix changed get re-indexed lazily
                remember((wpos - 2) % N)
                wpos = (wpos + 1) % N
            i += run
        out[ctl_at] = ctl
    return bytes(out)


def expand(comp, length):
    """reference expander, to check the encoder"""
    window = bytearray(b" " * N)
    wpos = START
    out = bytearray()
    i = 0
    while len(out) < length and i < len(comp):
        ctl = comp[i]
        i += 1
        for bit in range(8):
            if len(out) >= length or i >= len(comp):
                break
            if ctl & (1 << bit):
                c = comp[i]
                i += 1
                out.append(c)
                window[wpos] = c
                wpos = (wpos + 1) % N
            else:
                p = comp[i] | ((comp[i + 1] & 0xF0) << 4)
                l = (comp[i + 1] & 15) + 3
                i += 2
                for k in range(l):
                    c = window[(p + k) % N]
                    out.append(c)
                    window[wpos] = c
                    wpos = (wpos + 1) % N
    return bytes(out)


def main():
    text = sample_text()
    comp = lzss(text)
    assert expand(comp, len(text)) == text, "encoder self-check failed"
    szdd = b"SZDD\x88\xf0\x27\x33" + b"A" + b"T" + struct.pack("<I", len(text)) + comp
    name, ext = b"LZKWAJ", b"TXT"
    hdr_extra = struct.pack("<I", len(text)) + name + b"\0" + ext + b"\0"
    off = 14 + len(hdr_extra)
    kwaj = b"KWAJ\x88\xf0\x27\xd1" + struct.pack("<HHH", 2, off, 0x0001 | 0x0008 | 0x0010) + hdr_extra + comp
    for fn, blob in (("lztest.txt", text), ("lztest.tx_", szdd), ("lzkwaj.tx_", kwaj)):
        with open(os.path.join(HERE, fn), "wb") as f:
            f.write(blob)
    print("text %d bytes, compressed %d (%.0f%%)" % (len(text), len(comp), 100.0 * len(comp) / len(text)))


if __name__ == "__main__":
    main()

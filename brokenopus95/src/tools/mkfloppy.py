#!/usr/bin/env python3
"""Make a FAT12 floppy disk image, formatted the way DOS FORMAT does.

    mkfloppy.py OUT.IMA [--size 1440|720|1200|360|2880] [--label NAME]
                [--serial HEX] [--old] [FILE | NAME=HOSTFILE | DIR/NAME=HOSTFILE ...]
    mkfloppy.py OUT.IMA --blank [--size ...]       an unformatted disk (all F6h)

--old writes a DOS 3.3 boot sector (no extended boot record, so no serial
number or label in it), as most commercial disks of the late 1980s had.
Directories one level deep are made for DIR/NAME. Also used as a module:
make_image(path, size_kb, label, files, serial, old) with files a dict of
"NAME" or "DIR/NAME" -> bytes.
"""
import argparse
import os
import struct
import sys

# sectors, sectors per cluster, root entries, media byte, sectors per FAT, sectors per track, heads
FORMATS = {
    360: (720, 2, 112, 0xFD, 2, 9, 2),
    720: (1440, 2, 112, 0xF9, 3, 9, 2),
    1200: (2400, 1, 224, 0xF9, 7, 15, 2),
    1440: (2880, 1, 224, 0xF0, 9, 18, 2),
    2880: (5760, 2, 240, 0xF0, 9, 36, 2),
}

# boot code: print the message at 7C00h+MSG and wait for a key, then INT 19h
BOOT_MSG = b"\r\nThis is not a system disk.\r\nReplace the disk and press any key.\r\n\0"


def boot_code(base):
    msg = base + 0x7C00 + 23
    code = bytes([0xFA, 0x31, 0xC0, 0x8E, 0xD8, 0x8E, 0xD0, 0xBC, 0x00, 0x7C, 0xFB,   # cli, ds=ss=0, sp=7C00
                  0xBE]) + struct.pack("<H", msg) + bytes([                         # mov si, msg
                  0xAC, 0x08, 0xC0, 0x74, 0x09, 0xB4, 0x0E, 0xBB, 0x07, 0x00, 0xCD, 0x10, 0xEB, 0xF2,
                  0x30, 0xE4, 0xCD, 0x16, 0xCD, 0x19])
    # fix up: the message sits right after the code
    msg = base + 0x7C00 + len(code)
    code = code[:12] + struct.pack("<H", msg) + code[14:]
    return code + BOOT_MSG


def short_name(name):
    name = name.upper()
    base, _, ext = name.partition(".")
    if not base or len(base) > 8 or len(ext) > 3:
        raise ValueError("not an 8.3 name: " + name)
    return (base.ljust(8) + ext.ljust(3)).encode("ascii")


def dirent(name11, attr, cluster, size, date=(1991 - 1980) << 9 | 9 << 5 | 30, time_=12 << 11):
    return struct.pack("<11sBBBHHHHHHHI", name11, attr, 0, 0, time_, date, date, 0, time_, date, cluster, size)


def make_image(path, size_kb=1440, label=None, files=None, serial=0x1991C0DE, old=False):
    sectors, spc, rootents, media, fatsz, spt, heads = FORMATS[size_kb]
    files = files or {}
    bs = bytearray(512)
    bs[0:3] = b"\xEB\x3C\x90"
    bs[3:11] = b"INF95FD "
    struct.pack_into("<HBHBHHBHHHI", bs, 11, 512, spc, 1, 2, rootents, sectors, media, fatsz, spt, heads, 0)
    struct.pack_into("<I", bs, 32, 0)
    if old:
        code_at = 0x1E
    else:
        bs[36] = 0          # drive number
        bs[38] = 0x29
        struct.pack_into("<I", bs, 39, serial)
        bs[43:54] = (label or "NO NAME").upper().ljust(11)[:11].encode("ascii")
        bs[54:62] = b"FAT12   "
        code_at = 0x3E
    bs[1] = code_at - 2
    code = boot_code(code_at)
    bs[code_at:code_at + len(code)] = code
    bs[510:512] = b"\x55\xAA"
    root_sectors = rootents * 32 // 512
    data_start = 1 + 2 * fatsz + root_sectors
    nclus = (sectors - data_start) // spc
    cbytes = spc * 512
    fat = [0] * (nclus + 2)
    fat[0] = 0xF00 | media
    fat[1] = 0xFFF
    data = bytearray((sectors - data_start) * 512)
    nextc = [2]

    def alloc(blob):
        if not blob:
            return 0
        n = (len(blob) + cbytes - 1) // cbytes
        first = nextc[0]
        if first + n > nclus + 2:
            raise ValueError("disk full")
        for i in range(n):
            c = first + i
            fat[c] = c + 1 if i < n - 1 else 0xFFF
            off = (c - 2) * cbytes
            chunk = blob[i * cbytes:(i + 1) * cbytes]
            data[off:off + len(chunk)] = chunk
        nextc[0] += n
        return first

    root = bytearray(root_sectors * 512)
    rootn = [0]

    def add_root(ent):
        root[rootn[0] * 32:rootn[0] * 32 + 32] = ent
        rootn[0] += 1

    if label:
        add_root(dirent(label.upper().ljust(11)[:11].encode("ascii"), 0x08, 0, 0))
    dirs = {}
    for name in files:
        if "/" in name:
            d, _, n = name.partition("/")
            dirs.setdefault(d.upper(), []).append((n, files[name]))
    for name in sorted(n for n in files if "/" not in n):
        blob = files[name]
        add_root(dirent(short_name(name), 0x20, alloc(blob), len(blob)))
    for d, entries in sorted(dirs.items()):
        # the directory's own clusters come first so "." can name them
        need = (len(entries) + 2) * 32
        n = (need + cbytes - 1) // cbytes
        first = nextc[0]
        body = bytearray(n * cbytes)
        nextc[0] += n
        for i in range(n):
            fat[first + i] = first + i + 1 if i < n - 1 else 0xFFF
        body[0:32] = dirent(b".          ", 0x10, first, 0)
        body[32:64] = dirent(b"..         ", 0x10, 0, 0)
        for i, (fn, blob) in enumerate(sorted(entries)):
            body[64 + i * 32:96 + i * 32] = dirent(short_name(fn), 0x20, alloc(blob), len(blob))
        for i in range(n):
            off = (first + i - 2) * cbytes
            data[off:off + cbytes] = body[i * cbytes:(i + 1) * cbytes]
        add_root(dirent(short_name(d), 0x10, first, 0))
    fatb = bytearray(fatsz * 512)
    for c in range(len(fat)):
        v = fat[c]
        o = c + c // 2
        if c & 1:
            fatb[o] = (fatb[o] & 0x0F) | ((v << 4) & 0xF0)
            fatb[o + 1] = (v >> 4) & 0xFF
        else:
            fatb[o] = v & 0xFF
            fatb[o + 1] = (fatb[o + 1] & 0xF0) | ((v >> 8) & 0x0F)
    img = bytes(bs) + bytes(fatb) * 2 + bytes(root) + bytes(data)
    assert len(img) == sectors * 512
    with open(path, "wb") as f:
        f.write(img)
    return img


def blank_image(path, size_kb=1440):
    with open(path, "wb") as f:
        f.write(b"\xF6" * (FORMATS[size_kb][0] * 512))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("files", nargs="*")
    ap.add_argument("--size", type=int, default=1440, choices=sorted(FORMATS))
    ap.add_argument("--label")
    ap.add_argument("--serial", default="1991C0DE")
    ap.add_argument("--old", action="store_true")
    ap.add_argument("--blank", action="store_true")
    a = ap.parse_intermixed_args()
    if a.blank:
        blank_image(a.out, a.size)
        return 0
    files = {}
    for spec in a.files:
        name, eq, host = spec.partition("=")
        if not eq:
            host, name = spec, os.path.basename(spec)
        files[name] = open(host, "rb").read()
    make_image(a.out, a.size, a.label, files, int(a.serial, 16), a.old)
    return 0


if __name__ == "__main__":
    sys.exit(main())

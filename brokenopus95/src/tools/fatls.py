#!/usr/bin/env python3
"""Inspect an Infinity 95 disk image from the host (read-only).

    fatls.py IMAGE [PART] ls  PATH
    fatls.py IMAGE [PART] cat PATH
    fatls.py IMAGE [PART] get PATH OUTFILE
    fatls.py IMAGE [PART] check           # dirty bit, lost clusters
PART is 1 (C:, default) or 2 (D:).
"""
import struct
import sys


class Vol:
    def __init__(self, img, part):
        self.f = open(img, "rb")
        self.f.seek(446 + (part - 1) * 16)
        e = self.f.read(16)
        self.start = struct.unpack_from("<I", e, 8)[0]
        bs = self.sec(0)
        self.bps, self.spc, self.res, self.nf, self.rootents, tot16, _, fsz16 = struct.unpack_from("<HBHBHHBH", bs, 11)
        tot32, fsz32 = struct.unpack_from("<II", bs, 32)
        self.total = tot16 or tot32
        self.fsz = fsz16 or fsz32
        self.rootsecs = (self.rootents * 32 + 511) // 512
        self.fat_start = self.res
        self.root_start = self.res + self.nf * self.fsz
        self.data = self.root_start + self.rootsecs
        self.nclus = (self.total - self.data) // self.spc
        self.type = 12 if self.nclus < 4085 else 16 if self.nclus < 65525 else 32
        self.rootclus = struct.unpack_from("<I", bs, 44)[0] if self.type == 32 else 0
        self.fatbytes = self.read(self.fat_start, self.fsz * 512)

    def read(self, s, n):
        self.f.seek((self.start + s) * 512)
        return self.f.read(n)

    def sec(self, s):
        return self.read(s, 512)

    def fat(self, c):
        if self.type == 32:
            return struct.unpack_from("<I", self.fatbytes, c * 4)[0] & 0x0FFFFFFF
        if self.type == 16:
            return struct.unpack_from("<H", self.fatbytes, c * 2)[0]
        v = struct.unpack_from("<H", self.fatbytes, c + c // 2)[0]
        return v >> 4 if c & 1 else v & 0xFFF

    def eoc(self, v):
        return v >= {12: 0xFF8, 16: 0xFFF8, 32: 0x0FFFFFF8}[self.type]

    def chain(self, c):
        out = []
        while 2 <= c < self.nclus + 2 and len(out) <= self.nclus:
            out.append(c)
            c = self.fat(c)
            if self.eoc(c):
                break
        return out

    def clus(self, c):
        return self.read(self.data + (c - 2) * self.spc, self.spc * 512)

    def dir_bytes(self, c):
        if c == 0:
            if self.type == 32:
                c = self.rootclus
            else:
                return self.read(self.root_start, self.rootsecs * 512)
        return b"".join(self.clus(x) for x in self.chain(c))

    def entries(self, c):
        raw = self.dir_bytes(c)
        lfn = {}
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = {}
                continue
            if e[11] == 0x0F:
                seq = e[0] & 0x1F
                chars = e[1:11] + e[14:26] + e[28:32]
                lfn[seq] = chars.decode("utf-16-le", "replace")
                continue
            short = e[0:8].decode("latin-1").rstrip() + ("." + e[8:11].decode("latin-1").rstrip() if e[8:11].strip() else "")
            name = "".join(lfn[k] for k in sorted(lfn)).split("\x00")[0] if lfn else short
            lfn = {}
            attr = e[11]
            clus = struct.unpack_from("<H", e, 26)[0] | (struct.unpack_from("<H", e, 20)[0] << 16 if self.type == 32 else 0)
            size = struct.unpack_from("<I", e, 28)[0]
            yield name, short, attr, clus, size

    def lookup(self, path):
        c = 0
        parts = [p for p in path.replace("/", "\\").split("\\") if p]
        ent = ("\\", "\\", 0x10, 0, 0)
        for p in parts:
            for e in self.entries(c):
                if e[0].lower() == p.lower() or e[1].lower() == p.lower():
                    ent = e
                    c = e[3]
                    break
            else:
                return None
        return ent

    def readfile(self, ent):
        data = b"".join(self.clus(x) for x in self.chain(ent[3]))
        return data[:ent[4]]


def main():
    a = sys.argv[1:]
    img = a.pop(0)
    part = int(a.pop(0)) if a and a[0].isdigit() else 1
    v = Vol(img, part)
    cmd = a.pop(0) if a else "ls"
    if cmd == "ls":
        ent = v.lookup(a[0] if a else "\\")
        if not ent:
            sys.exit("not found")
        for name, short, attr, clus, size in v.entries(ent[3]):
            print("%-12s %s %10d  %s" % (short, "<DIR>" if attr & 0x10 else "     ", size, name))
    elif cmd == "cat":
        ent = v.lookup(a[0])
        if not ent:
            sys.exit("not found")
        sys.stdout.buffer.write(v.readfile(ent))
    elif cmd == "get":
        ent = v.lookup(a[0])
        if not ent:
            sys.exit("not found")
        open(a[1], "wb").write(v.readfile(ent))
    elif cmd == "check":
        f1 = v.fat(1)
        clean = (f1 & 0x08000000) if v.type == 32 else (f1 & 0x8000) if v.type == 16 else 1
        print("FAT%d, %d clusters, clean bit %s" % (v.type, v.nclus, "set" if clean else "CLEAR (dirty)"))


if __name__ == "__main__":
    main()

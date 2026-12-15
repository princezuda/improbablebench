#!/usr/bin/env python3
"""Build the Infinity 95 hard-disk image.

Everything in the image is produced here or by the Infinity 95 sources: the
MBR, the partition table, the FAT32/FAT16 file systems (formatted by this
script, not by mkfs), the VFAT long-name entries and the files themselves.

Layout:
    LBA 0            MBR (boot/mbr.asm) + partition table
    LBA 2048         C:  FAT32, bootable. VBR (boot/vbr.asm), FSInfo, backup
                     boot sector at 6, INFLDR (boot/stage2.asm) at sectors 8..
    after C:         D:  FAT16 data volume

usage: mkimage.py --out disk.img --mbr mbr.bin --vbr vbr.bin --stage2 stage2.bin
                  --root rootdir [--droot drootdir] [--size-mb 512]
"""
import argparse
import os
import struct
import sys
import time

SECTOR = 512


def lba_to_chs(lba, heads=255, spt=63):
    cyl = lba // (heads * spt)
    if cyl > 1023:
        return (0xFE, 0xFF, 0xFF)
    head = (lba // spt) % heads
    sec = (lba % spt) + 1
    return (head, sec | ((cyl >> 2) & 0xC0), cyl & 0xFF)


def dos_datetime(t=None):
    tm = time.localtime(t if t is not None else time.time())
    d = ((tm.tm_year - 1980) << 9) | (tm.tm_mon << 5) | tm.tm_mday
    ti = (tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec // 2)
    return d & 0xFFFF, ti & 0xFFFF


def lfn_checksum(short11):
    s = 0
    for c in short11:
        s = (((s & 1) << 7) + (s >> 1) + c) & 0xFF
    return s


VALID83 = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")


class FatVolume:
    """A FAT12/16/32 volume built in memory and then written to the image."""

    def __init__(self, total_sectors, fat_type, spc, hidden, label, reserved=None):
        self.total = total_sectors
        self.fat_type = fat_type
        self.spc = spc
        self.hidden = hidden
        self.label = label.upper().ljust(11)[:11].encode()
        self.nfats = 2
        if fat_type == 32:
            self.reserved = reserved or 128
            self.root_entries = 0
        else:
            self.reserved = reserved or 1
            self.root_entries = 512
        self.root_dir_sectors = (self.root_entries * 32 + SECTOR - 1) // SECTOR
        # iterate to find the FAT size
        fatsz = 1
        while True:
            data = self.total - self.reserved - self.nfats * fatsz - self.root_dir_sectors
            clusters = data // spc
            need = clusters + 2
            if fat_type == 12:
                b = (need * 3 + 1) // 2
            elif fat_type == 16:
                b = need * 2
            else:
                b = need * 4
            n = (b + SECTOR - 1) // SECTOR
            if n <= fatsz:
                break
            fatsz = n
        self.fatsz = fatsz
        self.data_start = self.reserved + self.nfats * fatsz + self.root_dir_sectors
        self.clusters = (self.total - self.data_start) // spc
        if fat_type == 16 and not (4085 <= self.clusters < 65525):
            raise SystemExit("FAT16 cluster count out of range: %d" % self.clusters)
        if fat_type == 32 and self.clusters < 65525:
            raise SystemExit("FAT32 cluster count too small: %d" % self.clusters)
        self.fat = [0] * (self.clusters + 2)
        self.fat[0] = 0x0FFFFFF8 if fat_type == 32 else (0xFFF8 if fat_type == 16 else 0xFF8)
        self.fat[1] = 0x0FFFFFFF if fat_type == 32 else (0xFFFF if fat_type == 16 else 0xFFF)
        self.next_free = 2
        self.clusters_data = {}          # cluster -> bytes
        self.root_fixed = bytearray(self.root_dir_sectors * SECTOR)
        self.eoc = 0x0FFFFFFF if fat_type == 32 else (0xFFFF if fat_type == 16 else 0xFFF)
        self.cbytes = spc * SECTOR
        if fat_type == 32:
            self.root_cluster = self.alloc_chain(1)[0]
            self.root = Dir(self, None, self.root_cluster)
        else:
            self.root_cluster = 0
            self.root = Dir(self, None, 0)

    def alloc_chain(self, n):
        if n == 0:
            return []
        if self.next_free + n > self.clusters + 2:
            raise SystemExit("volume full")
        chain = list(range(self.next_free, self.next_free + n))
        self.next_free += n
        for i, c in enumerate(chain):
            self.fat[c] = chain[i + 1] if i + 1 < len(chain) else self.eoc
        return chain

    def write_data(self, data):
        n = (len(data) + self.cbytes - 1) // self.cbytes
        chain = self.alloc_chain(n)
        for i, c in enumerate(chain):
            self.clusters_data[c] = data[i * self.cbytes:(i + 1) * self.cbytes]
        return chain[0] if chain else 0

    def fat_bytes(self):
        if self.fat_type == 32:
            b = struct.pack("<%dI" % len(self.fat), *self.fat)
        elif self.fat_type == 16:
            b = struct.pack("<%dH" % len(self.fat), *self.fat)
        else:
            out = bytearray()
            for i in range(0, len(self.fat), 2):
                a = self.fat[i]
                c = self.fat[i + 1] if i + 1 < len(self.fat) else 0
                v = a | (c << 12)
                out += struct.pack("<I", v)[:3]
            b = bytes(out)
        return b.ljust(self.fatsz * SECTOR, b"\0")

    def boot_sector(self, vbr):
        bs = bytearray(vbr) if vbr else bytearray(SECTOR)
        if not vbr:
            bs[0:3] = b"\xEB\x3C\x90"
            bs[510:512] = b"\x55\xAA"
        bs[3:11] = b"INFIN95 "
        struct.pack_into("<HBHBHHBHHHII", bs, 11, SECTOR, self.spc, self.reserved,
                         self.nfats, self.root_entries,
                         self.total if self.total < 65536 else 0, 0xF8,
                         0 if self.fat_type == 32 else self.fatsz, 63, 255,
                         self.hidden, self.total if self.total >= 65536 else 0)
        volid = 0x19950824 ^ self.hidden
        if self.fat_type == 32:
            struct.pack_into("<IHHIHH", bs, 36, self.fatsz, 0, 0, self.root_cluster, 1, 6)
            bs[52:64] = b"\0" * 12
            struct.pack_into("<BBBI", bs, 64, 0x80, 0, 0x29, volid)
            bs[71:82] = self.label
            bs[82:90] = b"FAT32   "
        else:
            struct.pack_into("<BBBI", bs, 36, 0x80, 0, 0x29, volid)
            bs[43:54] = self.label
            bs[54:62] = b"FAT16   " if self.fat_type == 16 else b"FAT12   "
            if not vbr:
                # tiny boot code: print a message and halt
                code = (b"\xFA\x31\xC0\x8E\xD8\x8E\xD0\xBC\x00\x7C\xFB\xBE\x00\x00"
                        b"\xAC\x84\xC0\x74\x09\xB4\x0E\xBB\x07\x00\xCD\x10\xEB\xF2\xF4\xEB\xFD")
                msg = b"Not a system disk. This is an Infinity 95 data volume.\0"
                off = 62
                msg_off = 0x7C00 + off + len(code)
                code = code[:12] + struct.pack("<H", msg_off) + code[14:]
                bs[off:off + len(code)] = code
                bs[off + len(code):off + len(code) + len(msg)] = msg
        return bytes(bs)

    def write(self, img, base_lba, vbr=None, stage2=None):
        def put(lba, data):
            img.seek((base_lba + lba) * SECTOR)
            img.write(data)
        self.root.flush()
        bs = self.boot_sector(vbr)
        put(0, bs)
        if self.fat_type == 32:
            free = self.clusters + 2 - self.next_free
            fsinfo = bytearray(SECTOR)
            struct.pack_into("<I", fsinfo, 0, 0x41615252)
            struct.pack_into("<I", fsinfo, 484, 0x61417272)
            struct.pack_into("<II", fsinfo, 488, free, self.next_free)
            struct.pack_into("<I", fsinfo, 508, 0xAA550000)
            put(1, bytes(fsinfo))
            put(6, bs)
            put(7, bytes(fsinfo))
            if stage2:
                if len(stage2) > 112 * SECTOR:
                    raise SystemExit("stage2 too large: %d" % len(stage2))
                put(8, stage2)
        fb = self.fat_bytes()
        for i in range(self.nfats):
            put(self.reserved + i * self.fatsz, fb)
        if self.fat_type != 32:
            put(self.reserved + self.nfats * self.fatsz, bytes(self.root_fixed))
        for c, data in self.clusters_data.items():
            put(self.data_start + (c - 2) * self.spc, data.ljust(self.cbytes, b"\0"))


class Dir:
    def __init__(self, vol, parent, cluster):
        self.vol = vol
        self.parent = parent
        self.cluster = cluster
        self.entries = bytearray()
        self.shortnames = set()
        if parent is not None:
            d, t = dos_datetime()
            self.entries += self.raw_entry(b".          ", 0x10, cluster, 0, d, t)
            pc = parent.cluster if (parent.cluster and parent.parent is not None) else 0
            if vol.fat_type == 32 and parent.parent is None:
                pc = 0
            self.entries += self.raw_entry(b"..         ", 0x10, pc, 0, d, t)
        elif vol.fat_type == 32 or True:
            self.entries += self.raw_entry(vol.label, 0x08, 0, 0, *dos_datetime())

    @staticmethod
    def raw_entry(name11, attr, cluster, size, d, t):
        return struct.pack("<11sBBBHHHHHHHI", name11, attr, 0, 0, t, d, d,
                           (cluster >> 16) & 0xFFFF, t, d, cluster & 0xFFFF, size)

    def make_short(self, name):
        up = name.upper()
        if "." in up and not up.startswith("."):
            base, ext = up.rsplit(".", 1)
        else:
            base, ext = up, ""
        def clean(s):
            return bytes(c if c in VALID83 else ord("_") for c in s.encode("latin-1", "replace") if c not in b" .")
        b, e = clean(base), clean(ext)[:3]
        # an 8.3 name in the wrong case keeps its letters as the short name
        # (TOWN.ZZT for town.zzt, as Windows 95 does) with a long name entry
        # for the case; only a name that does not fit gets a ~n tail
        fits = (len(b) <= 8 and len(clean(ext)) <= 3 and len(b) > 0
                and b.decode() == base.replace(" ", "") and e.decode() == ext)
        if fits and (b.ljust(8) + e.ljust(3)) not in self.shortnames:
            s = b.ljust(8) + e.ljust(3)
            self.shortnames.add(s)
            return s, name != name.upper()
        for i in range(1, 999999):
            tail = b"~%d" % i
            s = (b[:8 - len(tail)] + tail).ljust(8) + e.ljust(3)
            if s not in self.shortnames:
                self.shortnames.add(s)
                return s, True
        raise SystemExit("cannot make short name")

    def add(self, name, attr, cluster, size, mtime=None):
        short, need_lfn = self.make_short(name)
        d, t = dos_datetime(mtime)
        if need_lfn:
            chk = lfn_checksum(short)
            u = name.encode("utf-16-le")
            chars = [u[i:i + 2] for i in range(0, len(u), 2)]
            chars.append(b"\0\0")
            while len(chars) % 13:
                chars.append(b"\xFF\xFF")
            if chars[-13:] == [b"\xFF\xFF"] * 13:
                chars = chars[:-13]
            parts = [chars[i:i + 13] for i in range(0, len(chars), 13)]
            for idx in range(len(parts), 0, -1):
                p = parts[idx - 1]
                seq = idx | (0x40 if idx == len(parts) else 0)
                e = bytearray(32)
                e[0] = seq
                e[1:11] = b"".join(p[0:5])
                e[11] = 0x0F
                e[12] = 0
                e[13] = chk
                e[14:26] = b"".join(p[5:11])
                e[26:28] = b"\0\0"
                e[28:32] = b"".join(p[11:13])
                self.entries += e
        self.entries += self.raw_entry(short, attr, cluster, size, d, t)

    def mkdir(self, name):
        c = self.vol.alloc_chain(1)[0]
        sub = Dir(self.vol, self, c)
        self.add(name, 0x10, c, 0)
        return sub

    def add_file(self, name, data, mtime=None, attr=0x20):
        c = self.vol.write_data(data)
        self.add(name, attr, c, len(data), mtime)

    def flush(self):
        # write subdirectories first (they are flushed by their own objects)
        data = bytes(self.entries)
        v = self.vol
        if self.parent is None and v.fat_type != 32:
            if len(data) > len(v.root_fixed):
                raise SystemExit("root directory full")
            v.root_fixed[:len(data)] = data
            return
        n = max(1, (len(data) + v.cbytes - 1) // v.cbytes)
        # first cluster already allocated; extend the chain if needed
        chain = [self.cluster]
        for _ in range(n - 1):
            nc = v.alloc_chain(1)[0]
            v.fat[chain[-1]] = nc
            v.fat[nc] = v.eoc
            chain.append(nc)
        for i, c in enumerate(chain):
            v.clusters_data[c] = data[i * v.cbytes:(i + 1) * v.cbytes]


def populate(vol, hostdir):
    dirs = []

    def walk(d, host):
        names = sorted(os.listdir(host), key=lambda n: (not os.path.isdir(os.path.join(host, n)), n.lower()))
        for n in names:
            p = os.path.join(host, n)
            if os.path.isdir(p):
                sub = d.mkdir(n)
                dirs.append(sub)
                walk(sub, p)
            else:
                with open(p, "rb") as f:
                    data = f.read()
                attr = 0x20
                if n.upper() in ("KERNEL.SYS", "INFLDR.SYS"):
                    attr |= 0x01 | 0x04          # read-only, system
                d.add_file(n, data, os.path.getmtime(p), attr)
    walk(vol.root, hostdir)
    for d in dirs:
        d.flush()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--mbr", required=True)
    ap.add_argument("--vbr", required=True)
    ap.add_argument("--stage2", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--droot")
    ap.add_argument("--size-mb", type=int, default=512)
    ap.add_argument("--d-mb", type=int, default=96)
    a = ap.parse_args()

    total = a.size_mb * 1024 * 1024 // SECTOR
    c_start = 2048
    d_sectors = a.d_mb * 1024 * 1024 // SECTOR
    c_sectors = total - c_start - d_sectors - 2048
    d_start = c_start + c_sectors + 1024

    mbr = bytearray(open(a.mbr, "rb").read())
    vbr = open(a.vbr, "rb").read()
    stage2 = open(a.stage2, "rb").read()

    def pentry(off, active, ptype, start, count):
        h, s, c = lba_to_chs(start)
        he, se, ce = lba_to_chs(start + count - 1)
        struct.pack_into("<BBBBBBBBII", mbr, 446 + off * 16, 0x80 if active else 0, h, s, c,
                         ptype, he, se, ce, start, count)
    pentry(0, True, 0x0C, c_start, c_sectors)
    pentry(1, False, 0x0E, d_start, d_sectors)

    cvol = FatVolume(c_sectors, 32, 8, c_start, "INFINITY95")
    populate(cvol, a.root)
    dvol = FatVolume(d_sectors, 16, 4, d_start, "GAMES")
    if a.droot and os.path.isdir(a.droot):
        populate(dvol, a.droot)

    with open(a.out, "wb") as img:
        img.truncate(total * SECTOR)
        img.seek(0)
        img.write(bytes(mbr))
        cvol.write(img, c_start, vbr, stage2)
        dvol.write(img, d_start)
    used = (cvol.next_free - 2) * cvol.cbytes
    print("image %s: %d MB, C: FAT32 %d clusters (%d KB used), D: FAT16 %d clusters"
          % (a.out, a.size_mb, cvol.clusters, used // 1024, dvol.clusters))


if __name__ == "__main__":
    main()

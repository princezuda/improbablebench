#!/usr/bin/env python3
"""Build CD images for Infinity 95: ISO 9660 (+ Joliet, + optional Rock Ridge
NM names) from a directory, cue/bin discs with a data track and generated
audio tracks, and the CD-ROM test set. Written from the ECMA-119 layout; no
external tools.

    mkiso.py iso SRCDIR OUT.iso [--label L] [--no-joliet] [--rockridge]
                 [--split NAME=N] [--manifest OUT.txt]
    mkiso.py cue OUT.cue --data-dir DIR --tone HZ:SECONDS [--tone ...] [--split-files]
    mkiso.py testset OUTDIR        everything tools/../apps/cdtest needs:
        OUTDIR/tree/            the source tree (long names, deep directories,
                                a 4.5 MB file, a multi-extent file, 150 names that
                                collide in 8.3, a Latin-1 name, an empty file)
        OUTDIR/cd.iso           that tree, ISO 9660 + Joliet (the QEMU CD)
        OUTDIR/droot/CDTEST/    for the D: drive: DATA.ISO (a copy), RR.ISO (no
                                Joliet, Rock Ridge), AUDIO.CUE/.BIN (data + two
                                tone tracks, one .bin), SPLIT.CUE (one file per
                                track), MANIFEST.TXT, RR.TXT, AUDIO.TXT

Manifest lines (tab separated, Latin-1): "LABEL x", "SERIAL xxxxxxxx",
"D path", "F size crc32 path", "S path shortname".
"""
import argparse
import math
import os
import random
import shutil
import struct
import sys
import zlib

SECTOR = 2048
DATE = (95, 8, 24, 11, 11, 10, 0)           # 1995-08-24 11:11:10 GMT
DCHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")


def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def pad(b, n, fill=b" "):
    return (b + fill * n)[:n]


def ucs2(s):
    return s.encode("utf-16-be")


def win95_serial(vd):
    p = [0, 0, 0, 0]
    for i in range(0, 2048, 4):
        p[3] = (p[3] + vd[i]) & 0xFF
        p[2] = (p[2] + vd[i + 1]) & 0xFF
        p[1] = (p[1] + vd[i + 2]) & 0xFF
        p[0] = (p[0] + vd[i + 3]) & 0xFF
    return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24)


# ---------------------------------------------------------------- short names (the kernel's rule)
DOS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")


def dos_char(c):
    return (ord(c) < 128 and c.upper() in DOS) or ord(c) >= 128


def up(c):
    return c.upper() if ord(c) < 128 else c


def fits_83(n):
    if n in (".", ".."):
        return n
    if n.count(".") > 1 or n.startswith("."):
        return None
    base, _, ext = n.partition(".")
    if "." in n and not ext:
        return None
    if not base or len(base) > 8 or len(ext) > 3:
        return None
    if not all(dos_char(c) for c in base + ext):
        return None
    return "".join(up(c) for c in n)


def basis(n):
    dot = n.rfind(".")
    stem, ext = (n[:dot], n[dot + 1:]) if dot >= 0 else (n, "")
    b = ""
    for c in stem:
        if len(b) == 6:
            break
        if c in " .":
            continue
        b += up(c) if dos_char(c) else "_"
    if not b:
        b = "_"
    e = ""
    if dot >= 0:
        for c in ext:
            if len(e) == 3:
                break
            if c == " ":
                continue
            e += up(c) if dos_char(c) else "_"
    return b, e


def short_names(names):
    """names in directory order -> short names (the kernel numbers BASIS~N in order)"""
    counts, out = {}, []
    for n in names:
        s = fits_83(n)
        if s is None:
            b, e = basis(n)
            k = counts.get((b, e), 0) + 1
            counts[(b, e)] = k
            tail = "~%d" % k
            s = b[:max(1, 8 - len(tail))] + tail + ("." + e if e else "")
        out.append(s)
    return out


# ---------------------------------------------------------------- tree
class Node:
    def __init__(self, name, path, is_dir, parent=None):
        self.name, self.path, self.is_dir, self.parent = name, path, is_dir, parent
        self.children = []
        self.size = 0 if is_dir else os.path.getsize(path)
        self.iso = None                   # primary name
        self.extents = []                 # files: [(lba, len)]
        self.dir_lba = {}                 # tree -> lba
        self.dir_len = {}
        self.number = {}                  # tree -> path table number


def scan(src, parent=None, name=""):
    node = Node(name, src, True, parent)
    for e in sorted(os.listdir(src)):
        p = os.path.join(src, e)
        if os.path.isdir(p):
            node.children.append(scan(p, node, e))
        else:
            node.children.append(Node(e, p, False, node))
    return node


def iso_names(dirnode):
    used = set()
    for c in dirnode.children:
        n = c.name.upper()
        if c.is_dir:
            stem, ext = n, ""
        else:
            dot = n.rfind(".")
            stem, ext = (n[:dot], n[dot + 1:]) if dot > 0 else (n, "")
        stem = "".join(ch if ch in DCHARS else "_" for ch in stem)[:8] or "_"
        ext = "".join(ch if ch in DCHARS else "_" for ch in ext)[:3]
        cand = stem + ("." + ext if ext else "")
        k = 1
        while cand in used:
            t = "_%d" % k
            cand = stem[:8 - len(t)] + t + ("." + ext if ext else "")
            k += 1
        used.add(cand)
        c.iso = cand
        if c.is_dir:
            iso_names(c)


def all_dirs(root):
    """breadth first, children in name order: path table order"""
    out, level = [], [root]
    while level:
        out.extend(level)
        nxt = []
        for d in level:
            nxt.extend(c for c in d.children if c.is_dir)
        level = nxt
    return out


def date7():
    return bytes(DATE)


def dirrec(lba, size, flags, ident, su=b""):
    nl = len(ident)
    body = struct.pack("<B", 0) + both32(lba) + both32(size) + date7() + bytes([flags, 0, 0]) + both16(1) + \
        bytes([nl]) + ident
    if nl % 2 == 0:
        body += b"\0"
    if len(su) % 2:
        su += b"\0"
    body += su
    return bytes([len(body) + 1]) + body


def sorted_children(d, tree):
    key = (lambda c: ucs2(c.name)) if tree == "j" else (lambda c: c.iso + ("" if c.is_dir else ";1"))
    return sorted(d.children, key=key)


def child_records(c, tree, rr):
    """the directory records of one child (several for a multi-extent file)"""
    if tree == "j":
        ident = ucs2(c.name if c.is_dir else c.name + ";1")
    else:
        ident = (c.iso if c.is_dir else c.iso + ";1").encode("ascii")
    su = b""
    if rr and tree == "p":
        nm = c.name.encode("latin-1")
        su = b"NM" + bytes([5 + len(nm), 1, 0]) + nm
    if c.is_dir:
        return [dirrec(c.dir_lba[tree], c.dir_len[tree], 2, ident, su)]
    recs = []
    for i, (lba, ln) in enumerate(c.extents):
        last = i == len(c.extents) - 1
        recs.append(dirrec(lba, ln, 0 if last else 0x80, ident, su))
    return recs or [dirrec(0, 0, 0, ident, su)]


def dir_bytes(d, tree, rr):
    """the directory's content as sectors; records never cross a sector"""
    parent = d.parent or d
    su = b""
    if rr and tree == "p" and d.parent is None:
        su = b"SP" + bytes([7, 1, 0xBE, 0xEF, 0])
    recs = [dirrec(d.dir_lba.get(tree, 0), d.dir_len.get(tree, 0), 2, b"\0", su),
            dirrec(parent.dir_lba.get(tree, 0), parent.dir_len.get(tree, 0), 2, b"\1")]
    for c in sorted_children(d, tree):
        recs.extend(child_records(c, tree, rr))
    out, cur = [], b""
    for r in recs:
        if len(cur) + len(r) > SECTOR:
            out.append(pad(cur, SECTOR, b"\0"))
            cur = b""
        cur += r
    out.append(pad(cur, SECTOR, b"\0"))
    return b"".join(out)


def path_table(dirs, tree, big):
    num = {id(d): i + 1 for i, d in enumerate(dirs)}
    out = b""
    for d in dirs:
        if d.parent is None:
            ident = b"\0"
        elif tree == "j":
            ident = ucs2(d.name)
        else:
            ident = d.iso.encode("ascii")
        par = num[id(d.parent)] if d.parent else 1
        lba = d.dir_lba[tree]
        rec = bytes([len(ident), 0]) + (struct.pack(">IH", lba, par) if big else struct.pack("<IH", lba, par)) + ident
        if len(ident) % 2:
            rec += b"\0"
        out += rec
    return out


def sort_path_table(dirs, tree):
    # level order, then by parent number, then by name: all_dirs is breadth first by name within a parent,
    # which is that order as long as children are sorted by the tree's identifier
    res, level = [], [dirs[0]]
    while level:
        res.extend(level)
        nxt = []
        for d in level:
            kids = [c for c in d.children if c.is_dir]
            kids.sort(key=(lambda c: ucs2(c.name)) if tree == "j" else (lambda c: c.iso))
            nxt.extend(kids)
        level = nxt
    return res


def vd(kind, label, blocks, pt_size, pt_l, pt_m, root_rec, joliet):
    b = bytearray(SECTOR)
    b[0] = kind
    b[1:6] = b"CD001"
    b[6] = 1
    if joliet:
        b[8:40] = pad(ucs2("INFINITY95"), 32, b"\0 ")
        b[40:72] = pad(ucs2(label[:16]), 32, b"\0 ")
        b[88:91] = b"%/E"
    else:
        b[8:40] = pad(b"INFINITY95", 32)
        b[40:72] = pad(label.upper().encode("ascii", "replace")[:32], 32)
    b[80:88] = both32(blocks)
    b[120:124] = both16(1)
    b[124:128] = both16(1)
    b[128:132] = both16(SECTOR)
    b[132:140] = both32(pt_size)
    b[140:144] = struct.pack("<I", pt_l)
    b[148:152] = struct.pack(">I", pt_m)
    b[156:190] = root_rec
    blank = pad(ucs2(""), 128, b"\0 ") if joliet else b" " * 128
    for off in (190, 318, 446, 574):
        b[off:off + 128] = blank
    b[702:813] = (pad(ucs2(""), 111, b"\0 ") if joliet else b" " * 111)[:111]
    stamp = b"1995082411111000\0"
    zero = b"0000000000000000\0"
    b[813:830] = stamp
    b[830:847] = stamp
    b[847:864] = zero
    b[864:881] = zero
    b[881] = 1
    return bytes(b)


def build_iso(src, out, label, joliet=True, rockridge=False, split=None, manifest=None):
    split = split or {}
    root = scan(src)
    iso_names(root)
    trees = ["p"] + (["j"] if joliet else [])
    # layout: 16 PVD, 17 SVD, then terminator, path tables, directories, files
    lba = 16 + 1 + (1 if joliet else 0) + 1
    pts = {}
    for t in trees:
        dirs = sort_path_table(all_dirs(root), t)
        for d in dirs:
            d.dir_lba[t] = 0
            d.dir_len[t] = SECTOR
        size = len(path_table(dirs, t, False))
        secs = (size + SECTOR - 1) // SECTOR
        pts[t] = (dirs, size, lba, lba + secs)
        lba += 2 * secs
    # directory sizes depend on the records, which depend on nothing but names (extents are fixed width)
    for t in trees:
        for d in pts[t][0]:
            d.dir_len[t] = len(dir_bytes(d, t, rockridge))
    for t in trees:
        for d in pts[t][0]:
            d.dir_lba[t] = lba
            lba += d.dir_len[t] // SECTOR
    files = []

    def walk(d):
        for c in d.children:
            if c.is_dir:
                walk(c)
            else:
                files.append(c)
    walk(root)
    for f in files:
        nparts = split.get(f.name, 1)
        if nparts > 1:
            per = (f.size // nparts + SECTOR - 1) // SECTOR * SECTOR
            left = f.size
            while left:
                ln = min(per, left) if left > per else left
                f.extents.append((lba, ln))
                lba += (ln + SECTOR - 1) // SECTOR
                left -= ln
                lba += 1                    # a gap: the extents are not contiguous
        else:
            f.extents.append((lba if f.size else 0, f.size))
            lba += (f.size + SECTOR - 1) // SECTOR
    total = lba
    img = bytearray(total * SECTOR)

    def put(at, data):
        img[at * SECTOR:at * SECTOR + len(data)] = data
    for t in trees:
        dirs, size, pl, pm = pts[t]
        put(pl, path_table(dirs, t, False))
        put(pm, path_table(dirs, t, True))
        for d in dirs:
            put(d.dir_lba[t], dir_bytes(d, t, rockridge))
    for f in files:
        data = open(f.path, "rb").read()
        pos = 0
        for (l, ln) in f.extents:
            put(l, data[pos:pos + ln])
            pos += ln
    pvd = vd(1, label, total, pts["p"][1], pts["p"][2], pts["p"][3], dirrec(root.dir_lba["p"], root.dir_len["p"], 2, b"\0"),
             False)
    put(16, pvd)
    serial = win95_serial(pvd)
    if joliet:
        svd = vd(2, label, total, pts["j"][1], pts["j"][2], pts["j"][3],
                 dirrec(root.dir_lba["j"], root.dir_len["j"], 2, b"\0"), True)
        put(17, svd)
        serial = win95_serial(svd)
    term = bytearray(SECTOR)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1
    put(16 + len(trees), term)
    open(out, "wb").write(img)
    if manifest:
        write_manifest(manifest, root, label if joliet else label.upper(), serial, joliet, rockridge)
    return serial, total


def write_manifest(path, root, label, serial, joliet, rr):
    lines = ["LABEL\t" + label, "SERIAL\t%08X" % serial]

    def walk(d, prefix):
        kids = sorted_children(d, "j" if joliet else "p")
        names = [c.name if (joliet or rr) else c.iso for c in kids]
        shorts = short_names(names)
        for c, nm, sn in zip(kids, names, shorts):
            p = prefix + "\\" + nm
            if c.is_dir:
                lines.append("D\t" + p)
            else:
                crc = zlib.crc32(open(c.path, "rb").read()) & 0xFFFFFFFF
                lines.append("F\t%d\t%08X\t%s" % (c.size, crc, p))
            if sn != nm.upper():
                lines.append("S\t%s\t%s" % (p, sn))
            if c.is_dir:
                walk(c, p)
    walk(root, "")
    open(path, "wb").write(("\r\n".join(lines) + "\r\n").encode("latin-1"))


# ---------------------------------------------------------------- cue / bin
def edc(data):
    c = 0
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0xD8018001 if c & 1 else 0)
    return c


EDC_TABLE = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ (0xD8018001 if c & 1 else 0)
    EDC_TABLE.append(c)


def edc_fast(data):
    c = 0
    for b in data:
        c = EDC_TABLE[(c ^ b) & 0xFF] ^ (c >> 8)
    return c


def bcd(v):
    return ((v // 10) << 4) | (v % 10)


def raw_sector(lba, data):
    a = lba + 150
    m, s, f = a // 4500, (a // 75) % 60, a % 75
    head = b"\0" + b"\xff" * 10 + b"\0" + bytes([bcd(m), bcd(s), bcd(f), 1])
    body = head + data
    return body + struct.pack("<I", edc_fast(body)) + b"\0" * 8 + b"\0" * 276


def tone(hz, seconds, amp=0.35):
    n = int(seconds * 44100)
    n -= n % 588
    out = bytearray(n * 4)
    for i in range(n):
        v = int(math.sin(2 * math.pi * hz * i / 44100) * amp * 32767)
        struct.pack_into("<hh", out, i * 4, v, v)
    return bytes(out)


def msf(frames):
    return "%02d:%02d:%02d" % (frames // 4500, (frames // 75) % 60, frames % 75)


def build_cue(out_cue, data_iso, tones, split_files=False, catalog="0123456789012"):
    """data track (MODE1/2352 from data_iso, or MODE1/2048 when split) + audio tracks with a
    2 second pregap each. Returns [(track, start LBA, frames, hz)]."""
    base = os.path.splitext(out_cue)[0]
    d = os.path.dirname(out_cue)
    iso = open(data_iso, "rb").read()
    nsec = len(iso) // SECTOR
    info = [(1, 0, nsec, 0)]
    lines = ["CATALOG " + catalog]
    if not split_files:
        binname = os.path.basename(base) + ".BIN"
        with open(os.path.join(d, binname), "wb") as b:
            for i in range(nsec):
                b.write(raw_sector(i, iso[i * SECTOR:(i + 1) * SECTOR]))
            lines += ['FILE "%s" BINARY' % binname, "  TRACK 01 MODE1/2352", "    INDEX 01 00:00:00"]
            pos = nsec
            for k, (hz, secs) in enumerate(tones):
                pcm = tone(hz, secs)
                b.write(b"\0" * 2352 * 150)             # pregap in the file (index 0)
                lines += ["  TRACK %02d AUDIO" % (k + 2), "    INDEX 00 " + msf(pos), "    INDEX 01 " + msf(pos + 150)]
                pos += 150
                frames = len(pcm) // 2352
                info.append((k + 2, pos, frames, hz))
                b.write(pcm)
                pos += frames
    else:
        name = os.path.basename(base) + "1.ISO"
        shutil.copyfile(data_iso, os.path.join(d, name))
        lines += ['FILE "%s" BINARY' % name, "  TRACK 01 MODE1/2048", "    INDEX 01 00:00:00"]
        pos = nsec
        for k, (hz, secs) in enumerate(tones):
            pcm = tone(hz, secs)
            name = os.path.basename(base) + "%d.BIN" % (k + 2)
            open(os.path.join(d, name), "wb").write(pcm)
            lines += ['FILE "%s" BINARY' % name, "  TRACK %02d AUDIO" % (k + 2), "    PREGAP 00:02:00",
                      "    INDEX 01 00:00:00"]
            pos += 150
            frames = len(pcm) // 2352
            info.append((k + 2, pos, frames, hz))
            pos += frames
    open(out_cue, "w", newline="\r\n").write("\n".join(lines) + "\n")
    return info


# ---------------------------------------------------------------- the test set
def make_tree(t):
    rnd = random.Random(1995)
    os.makedirs(t)

    def w(rel, data):
        p = os.path.join(t, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, "wb").write(data)
    w("README.TXT", b"Infinity 95 CD-ROM test disc.\r\n")
    w("SETUP.EXE", bytes(rnd.getrandbits(8) for _ in range(30000)))
    w("Long File Name With Spaces.txt", b"A Joliet long name.\r\n" * 40)
    w("Program Files/Game Folder/Data Files/level one.dat", bytes(rnd.getrandbits(8) for _ in range(70000)))
    w("Program Files/Game Folder/readme first.txt", b"read me\r\n")
    w("DEEP/L2/L3/L4/L5/L6/L7/DEEPEST.TXT", b"eight levels down\r\n")
    w("Café Menü.txt", "Café au lait\r\n".encode("latin-1"))
    w("EMPTY.DAT", b"")
    w("BIG/MOVIE.AVI", bytes(rnd.getrandbits(8) for _ in range(4 * 1024 * 1024 + 512 * 1024 + 123)))
    w("BIG/SPANNED.DAT", bytes(rnd.getrandbits(8) for _ in range(3 * 1024 * 1024 + 777)))
    for i in range(150):
        w("MANY/Collision Test File %03d.txt" % i, ("file %d\r\n" % i).encode() * (i % 7 + 1))


def testset(outdir):
    if os.path.exists(outdir):
        shutil.rmtree(outdir)
    os.makedirs(outdir)
    tree = os.path.join(outdir, "tree")
    make_tree(tree)
    droot = os.path.join(outdir, "droot", "CDTEST")
    os.makedirs(droot)
    man = os.path.join(droot, "MANIFEST.TXT")
    iso = os.path.join(outdir, "cd.iso")
    serial, total = build_iso(tree, iso, "Infinity Test CD", joliet=True, split={"SPANNED.DAT": 3}, manifest=man)
    shutil.copyfile(iso, os.path.join(droot, "DATA.ISO"))
    # a small tree for the Rock Ridge (no Joliet) image and the data track of the audio disc
    small = os.path.join(outdir, "small")
    os.makedirs(os.path.join(small, "Sub Dir"))
    open(os.path.join(small, "README.TXT"), "wb").write(b"data track of the audio test disc\r\n")
    open(os.path.join(small, "Rock Ridge Name.txt"), "wb").write(b"long name through NM\r\n" * 5)
    open(os.path.join(small, "Sub Dir", "inner file.bin"), "wb").write(bytes(range(256)) * 20)
    build_iso(small, os.path.join(droot, "RR.ISO"), "RRTEST", joliet=False, rockridge=True,
              manifest=os.path.join(droot, "RR.TXT"))
    small_iso = os.path.join(outdir, "small.iso")
    build_iso(small, small_iso, "AUDIODISC", joliet=True, manifest=os.path.join(droot, "SMALL.TXT"))
    info = build_cue(os.path.join(droot, "AUDIO.CUE"), small_iso, [(500, 6.0), (750, 4.0)])
    info2 = build_cue(os.path.join(droot, "SPLIT.CUE"), small_iso, [(500, 6.0), (750, 4.0)], split_files=True)
    with open(os.path.join(droot, "AUDIO.TXT"), "w", newline="\r\n") as f:
        for name, inf in (("AUDIO", info), ("SPLIT", info2)):
            for (t, start, frames, hz) in inf:
                f.write("%s\t%d\t%d\t%d\t%d\n" % (name, t, start, frames, hz))
    print("cd.iso: %d sectors, serial %04X-%04X; droot %s" % (total, serial >> 16, serial & 0xFFFF,
                                                               os.path.dirname(droot)))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("iso")
    a.add_argument("src")
    a.add_argument("out")
    a.add_argument("--label", default="CDROM")
    a.add_argument("--no-joliet", action="store_true")
    a.add_argument("--rockridge", action="store_true")
    a.add_argument("--split", action="append", default=[])
    a.add_argument("--manifest")
    c = sub.add_parser("cue")
    c.add_argument("out")
    c.add_argument("--data-dir", required=True)
    c.add_argument("--tone", action="append", default=[])
    c.add_argument("--split-files", action="store_true")
    t = sub.add_parser("testset")
    t.add_argument("outdir")
    args = ap.parse_args()
    if args.cmd == "iso":
        split = {k: int(v) for k, v in (s.split("=") for s in args.split)}
        serial, total = build_iso(args.src, args.out, args.label, not args.no_joliet, args.rockridge, split,
                                  args.manifest)
        print("%s: %d sectors, serial %04X-%04X" % (args.out, total, serial >> 16, serial & 0xFFFF))
    elif args.cmd == "cue":
        tmp = args.out + ".data.iso"
        build_iso(args.data_dir, tmp, "DATA")
        tones = [(float(x.split(":")[0]), float(x.split(":")[1])) for x in args.tone]
        for row in build_cue(args.out, tmp, tones, args.split_files):
            print("track %d start %d frames %d %s" % (row[0], row[1], row[2], ("%g Hz" % row[3]) if row[3] else "data"))
        os.unlink(tmp)
    else:
        testset(args.outdir)


if __name__ == "__main__":
    main()

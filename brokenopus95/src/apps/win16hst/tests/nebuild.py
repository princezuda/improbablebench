#!/usr/bin/env python3
"""Write Win16 NE executables and DLLs for the host's tests.

File layout: MZ stub | NE header | segment table | resource table | resident
names | module references | imported names | entry table | non-resident
names | segments (each followed by its relocations) | resource data.
Everything the host's loader (ne.c) reads is produced here and nothing else,
so this file doubles as a compact description of the format.
"""
import os
import struct
import subprocess
import sys
import tempfile

RT_LOBYTE, RT_SEGMENT, RT_FARPTR, RT_OFFSET, RT_FARPTR48, RT_OFFSET32 = 0, 2, 3, 5, 11, 13
RF_INTERNAL, RF_IMPORDINAL, RF_IMPNAME, RF_OSFIXUP, RF_ADDITIVE = 0, 1, 2, 3, 4


class Seg:
    def __init__(self, data, is_code, minalloc=0, relocs=None):
        self.data = data
        self.is_code = is_code
        self.minalloc = minalloc
        self.relocs = relocs or []          # (src_type, offset, target)


class NE:
    def __init__(self, name, is_dll=False):
        self.name = name.upper()
        self.is_dll = is_dll
        self.segs = []
        self.dgroup = 0
        self.cs, self.ip, self.ss, self.sp = 1, 0, 0, 0
        self.heap, self.stack = 0x1000, 0x2000
        self.imports = []
        self.entries = []                   # (segnum, offset, exported), ordinal = index + 1
        self.resident = []                  # (name, ordinal)
        self.resources = []                 # (type_id, res_id, bytes)

    def add_seg(self, seg):
        self.segs.append(seg)
        return len(self.segs)

    def add_resource(self, type_id, res_id, data):
        self.resources.append((type_id, res_id, data))

    def _relocs(self, seg, modref_idx):
        if not seg.relocs:
            return b""
        out = struct.pack("<H", len(seg.relocs))
        for stype, off, target in seg.relocs:
            if target[0] == "internal":
                out += bytes([stype, RF_INTERNAL]) + struct.pack("<HBBH", off, target[1], 0, target[2])
            elif target[0] == "ordinal":
                out += bytes([stype, RF_IMPORDINAL]) + struct.pack("<HHH", off, modref_idx[target[1].upper()],
                                                                      target[2])
            else:
                raise ValueError(target)
        return out

    def build(self, path):
        shift = 4
        unit = 1 << shift
        ne_off = 0x40

        mods = list(dict.fromkeys(m.upper() for m in self.imports))
        modref_idx = {m: i + 1 for i, m in enumerate(mods)}
        impnames = b"\x00"
        name_off = {}
        for m in mods:
            name_off[m] = len(impnames)
            impnames += bytes([len(m)]) + m.encode()
        modref = b"".join(struct.pack("<H", name_off[m]) for m in mods)

        resident = bytes([len(self.name)]) + self.name.encode() + struct.pack("<H", 0)
        for nm, o in self.resident:
            resident += bytes([len(nm)]) + nm.encode() + struct.pack("<H", o)
        resident += b"\x00"

        entry = b""
        for seg, off, exp in self.entries:
            entry += bytes([1, seg, 0x03 if exp else 0x00]) + struct.pack("<H", off)
        entry += b"\x00"

        nonres = bytes([len(self.name)]) + self.name.encode() + struct.pack("<H", 0) + b"\x00"

        by_type = {}
        for t, i, d in self.resources:
            by_type.setdefault(t, []).append((i, d))
        res_len = (2 + sum(8 + 12 * len(v) for v in by_type.values()) + 2 + 1) if by_type else 0

        nseg = len(self.segs)
        o_segtbl = 64
        o_res = o_segtbl + nseg * 8
        o_resident = o_res + res_len
        o_modref = o_resident + len(resident)
        o_impnames = o_modref + len(modref)
        o_entry = o_impnames + len(impnames)
        o_nonres_abs = ne_off + o_entry + len(entry)
        pos = o_nonres_abs + len(nonres)

        # segments
        segtbl = b""
        blobs = []
        for si, seg in enumerate(self.segs):
            rel = self._relocs(seg, modref_idx)
            pos = (pos + unit - 1) & ~(unit - 1)
            flags = (0 if seg.is_code else 1) | (0x0100 if rel else 0)
            if len(seg.data):
                sector, flen = pos >> shift, len(seg.data)
                blobs.append((pos, seg.data + rel))
                pos += len(seg.data) + len(rel)
            else:
                sector, flen = 0, 0
            minalloc = seg.minalloc or len(seg.data)
            if minalloc >= 0x10000:
                minalloc = 0
            segtbl += struct.pack("<HHHH", sector, flen, flags, minalloc)

        # resource data and table
        restbl = b""
        if by_type:
            restbl = struct.pack("<H", shift)
            for t, items in by_type.items():
                restbl += struct.pack("<HHI", t | 0x8000, len(items), 0)
                for i, d in items:
                    pos = (pos + unit - 1) & ~(unit - 1)
                    restbl += struct.pack("<HHHHI", pos >> shift, (len(d) + unit - 1) >> shift, 0x0030, i | 0x8000, 0)
                    blobs.append((pos, d))
                    pos += len(d)
            restbl += struct.pack("<H", 0) + b"\x00"
            assert len(restbl) == res_len

        hdr = bytearray(64)
        hdr[0:2] = b"NE"
        hdr[2], hdr[3] = 5, 10
        flags = 0x8001 if self.is_dll else 0x0002       # library + single data / multiple data
        struct.pack_into("<HH", hdr, 0x04, o_entry, len(entry))
        struct.pack_into("<HHHHHHHHHH", hdr, 0x0C, flags, self.dgroup, self.heap, self.stack, self.ip, self.cs,
                         self.sp, self.ss, nseg, len(mods))
        struct.pack_into("<HHHHHHI", hdr, 0x20, len(nonres), o_segtbl, o_res if by_type else o_resident, o_resident,
                         o_modref, o_impnames, o_nonres_abs)
        struct.pack_into("<HHH", hdr, 0x30, len(self.entries), shift, len(self.resources))
        hdr[0x36] = 2                                   # Windows
        struct.pack_into("<H", hdr, 0x3E, 0x030A)       # expected Windows version

        mz = bytearray(64)
        mz[0:2] = b"MZ"
        struct.pack_into("<H", mz, 0x18, 0x40)
        struct.pack_into("<I", mz, 0x3C, ne_off)

        buf = bytearray(mz + hdr + segtbl + restbl + resident + modref + impnames + entry + nonres)
        assert len(buf) == o_nonres_abs + len(nonres)
        for p, b in blobs:
            if len(buf) < p:
                buf += b"\x00" * (p - len(buf))
            buf[p:p + len(b)] = b
        with open(path, "wb") as f:
            f.write(buf)
        return path


def assemble(src, defines=None):
    cmd = ["nasm", "-f", "bin", "-I", os.path.dirname(os.path.abspath(src)) + "/"]
    for k, v in (defines or {}).items():
        cmd.append("-D%s=%s" % (k, v))
    fd, out = tempfile.mkstemp(suffix=".bin")
    os.close(fd)
    try:
        cmd += ["-o", out, src]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if r.returncode != 0:
            sys.stderr.write(r.stderr.decode())
            raise SystemExit("nasm failed on " + src)
        with open(out, "rb") as f:
            return f.read()
    finally:
        os.unlink(out)


# ---- resources in the Win16 formats -------------------------------------
def menu(items):
    """items: (flags, text, id) or (flags, text, [subitems])."""
    def emit(items):
        b = b""
        for k, it in enumerate(items):
            end = 0x80 if k == len(items) - 1 else 0
            if isinstance(it[2], list):
                b += struct.pack("<H", 0x10 | end | it[0]) + it[1].encode() + b"\x00" + emit(it[2])
            else:
                b += struct.pack("<HH", it[0] | end, it[2]) + it[1].encode() + b"\x00"
        return b
    return struct.pack("<HH", 0, 0) + emit(items)


def dialog(caption, style, x, y, cx, cy, controls, font=None):
    b = struct.pack("<IB", style, len(controls)) + struct.pack("<hhhh", x, y, cx, cy)
    b += b"\x00" + b"\x00" + caption.encode() + b"\x00"         # no menu, default class
    if font:
        b += struct.pack("<H", font[0]) + font[1].encode() + b"\x00"
    for c in controls:
        b += struct.pack("<hhhhHI", c["x"], c["y"], c["cx"], c["cy"], c["id"], c["style"])
        b += bytes([0x80 | c["cls_ord"]]) if isinstance(c["cls_ord"], int) else c["cls_ord"].encode() + b"\x00"
        t = c["text"]
        b += (bytes([0xFF]) + struct.pack("<H", t)) if isinstance(t, int) else t.encode() + b"\x00"
        b += b"\x00"
    return b


def strings(block_id, table):
    base = (block_id - 1) * 16
    out = b""
    for i in range(16):
        e = table.get(base + i, "").encode()
        out += bytes([len(e)]) + e
    return out

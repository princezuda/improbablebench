#!/usr/bin/env python3
"""Assemble the DOS VM test programs with NASM into the directory above.

Every NAME.ASM becomes NAME.COM, except CHILDX.ASM and OTD.ASM, which build
their own MZ headers and become .EXE files. TEST.INC is the shared include.
    python3 build.py
"""
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.dirname(HERE)


def main():
    ok = True
    for src in sorted(glob.glob(os.path.join(HERE, "*.ASM"))):
        name = os.path.splitext(os.path.basename(src))[0]
        ext = ".EXE" if name in ("CHILDX", "OTD") else ".COM"
        dst = os.path.join(OUT, name + ext)
        r = subprocess.run(["nasm", "-f", "bin", "-I", HERE + os.sep, "-o", dst, src])
        if r.returncode:
            ok = False
        else:
            print("%-12s %5d bytes" % (name + ext, os.path.getsize(dst)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

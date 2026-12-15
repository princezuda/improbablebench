#!/usr/bin/env python3
"""Build a test disk image that boots straight into applications.

    mktestimg.py [--no-make] [--run "C:\\INFINITY\\FILES.EXE C:\\"]... [--wait MS]
                 [--add host_path=C:\\DEST\\NAME]... [--mkdir C:\\DIR]... [--big C:\\BIG.TXT=MB]

Runs `make image TESTCFG=APPTEST.CFG`, writes C:\\INFINITY\\APPTEST.TXT (the
command lines APPTEST.EXE starts), copies extra files into the C: tree and
rebuilds build/infinity95.img. Only the test image carries these files.
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))


def host_path(dos):
    p = dos.replace("\\", "/")
    if len(p) >= 2 and p[1] == ":":
        p = p[2:]
    return os.path.join(ROOT, "build", "root", *[x for x in p.split("/") if x])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-make", action="store_true")
    ap.add_argument("--run", action="append", default=[])
    ap.add_argument("--wait", type=int, default=0)
    ap.add_argument("--add", action="append", default=[])
    ap.add_argument("--mkdir", action="append", default=[])
    ap.add_argument("--big", action="append", default=[])
    a = ap.parse_args()
    if not a.no_make:
        r = subprocess.run(["make", "image", "TESTCFG=APPTEST.CFG"], cwd=ROOT, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            print(r.stdout[-3000:])
            sys.exit(1)
    inf = host_path("C:\\INFINITY")
    os.makedirs(inf, exist_ok=True)
    open(os.path.join(inf, "APPTEST.CFG"), "w").write("test\n")
    lines = []
    for cmd in a.run:
        lines.append(cmd)
        if a.wait:
            lines.append("wait %d" % a.wait)
    open(os.path.join(inf, "APPTEST.TXT"), "w").write("\r\n".join(lines) + "\r\n")
    for d in a.mkdir:
        os.makedirs(host_path(d), exist_ok=True)
    for spec in a.add:
        src, dst = spec.split("=", 1)
        dp = host_path(dst)
        os.makedirs(os.path.dirname(dp), exist_ok=True)
        if os.path.isdir(src):
            shutil.copytree(src, dp, dirs_exist_ok=True)
        else:
            shutil.copy(src, dp)
    for spec in a.big:
        dst, mb = spec.split("=", 1)
        dp = host_path(dst)
        os.makedirs(os.path.dirname(dp), exist_ok=True)
        with open(dp, "w", newline="") as f:
            n = 0
            i = 0
            target = int(float(mb) * 1024 * 1024)
            while n < target:
                line = "Line %6d: the quick brown fox jumps over the lazy dog; Infinity 95 Jotter scroll test.\r\n" % i
                f.write(line)
                n += len(line)
                i += 1
    b = os.path.join(ROOT, "build")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "mkimage.py"), "--out", os.path.join(b, "infinity95.img"),
                        "--mbr", os.path.join(b, "boot", "mbr.bin"), "--vbr", os.path.join(b, "boot", "vbr.bin"),
                        "--stage2", os.path.join(b, "boot", "stage2.bin"), "--root", os.path.join(b, "root"),
                        "--droot", os.path.join(ROOT, "rootfs_d"), "--size-mb", "512"], cwd=ROOT,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(r.stdout.strip())
    sys.exit(r.returncode)


if __name__ == "__main__":
    main()

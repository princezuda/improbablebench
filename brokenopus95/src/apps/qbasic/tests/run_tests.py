#!/usr/bin/env python3
"""Headless tests for Infinity BASIC.

Builds the Linux harness (host_linux/qbhost.c + core/*.c) and runs every case
below, comparing what it prints with tests/expected/<case>.txt:

  * language tests (tests/*.bas) - the program's own output
  * graphics - SHA-1 of the rendered screen (PPM) plus POINT() results
  * sound - the PLAY/SOUND note list (frequency, milliseconds)
  * the six samples, driven by scripted keys, ending in a screen dump
  * Make EXE - program packed into a stub, extracted and run again
  * the IDE - typed program, keyword capitalisation, F5 run, error highlight,
    menus, File / Make EXE..., the immediate window
  * per-line syntax checking (what the editor does when the cursor leaves a line)

  run_tests.py            run everything
  run_tests.py NAME...    run cases whose name contains NAME
  run_tests.py --update   rewrite the expected files from the current output
"""
import hashlib
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
EXPECTED = os.path.join(HERE, "expected")


def build(out):
    srcs = sorted(os.path.join(APP, "core", f) for f in os.listdir(os.path.join(APP, "core")) if f.endswith(".c"))
    cmd = ["gcc", "-O2", "-Wall", "-Werror", "-Wno-unused-function", "-Wno-sign-compare", "-Wno-unused-variable",
           "-Wno-unused-but-set-variable", "-fno-builtin", "-fno-strict-aliasing", "-o", out,
           os.path.join(APP, "host_linux", "qbhost.c")] + srcs
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        sys.exit("harness build failed")


def sample(name):
    return os.path.join(APP, "samples", name)


def test(name):
    return os.path.join(HERE, name)


# name, harness arguments ({tmp} is the case's scratch directory)
CASES = [
    ("basic_print", [test("basic_print.bas")]),
    ("procs", [test("procs.bas")]),
    ("errors_io", ["--keys", "Ada{ENTER}x,4{ENTER}3,4{ENTER}a line, with a comma{ENTER}", test("errors_io.bas")]),
    ("lang2", [test("lang2.bas")]),
    ("gfx13", ["--ppm", "{tmp}/screen.ppm", test("gfx13.bas")]),
    ("sound_events", ["--notes", "--keys", "{WAIT 3.2}{UP}{WAIT 0.2}{UP}{WAIT 0.5}q", test("sound_events.bas")]),
    # samples: scripted keys, final screen as text (and pixels for graphics modes)
    ("sample_snake", ["--quiet", "--text", "--keys",
                      "{WAIT 1} {WAIT 1.5}{UP}{WAIT 0.6}{LEFT}{WAIT 0.8}{DOWN}{WAIT 1}q{WAIT 1}n",
                      sample("snake.bas")]),
    ("sample_snake_gameover", ["--quiet", "--text", "--max-stmts", "3000000", "--keys",
                               "{WAIT 1} {WAIT 1}{DOWN}{WAIT 0.5}{RIGHT}", sample("snake.bas")]),
    ("sample_artillery", ["--quiet", "--ppm", "{tmp}/screen.ppm", "--keys",
                          "{WAIT 1}45{ENTER}70{ENTER}{WAIT 3}60{ENTER}55{ENTER}", sample("artillry.bas")]),
    ("sample_pong", ["--quiet", "--ppm", "{tmp}/screen.ppm", "--max-stmts", "400000",
                     "--keys", "{WAIT 0.2}{UP}{UP}{WAIT 0.3}{DOWN}", sample("pong.bas")]),
    ("sample_pong_quit", ["--quiet", "--text", "--keys", "{WAIT 2}{ESC}{WAIT 1}x", sample("pong.bas")]),
    ("sample_drawplay", ["--quiet", "--notes", "--text", "--keys",
                         "{WAIT 3}a{WAIT 3}b{WAIT 3}c{WAIT 3}d{WAIT 6}e", sample("drawplay.bas")]),
    ("sample_drawplay_scene2", ["--quiet", "--ppm", "{tmp}/screen.ppm", "--keys", "{WAIT 3}a",
                                "--max-stmts", "3000000", sample("drawplay.bas")]),
    ("sample_plasma", ["--quiet", "--ppm", "{tmp}/screen.ppm", "--max-stmts", "2500000", sample("plasma.bas")]),
    ("sample_plasma_quit", ["--quiet", "--text", "--keys", "{WAIT 3}x", sample("plasma.bas")]),
    ("sample_adventure", ["--keys",
                          "look{ENTER}n{ENTER}open door{ENTER}s{ENTER}e{ENTER}take key{ENTER}w{ENTER}n{ENTER}"
                          "open door{ENTER}w{ENTER}take matches{ENTER}d{ENTER}take oil{ENTER}i{ENTER}u{ENTER}"
                          "e{ENTER}n{ENTER}u{ENTER}light lamp{ENTER}",
                          sample("adventur.bas")]),
    # Make EXE: pack into a stub, then run the program back out of the image
    ("make_exe", "make"),
    # the editor
    ("ide_type_and_run", ["--ide", "--text", "--keys",
                          "cls{ENTER}for i=1 to 3: print i*i;: next{ENTER}print \"done\"{ENTER}{F5}{WAIT 1}x"]),
    ("ide_output_screen", ["--ide", "--ppm", "{tmp}/screen.ppm", "--keys",
                           "screen 13: line (0,0)-(319,199),14,bf: circle (160,100),80,1{ENTER}{F5}"]),
    ("ide_runtime_error_dialog", ["--ide", "--text", "--keys", "x = 1{ENTER}y = x / 0{ENTER}print y{ENTER}{F5}"]),
    ("ide_runtime_error", ["--ide", "--text", "--keys",
                           "x = 1{ENTER}y = x / 0{ENTER}print y{ENTER}{F5}{WAIT 1}{ENTER}"]),
    ("ide_syntax_error", ["--ide", "--text", "--keys", "for i = 1 to{ENTER}"]),
    ("ide_menu", ["--ide", "--text", "--keys", "{ALT}{RIGHT}{RIGHT}{RIGHT}{RIGHT}{DOWN}"]),
    ("ide_make_exe", "idemake"),
    ("ide_open_sample", ["--ide", "--text", sample("snake.bas")]),
    ("ide_subs_and_immediate", ["--ide", "--text", "--keys", "{F6}print 6*7{ENTER}{WAIT 1}", test("procs.bas")]),
    ("check_lines", "lines"),
]

CHECK_LINES = [
    'print "hello";x',
    "for i=1 to 10 step 2",
    "if a then b=1 else b=2",
    "for i = 1 to",
    "x = (1 + 2",
    'open "f" for output as #1',
    "line (0,0)-(10,10),4,bf",
    "select case x",
    "print using \"##.##\"; y",
    "goto",
    "x = 5 +",
    "dim a(10) as integer, b$",
    "call absolute(0)",
    'mid$(a$, 2) = "x"',
    "next i, j",
    "loop until done",
    "x = 1 : : y = 2",
    "? 1",
    "if x then ?\"y\" else ? 2",
    "line (0,0)-(5,5),,b: print a,bf",
    "bf = b + 1",
    "x = 32768%",
]


def run(qbhost, args, tmp):
    args = [a.replace("{tmp}", tmp) for a in args]
    r = subprocess.run([qbhost] + args, cwd=tmp, capture_output=True, timeout=120)
    out = r.stdout.decode("latin-1").replace(tmp, "{tmp}")
    for a in args:
        if a.endswith(".ppm") and os.path.exists(a):
            with open(a, "rb") as f:
                data = f.read()
            header = b" ".join(data.split(b"\n", 3)[:3]).decode()
            out += "@ppm %s sha1=%s\n" % (header, hashlib.sha1(data).hexdigest())
    return out


def run_make(qbhost, tmp):
    prog = test("procs.bas")
    stub = os.path.join(tmp, "STUB.EXE")
    with open(stub, "wb") as f:
        f.write(b"MZ" + bytes(range(256)) * 16)
    exe = os.path.join(tmp, "PROCS.EXE")
    out = run(qbhost, ["--make", exe, "--stub", stub, prog], tmp)
    direct = run(qbhost, [prog], tmp)
    packed = run(qbhost, ["--run-exe", exe], tmp)
    size = os.path.getsize(exe)
    out += "stub %d bytes, exe %d bytes, starts with stub: %s\n" % (
        os.path.getsize(stub), size, open(exe, "rb").read(os.path.getsize(stub)) == open(stub, "rb").read())
    out += "packed output identical to interpreted output: %s\n" % (packed == direct)
    out += packed
    # a program image with a damaged trailer is refused
    bad = os.path.join(tmp, "BAD.EXE")
    data = bytearray(open(exe, "rb").read())
    data[-1] ^= 0xFF
    open(bad, "wb").write(data)
    out += run(qbhost, ["--run-exe", bad], tmp)
    return out


def run_ide_make(qbhost, tmp):
    """File / Make EXE... in the editor: replace the suggested name and build."""
    stub = os.path.join(tmp, "STUB.EXE")
    with open(stub, "wb") as f:
        f.write(b"MZ" + bytes(range(256)) * 16)
    keys = "{A-F}m{END}" + "{BS}" * 20 + "made.exe{ENTER}"
    out = run(qbhost, ["--ide", "--text", "--stub", stub, "--keys", keys, test("procs.bas")], tmp)
    made = os.path.join(tmp, "made.exe")
    out += "made.exe exists: %s\n" % os.path.exists(made)
    if os.path.exists(made):
        out += run(qbhost, ["--run-exe", made], tmp)
    return out


def run_lines(qbhost, tmp):
    out = ""
    for line in CHECK_LINES:
        out += "> %s\n%s" % (line, run(qbhost, ["--check-line", line], tmp))
    return out


def main():
    update = "--update" in sys.argv
    names = [a for a in sys.argv[1:] if not a.startswith("--")]
    work = tempfile.mkdtemp(prefix="qbtests-")
    qbhost = os.path.join(work, "qbhost")
    build(qbhost)
    os.makedirs(EXPECTED, exist_ok=True)
    failed = []
    count = 0
    for name, args in CASES:
        if names and not any(n in name for n in names):
            continue
        count += 1
        tmp = os.path.join(work, name)
        os.makedirs(tmp)
        if args == "make":
            out = run_make(qbhost, tmp)
        elif args == "idemake":
            out = run_ide_make(qbhost, tmp)
        elif args == "lines":
            out = run_lines(qbhost, tmp)
        else:
            out = run(qbhost, args, tmp)
        path = os.path.join(EXPECTED, name + ".txt")
        if update:
            with open(path, "w", newline="") as f:
                f.write(out)
            print("updated  %s" % name)
            continue
        want = open(path, newline="").read() if os.path.exists(path) else None
        if want == out:
            print("ok       %s" % name)
        else:
            failed.append(name)
            print("FAILED   %s" % name)
            got = os.path.join(work, name + ".got")
            with open(got, "w", newline="") as f:
                f.write(out)
            print("         diff %s %s" % (path, got))
    if not update:
        print("%d of %d passed" % (count - len(failed), count))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

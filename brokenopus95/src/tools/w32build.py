#!/usr/bin/env python3
"""Build the Infinity 95 Win32 side: the rtl static library, every system DLL
(with its import library) and every application, using the MinGW compiler
and linker only as a compiler and linker: no MinGW runtime, startup code or
import library is linked. Import libraries are generated from our own export
lists.

    w32build.py [--out build/w32] [--root build/root] [targets...]
"""
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CC = "i686-w64-mingw32-gcc"
AR = "i686-w64-mingw32-ar"
DLLTOOL = "i686-w64-mingw32-dlltool"
NM = "i686-w64-mingw32-nm"
OBJDUMP = "i686-w64-mingw32-objdump"
WINDRES = "i686-w64-mingw32-windres"

CFLAGS = [
    "-O2", "-march=i686", "-ffreestanding", "-fno-stack-protector", "-mno-stack-arg-probe",
    "-fno-asynchronous-unwind-tables", "-fno-exceptions", "-fno-builtin", "-fno-omit-frame-pointer",
    "-fno-strict-aliasing", "-Wall", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-unused-function",
    "-Wno-missing-braces", "-Wno-pointer-sign", "-Wno-unused-variable", "-Wno-unused-but-set-variable",
    "-DDECLSPEC_IMPORT=", "-D_WIN32_WINNT=0x0400", "-DWINVER=0x0400", "-D_WIN32_IE=0x0300",
    "-DNOMINMAX", "-D__MSVCRT__",
    "-I" + os.path.join(ROOT, "include"), "-I" + os.path.join(ROOT, "win32", "include"),
]

# name, directory, base, shared, imports, install dir
DLLS = [
    ("KERNEL32.DLL", "kernel32", 0xBF800000, True, []),
    ("NTDLL.DLL", "ntdll", 0x77F00000, False, ["kernel32"]),
    ("GDI32.DLL", "gdi32", 0xBF000000, True, ["kernel32"]),
    ("USER32.DLL", "user32", 0xBF400000, True, ["kernel32", "gdi32"]),
    ("ADVAPI32.DLL", "advapi32", 0x77E00000, False, ["kernel32"]),
    ("MSVCRT.DLL", "msvcrt", 0x78000000, False, ["kernel32"]),
    ("WINMM.DLL", "winmm", 0x76000000, False, ["kernel32", "user32", "advapi32"]),
    ("COMCTL32.DLL", "comctl32", 0x75000000, False, ["kernel32", "user32", "gdi32"]),
    ("COMDLG32.DLL", "comdlg32", 0x74800000, False, ["kernel32", "user32", "gdi32", "comctl32"]),
    ("SHELL32.DLL", "shell32", 0x74000000, False, ["kernel32", "user32", "gdi32"]),  # ADVAPI32/COMCTL32 late-bound
    ("WSOCK32.DLL", "wsock32", 0x73000000, False, ["kernel32"]),
    ("WS2_32.DLL", "ws2_32", 0x72800000, False, ["kernel32", "wsock32"]),
    ("VERSION.DLL", "version", 0x72000000, False, ["kernel32"]),
    ("DDRAW.DLL", "ddraw", 0x71000000, False, ["kernel32", "user32", "gdi32"]),
    ("DSOUND.DLL", "dsound", 0x70800000, False, ["kernel32", "winmm"]),
    ("OLE32.DLL", "ole32", 0x70000000, False, ["kernel32", "user32", "gdi32"]),  # ADVAPI32 late-bound
    ("OLEAUT32.DLL", "oleaut32", 0x6F800000, False, ["kernel32", "user32", "gdi32", "ole32"]),
    ("WING32.DLL", "wing32", 0x6F000000, False, ["kernel32", "gdi32"]),
    ("LZ32.DLL", "lz32", 0x6E800000, False, ["kernel32"]),
    ("MPR.DLL", "mpr", 0x6E000000, False, ["kernel32"]),
    ("WINSPOOL.DRV", "winspool", 0x6D800000, False, ["kernel32"]),
    ("MSACM32.DLL", "msacm32", 0x6D000000, False, ["kernel32"]),
    ("IMM32.DLL", "imm32", 0x6C800000, False, ["kernel32"]),
    ("WININET.DLL", "wininet", 0x6C000000, False, ["kernel32", "wsock32"]),
    ("CRTDLL.DLL", "crtdll", 0x6B800000, False, ["kernel32", "msvcrt"]),
    ("DINPUT.DLL", "dinput", 0x6B000000, False, ["kernel32", "user32"]),
    ("D3DIM.DLL", "d3dim", 0x6A800000, False, ["kernel32"]),
    ("D3DRM.DLL", "d3drm", 0x6A400000, False, ["kernel32"]),
    ("DPLAYX.DLL", "dplayx", 0x6A000000, False, ["kernel32"]),
    ("DSETUP.DLL", "dsetup", 0x69C00000, False, ["kernel32"]),
    ("SHLWAPI.DLL", "shlwapi", 0x69000000, False, ["kernel32", "user32"]),  # ADVAPI32 late-bound
    ("CTL3D32.DLL", "ctl3d32", 0x68800000, False, ["kernel32", "user32"]),
    ("URLMON.DLL", "urlmon", 0x69800000, False, ["kernel32", "ole32"]),
    ("INFIMG.DLL", "infimg", 0x68000000, False, ["kernel32", "user32", "gdi32"]),
    # video: compression manager / DrawDib / MCIWnd, AVI files, and the two MCI video drivers
    ("MSVFW32.DLL", "msvfw32", 0x67800000, False, ["kernel32", "user32", "gdi32", "advapi32", "winmm"]),
    ("AVIFIL32.DLL", "avifil32", 0x69400000, False, ["kernel32", "user32", "msvfw32"]),
    ("MCIAVI.DRV", "mciavi", 0x67400000, False, ["kernel32", "user32", "gdi32", "winmm", "msvfw32", "avifil32"]),
    ("MCIMPEG.DRV", "mcimpeg", 0x68C00000, False, ["kernel32", "user32", "gdi32", "winmm"]),
]


def run(cmd, quiet=False):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        print(" ".join(cmd))
        print(r.stdout)
        sys.exit(1)
    out = r.stdout.strip()
    if out and not quiet:
        # show compiler warnings
        print(out)
    return r.stdout


def newer(target, sources):
    if not os.path.exists(target):
        return True
    t = os.path.getmtime(target)
    return any(os.path.getmtime(s) > t for s in sources if os.path.exists(s))


INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
_includes = {}


def local_includes(src):
    """Files pulled in with #include "..." (recursively, relative to the
    including file), so a unit that includes sources from another directory
    is rebuilt when they change."""
    found, todo = set(), [src]
    while todo:
        f = todo.pop()
        if f not in _includes:
            try:
                text = open(f, errors="replace").read()
            except OSError:
                text = ""
            base = os.path.dirname(f)
            _includes[f] = [os.path.normpath(os.path.join(base, n)) for n in INCLUDE_RE.findall(text)]
        for n in _includes[f]:
            if n not in found and os.path.exists(n):
                found.add(n)
                todo.append(n)
    return sorted(found)


HEADERS = []



def compile_dir(srcdir, objdir, extra=()):
    os.makedirs(objdir, exist_ok=True)
    objs = []
    hdrs = HEADERS + glob.glob(os.path.join(srcdir, "*.h"))
    exclude = set(x.strip() for x in os.environ.get("W32_EXCLUDE", "").split(",") if x.strip())
    for src in sorted(glob.glob(os.path.join(srcdir, "*.c"))):
        if os.path.basename(src) in exclude:
            continue
        obj = os.path.join(objdir, os.path.basename(src)[:-2] + ".o")
        if newer(obj, [src] + hdrs + sorted(local_includes(src))):
            run([CC] + CFLAGS + list(extra) + ["-I" + srcdir, "-c", src, "-o", obj])
        objs.append(obj)
    for src in sorted(glob.glob(os.path.join(srcdir, "*.S"))):
        obj = os.path.join(objdir, os.path.basename(src)[:-2] + "_S.o")
        if newer(obj, [src]):
            run([CC] + CFLAGS + ["-c", src, "-o", obj])
        objs.append(obj)
    for rc in sorted(glob.glob(os.path.join(srcdir, "*.rc"))):
        obj = os.path.join(objdir, os.path.basename(rc)[:-3] + "_rc.o")
        deps = [rc] + glob.glob(os.path.join(srcdir, "*.ico")) + glob.glob(os.path.join(srcdir, "*.bmp")) + \
            glob.glob(os.path.join(srcdir, "*.cur")) + hdrs
        if newer(obj, deps):
            run([WINDRES, "-I" + srcdir, "-I" + os.path.join(ROOT, "win32", "include"), "-O", "coff", rc, obj])
        objs.append(obj)
    return objs


AUTO_RE = re.compile(r"^(?!static)[A-Za-z_][\w \*]*\b(?:WINAPI|APIENTRY|CALLBACK|__stdcall)\s+(\w+)\s*\(")
AUTO_C_RE = re.compile(r"^(?!static)(?:EXPORT)\s+[\w \*]*?\b(\w+)\s*\(")


def auto_exports(srcdir):
    names = []
    exclude = set(x.strip() for x in os.environ.get("W32_EXCLUDE", "").split(",") if x.strip())
    for src in sorted(glob.glob(os.path.join(srcdir, "*.c"))):
        if os.path.basename(src) in exclude:
            continue
        lines = open(src, encoding="latin-1").read().split("\n")
        for i, line in enumerate(lines):
            m = AUTO_RE.match(line) or AUTO_C_RE.match(line)
            if not m:
                continue
            # a definition, not a prototype: the declaration does not end with ';'
            j = i
            decl = line
            start = decl.index("(", m.end(1))
            depth, k, close = 0, start, -1
            while True:
                while k < len(decl):
                    if decl[k] == "(":
                        depth += 1
                    elif decl[k] == ")":
                        depth -= 1
                        if depth == 0:
                            close = k
                            break
                    k += 1
                if close >= 0 or j + 1 >= len(lines):
                    break
                j += 1
                decl += " " + lines[j]
            rest = decl[close + 1:] if close >= 0 else ""
            while not rest.strip() and j + 1 < len(lines):
                j += 1
                rest += lines[j]
            if rest.strip().startswith(";"):
                continue
            n = m.group(1)
            if n.endswith("_impl") or n.startswith("k32_"):
                continue
            names.append(n)
    return names


def read_exports(path):
    """export list: one per line. 'Name', 'Name DATA', 'Name=Target', '@12 Name', '; comment',
    '@auto' (every WINAPI function defined in the DLL's sources)"""
    out = []
    seen = set()
    for line in open(path):
        if line.strip() == "@auto":
            for n in auto_exports(os.path.dirname(path)):
                if n not in seen:
                    seen.add(n)
                    out.append((n, None, False, None, False))
            continue
        line = line.split(";")[0].strip()
        if not line:
            continue
        ordinal = None
        if line.startswith("@"):
            o, line = line.split(None, 1)
            ordinal = int(o[1:])
        data = line.endswith(" DATA")
        if data:
            line = line[:-5].strip()
        noname = False
        if line.endswith(" NONAME"):
            noname = True
            line = line[:-7].strip()
        fwd = None
        if "=" in line:
            line, fwd = [x.strip() for x in line.split("=", 1)]
        if line in seen:
            continue
        seen.add(line)
        out.append((line, fwd, data, ordinal, noname))
    return out


def decorated_def(dllname, exports, objs, defpath, for_implib):
    syms = {}
    text = run([NM, "-g", "--defined-only"] + objs, quiet=True)
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        name = parts[2]
        wm = re.match(r"^\.weak\.(.*?)\.[^.]*$", name)
        if wm:
            name = wm.group(1)
        if name.startswith("_"):
            base = name[1:]
        else:
            base = name
        m = re.match(r"^(.*)@(\d+)$", base)
        if m:
            syms.setdefault(m.group(1), base)
        else:
            syms.setdefault(base, base)
    missing = []
    with open(defpath, "w") as f:
        f.write("LIBRARY %s\nEXPORTS\n" % dllname)
        for name, fwd, data, ordinal, noname in exports:
            ordtxt = (" @%d" % ordinal) if ordinal else ""
            if noname:
                ordtxt += " NONAME"
            if fwd and "." not in fwd:
                # internal alias to another function of this DLL
                target = syms.get(fwd)
                if target is None:
                    missing.append(fwd)
                    continue
                if for_implib:
                    f.write("  %s%s\n" % (name, ordtxt))
                else:
                    f.write("  %s=%s%s\n" % (name, target, ordtxt))
                continue
            if fwd:
                if for_implib:
                    f.write("  %s%s\n" % (name, ordtxt))
                else:
                    f.write("  %s=%s%s\n" % (name, fwd, ordtxt))
                continue
            dec = syms.get(name)
            if dec is None:
                missing.append(name)
                continue
            if for_implib:
                f.write("  %s%s%s\n" % (dec, ordtxt, " DATA" if data else ""))
            else:
                f.write("  %s%s%s\n" % (dec if dec != name else name, ordtxt, " DATA" if data else ""))
    if missing:
        print("%s: exported but not defined: %s" % (dllname, " ".join(missing[:40])))
        sys.exit(1)


def build_rtl(out):
    objs = compile_dir(os.path.join(ROOT, "win32", "rtl"), os.path.join(out, "obj", "rtl"))
    lib = os.path.join(out, "lib", "librtl.a")
    os.makedirs(os.path.dirname(lib), exist_ok=True)
    if newer(lib, objs):
        if os.path.exists(lib):
            os.remove(lib)
        run([AR, "rcs", lib] + objs)
    objs = compile_dir(os.path.join(ROOT, "win32", "crt"), os.path.join(out, "obj", "crt"))
    lib2 = os.path.join(out, "lib", "libcrt.a")
    if newer(lib2, objs):
        if os.path.exists(lib2):
            os.remove(lib2)
        run([AR, "rcs", lib2] + objs)


def build_dll(out, root, name, d, base, shared, imports):
    srcdir = os.path.join(ROOT, "win32", d)
    if not os.path.isdir(srcdir):
        return False
    objs = compile_dir(srcdir, os.path.join(out, "obj", d), ["-D_%s_" % d.upper()] if d not in ("wininet",) else [])
    exports = read_exports(os.path.join(srcdir, d + ".exports"))
    dll = os.path.join(out, "bin", name)
    implib = os.path.join(out, "lib", "lib%s.a" % d)
    os.makedirs(os.path.dirname(dll), exist_ok=True)
    # an import library that is not built yet (a DLL still being written) is left out;
    # a DLL that needs one of its functions fails to link and says so
    libs = [os.path.join(out, "lib", "lib%s.a" % i) for i in imports]
    libs = [l for l in libs if os.path.exists(l)]
    deps = objs + libs + [os.path.join(srcdir, d + ".exports"), os.path.join(out, "lib", "librtl.a"),
                          os.path.abspath(__file__)]
    if newer(dll, deps) or newer(implib, deps):
        ldef = os.path.join(out, "obj", d, d + ".link.def")
        idef = os.path.join(out, "obj", d, d + ".imp.def")
        decorated_def(name, exports, objs, ldef, False)
        decorated_def(name, exports, objs, idef, True)
        run([CC, "-shared", "-nostdlib", "-o", dll] + objs + [ldef] + libs +
            [os.path.join(out, "lib", "librtl.a"),
             "-Wl,--image-base=0x%08x" % base, "-Wl,--entry=_DllMain@12", "-Wl,--enable-stdcall-fixup",
             "-Wl,--kill-at", "-Wl,--subsystem,windows", "-Wl,--disable-runtime-pseudo-reloc",
             "-Wl,--no-insert-timestamp", "-Wl,--file-alignment=512", "-Wl,--section-alignment=4096",
             "-Wl,--major-os-version=4", "-Wl,--major-subsystem-version=4"])
        run([DLLTOOL, "-d", idef, "-l", implib, "-k", "--dllname", name])
    if shared:
        # system DLLs in the shared arena must not keep per-process state in globals
        check_shared_data(dll, name)
    dest = os.path.join(root, "INFINITY", "SYSTEM")
    os.makedirs(dest, exist_ok=True)
    copy(dll, os.path.join(dest, name))
    return True


ALLOWED_SHARED_DATA = {"KERNEL32.DLL": 64 * 1024}


def check_shared_data(dll, name):
    limit = ALLOWED_SHARED_DATA.get(name)
    if limit is None:
        return
    txt = run([OBJDUMP, "-h", dll], quiet=True)
    size = 0
    for line in txt.splitlines():
        p = line.split()
        if len(p) > 3 and p[1] in (".data", ".bss"):
            size += int(p[2], 16)
    if size > limit:
        print("%s: %d bytes of writable data in a shared DLL (limit %d)" % (name, size, limit))
        sys.exit(1)


def copy(src, dst):
    with open(src, "rb") as a, open(dst, "wb") as b:
        b.write(a.read())


# applications: name, dir, subsystem, imports, install path
APPS = []


def load_apps():
    for d in sorted(os.listdir(os.path.join(ROOT, "apps"))):
        man = os.path.join(ROOT, "apps", d, "app.txt")
        if not os.path.exists(man):
            continue
        info = {"imports": "kernel32", "subsystem": "windows", "install": "INFINITY", "name": d.upper() + ".EXE"}
        for line in open(man):
            line = line.split("#")[0].strip()
            if "=" in line:
                k, v = [x.strip() for x in line.split("=", 1)]
                info[k] = v
        APPS.append((d, info))


def build_app(out, root, d, info):
    srcdir = os.path.join(ROOT, "apps", d)
    objs = compile_dir(srcdir, os.path.join(out, "obj", "app_" + d))
    exe = os.path.join(out, "bin", info["name"])
    libs = [os.path.join(out, "lib", "lib%s.a" % i) for i in info["imports"].split()]
    missing = [i for i, l in zip(info["imports"].split(), libs) if not os.path.exists(l)]
    if missing:
        # a DLL still being written (e.g. USER32): build the app once it exists
        print("%s: skipped until %s is built" % (info["name"], ", ".join(m.upper() + ".DLL" for m in missing)))
        return
    crt = os.path.join(out, "lib", "libcrt.a")
    rtl = os.path.join(out, "lib", "librtl.a")
    if newer(exe, objs + libs + [crt, rtl, os.path.join(srcdir, "app.txt")]):
        entry = "_WinMainCRTStartup" if info["subsystem"] == "windows" else "_mainCRTStartup"
        run([CC, "-nostdlib", "-o", exe] + objs + [crt] + libs + [rtl, crt] +
            ["-Wl,--entry=" + entry, "-Wl,--subsystem," + info["subsystem"], "-Wl,--enable-stdcall-fixup",
             "-Wl,--disable-runtime-pseudo-reloc", "-Wl,--no-insert-timestamp", "-Wl,--dynamicbase",
             "-Wl,--major-os-version=4", "-Wl,--major-subsystem-version=4", "-Wl,--image-base=0x00400000"])
    for inst in info["install"].split():
        dest = os.path.join(root, *inst.split("\\"))
        os.makedirs(dest, exist_ok=True)
        copy(exe, os.path.join(dest, info["name"]))
    # "data = <folder in the app dir> <install dir>": ship a folder of data files
    # next to the program (e.g. the shell's skins)
    if info.get("data"):
        parts = info["data"].split()
        for i in range(0, len(parts) - 1, 2):
            src_root = os.path.join(srcdir, parts[i])
            dst_root = os.path.join(root, *parts[i + 1].split("\\"))
            for dirpath, dirnames, filenames in os.walk(src_root):
                rel = os.path.relpath(dirpath, src_root)
                ddir = dst_root if rel == "." else os.path.join(dst_root, rel)
                os.makedirs(ddir, exist_ok=True)
                for fn in filenames:
                    copy(os.path.join(dirpath, fn), os.path.join(ddir, fn))
    # data files shipped with the application:
    #   files = <glob relative to the app directory> <install dir> [; ...]
    for spec in info.get("files", "").split(";"):
        parts = spec.split()
        if len(parts) != 2:
            continue
        dest = os.path.join(root, *parts[1].split("\\"))
        os.makedirs(dest, exist_ok=True)
        for f in sorted(glob.glob(os.path.join(srcdir, parts[0]))):
            copy(f, os.path.join(dest, os.path.basename(f).upper()))


def main():
    out = os.path.join(ROOT, "build", "w32")
    root = os.path.join(ROOT, "build", "root")
    args = sys.argv[1:]
    if "--out" in args:
        out = args[args.index("--out") + 1]
    if "--root" in args:
        root = args[args.index("--root") + 1]
    HEADERS.extend(glob.glob(os.path.join(ROOT, "win32", "include", "*.h")) +
                   glob.glob(os.path.join(ROOT, "include", "*.h")))
    build_rtl(out)
    for name, d, base, shared, imports in DLLS:
        build_dll(out, root, name, d, base, shared, imports)
    load_apps()
    for d, info in APPS:
        build_app(out, root, d, info)


if __name__ == "__main__":
    main()

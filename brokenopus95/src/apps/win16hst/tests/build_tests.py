#!/usr/bin/env python3
"""Assemble the Win16 test programs and wrap each in an NE executable.

Run from anywhere; outputs land in the given directory (default: the build
root's INFINITY\\SYSTEM so `make image` picks them up, or a directory named
on the command line). Each program's imports become relocations by scanning
its assembled code for sentinel dwords 0xE1E2xxxx, where xxxx indexes the
IMPORTS list of that program.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nebuild as neb

# ordinals of the built-in APIs the tests call
K = dict(GetVersion=3, GetModuleHandle=47, lclose=81, lread=82, lcreat=83, lopen=85, lwrite=86, InitTask=91, DOS3Call=102)
U = dict(MessageBox=1, InitApp=5, PostQuitMessage=6, SetTimer=10, KillTimer=12, SetWindowText=37, BeginPaint=39,
         EndPaint=40, ShowWindow=42, RegisterClass=57, DrawText=85, EndDialog=88, GetDlgItem=91, DefWindowProc=107,
         GetMessage=108, TranslateMessage=113, DispatchMessage=114, UpdateWindow=124, SetWindowLong=136, LoadCursor=173,
         DialogBoxParam=239, CreateWindowEx=452, InvalidateRect=125, LoadIcon=174)
G = dict(SetBkMode=2, Ellipse=24, Rectangle=27, TextOut=33, SelectObject=45, CreatePen=61, CreateSolidBrush=66,
         GetStockObject=87)


def wrap(name, asm, imports, dgroup_size=0x2000, resources=None, extra_data=None):
    """imports: list of (ASMNAME, module, ordinal). Each ASMNAME becomes a
    nasm define equal to its import index; the asm emits `dd 0xE1E20000+NAME`
    at each call site."""
    defines = {nm: str(i) for i, (nm, _m, _o) in enumerate(imports)}
    code = bytearray(neb.assemble(os.path.join(HERE, asm), defines))
    ne = neb.NE(name)
    ne.imports = [m for (_n, m, _o) in imports]
    relocs = []
    for idx, (_nm, mod, ordn) in enumerate(imports):
        sentinel = struct.pack("<I", 0xE1E20000 | idx)
        pos = 0
        found = False
        while True:
            j = code.find(sentinel, pos)
            if j < 0:
                break
            found = True
            code[j:j + 4] = b"\xff\xff\xff\xff"
            relocs.append((neb.RT_FARPTR, j, ("ordinal", mod, ordn)))
            pos = j + 4
        if not found:
            sys.stderr.write("%s: import %s.%d (%s) never referenced\n" % (name, mod, ordn, _nm))
    codeseg = neb.Seg(bytes(code), is_code=True, relocs=relocs)
    ne.add_seg(codeseg)
    data = bytes(extra_data or b"")
    dataseg = neb.Seg(data, is_code=False, minalloc=dgroup_size)
    ne.dgroup = ne.add_seg(dataseg)
    ne.cs = 1
    ne.ip = 0
    ne.ss = ne.dgroup
    ne.sp = 0
    ne.stack = 0x2000
    ne.heap = 0x1000
    for (t, i, d) in (resources or []):
        ne.add_resource(t, i, d)
    return ne

def build_all(outdir):
    os.makedirs(outdir, exist_ok=True)
    made = []

    # 1. hello world
    ne = wrap("HELLO", "hello.asm", [("MESSAGEBOX", "USER", U["MessageBox"])])
    ne.build(os.path.join(outdir, "HELLO.EXE"))
    made.append("HELLO.EXE")

    # 2. window with painting and a menu
    imp = [("REGISTERCLASS", "USER", U["RegisterClass"]), ("CREATEWINDOWEX", "USER", U["CreateWindowEx"]),
           ("SHOWWINDOW", "USER", U["ShowWindow"]), ("UPDATEWINDOW", "USER", U["UpdateWindow"]),
           ("GETMESSAGE", "USER", U["GetMessage"]), ("TRANSLATEMESSAGE", "USER", U["TranslateMessage"]),
           ("DISPATCHMESSAGE", "USER", U["DispatchMessage"]), ("DEFWINDOWPROC", "USER", U["DefWindowProc"]),
           ("POSTQUITMESSAGE", "USER", U["PostQuitMessage"]), ("BEGINPAINT", "USER", U["BeginPaint"]),
           ("ENDPAINT", "USER", U["EndPaint"]), ("LOADCURSOR", "USER", U["LoadCursor"]),
           ("TEXTOUT", "GDI", G["TextOut"]), ("RECTANGLE", "GDI", G["Rectangle"]),
           ("ELLIPSE", "GDI", G["Ellipse"]), ]
    menu = neb.menu([(0, "&Test", [(0, "&Hello", 100), (0, "E&xit", 101)])])
    ne = wrap("WINTEST", "wintest.asm", imp, resources=[(4, 1, menu)])
    ne.build(os.path.join(outdir, "WINTEST.EXE"))
    made.append("WINTEST.EXE")

    # 3. file I/O
    imp = [("MESSAGEBOX", "USER", U["MessageBox"]), ("LCREAT", "KERNEL", K["lcreat"]),
           ("LWRITE", "KERNEL", K["lwrite"]), ("LCLOSE", "KERNEL", K["lclose"]),
           ("LOPEN", "KERNEL", K["lopen"]), ("LREAD", "KERNEL", K["lread"])]
    ne = wrap("FILETEST", "filetest.asm", imp)
    ne.build(os.path.join(outdir, "FILETEST.EXE"))
    made.append("FILETEST.EXE")

    # 4. a DLL and a program importing from it
    dll = neb.NE("TESTDLL", is_dll=True)
    dcode = bytearray(neb.assemble(os.path.join(HERE, "testdll.asm")))
    dll.add_seg(neb.Seg(bytes(dcode), is_code=True))
    dll.dgroup = dll.add_seg(neb.Seg(b"", is_code=False, minalloc=0x1000))
    dll.cs = 1
    dll.ip = 0
    add_off = _dll_add_off(dcode)
    dll.entries = [(1, 0, True), (1, add_off, True)]
    dll.resident = [("ADD", 2)]
    dll.heap = 0
    dll.build(os.path.join(outdir, "TESTDLL.DLL"))
    made.append("TESTDLL.DLL")

    imp = [("MESSAGEBOX", "USER", U["MessageBox"]), ("WSPRINTF", "USER", 420), ("DLLADD", "TESTDLL", 2)]
    ne = wrap("DLLTEST", "dlltest.asm", imp)
    ne.build(os.path.join(outdir, "DLLTEST.EXE"))
    made.append("DLLTEST.EXE")

    # 5. timer animation
    imp = [("REGISTERCLASS", "USER", U["RegisterClass"]), ("CREATEWINDOWEX", "USER", U["CreateWindowEx"]),
           ("SHOWWINDOW", "USER", U["ShowWindow"]), ("UPDATEWINDOW", "USER", U["UpdateWindow"]),
           ("GETMESSAGE", "USER", U["GetMessage"]), ("TRANSLATEMESSAGE", "USER", U["TranslateMessage"]),
           ("DISPATCHMESSAGE", "USER", U["DispatchMessage"]), ("DEFWINDOWPROC", "USER", U["DefWindowProc"]),
           ("POSTQUITMESSAGE", "USER", U["PostQuitMessage"]), ("BEGINPAINT", "USER", U["BeginPaint"]),
           ("ENDPAINT", "USER", U["EndPaint"]), ("SETTIMER", "USER", U["SetTimer"]),
           ("KILLTIMER", "USER", U["KillTimer"]), ("INVALIDATERECT", "USER", U["InvalidateRect"]),
           ("LOADCURSOR", "USER", U["LoadCursor"]), ("ELLIPSE", "GDI", G["Ellipse"]),
           ("SELECTOBJECT", "GDI", G["SelectObject"]), ("CREATESOLIDBRUSH", "GDI", G["CreateSolidBrush"])]
    ne = wrap("TIMERTST", "timertest.asm", imp)
    ne.build(os.path.join(outdir, "TIMERTST.EXE"))
    made.append("TIMERTST.EXE")
    # 6. a dialog from a resource
    dlg = neb.dialog("Win16 dialog", 0x80C800C0, 20, 20, 180, 76, [
        dict(cls_ord=2, text="Type something:", id=0xFFFF, style=0x50000000, x=8, y=8, cx=160, cy=10),
        dict(cls_ord=1, text="", id=101, style=0x50810080, x=8, y=22, cx=164, cy=13),
        dict(cls_ord=0, text="OK", id=1, style=0x50010001, x=36, y=50, cx=50, cy=14),
        dict(cls_ord=0, text="Cancel", id=2, style=0x50010000, x=94, y=50, cx=50, cy=14),
    ], font=(8, "MS Sans Serif"))
    imp = [("DIALOGBOXPARAM", "USER", U["DialogBoxParam"]), ("MESSAGEBOX", "USER", U["MessageBox"]),
           ("SETDLGITEMTEXT", "USER", 92), ("ENDDIALOG", "USER", U["EndDialog"])]
    ne = wrap("DLGTEST", "dlgtest.asm", imp, resources=[(5, 1, dlg)])
    ne.build(os.path.join(outdir, "DLGTEST.EXE"))
    made.append("DLGTEST.EXE")

    # 7. a deliberate general protection fault
    ne = wrap("GPFTEST", "gpftest.asm", [])
    ne.build(os.path.join(outdir, "GPFTEST.EXE"))
    made.append("GPFTEST.EXE")

    # 8. a game's paths: identity palette, WinG, huge memory, MMSYSTEM MIDI, MCI sequencer and AVI
    k = dict(OutputDebugString=115, GetModuleHandle=47, GetProcAddress=50, GlobalAlloc=15, GlobalReAlloc=16,
             GlobalFree=17, GlobalLock=18, GlobalUnlock=19, GlobalSize=20)
    u = dict(GetDC=66, ReleaseDC=68, LoadCursor=173, RegisterClass=57, CreateWindowEx=452, ShowWindow=42,
             UpdateWindow=124, SetWindowText=37, GetMessage=108, PeekMessage=109, TranslateMessage=113,
             DispatchMessage=114, DefWindowProc=107, PostQuitMessage=6, BeginPaint=39, EndPaint=40, DestroyWindow=53,
             wsprintf=420, SelectPalette=282, RealizePalette=283)
    g = dict(GetDeviceCaps=80, GetSystemPaletteEntries=375, CreatePalette=360, SelectObject=45, DeleteObject=69,
             DeleteDC=68)
    w = dict(WinGRecommendDIBFormat=1002, WinGCreateDC=1001, WinGCreateBitmap=1003, WinGGetDIBPointer=1004,
             WinGBitBlt=1010, WinGStretchBlt=1009)
    m = dict(midiOutGetNumDevs=201, midiOutGetDevCaps=202, midiOutOpen=204, midiOutClose=205,
             midiOutPrepareHeader=206, midiOutUnprepareHeader=207, midiOutShortMsg=208, midiOutLongMsg=209,
             midiOutReset=210, mciSendCommand=701, mciSendString=702, mciGetErrorString=706, timeGetTime=607)
    imp = []
    for mod, tab in (("KERNEL", k), ("USER", u), ("GDI", g), ("WING", w), ("MMSYSTEM", m)):
        for nm, o in tab.items():
            imp.append((nm.upper(), mod, o))
    ne = wrap("KQ7TEST", "kq7test.asm", imp, dgroup_size=0x1000)
    ne.build(os.path.join(outdir, "KQ7TEST.EXE"))
    made.append("KQ7TEST.EXE")
    write_kq7_mid(os.path.join(outdir, "KQ7.MID"))
    made.append("KQ7.MID")
    return made


def write_kq7_mid(path):
    """A Format 1 MIDI file for KQ7TEST's sequencer steps: a tempo track and two
    note tracks on two channels, A4 0-400 ms then D5 500-900 ms, 1000 ms long."""
    def vlq(v):
        out = [v & 0x7F]
        v >>= 7
        while v:
            out.insert(0, 0x80 | (v & 0x7F))
            v >>= 7
        return bytes(out)

    def track(events, end):
        data, last = b"", 0
        for tick, ev in events:
            data += vlq(tick - last) + ev
            last = tick
        data += vlq(end - last) + b"\xff\x2f\x00"
        return b"MTrk" + struct.pack(">I", len(data)) + data

    t0 = track([(0, b"\xff\x51\x03\x07\xa1\x20")], 192)                    # 500000 us per quarter
    t1 = track([(0, b"\xc0\x4f"), (0, b"\x90\x45\x70"), (77, b"\x80\x45\x40")], 192)
    t2 = track([(0, b"\xc1\x4f"), (96, b"\x91\x4a\x70"), (173, b"\x91\x4a\x00")], 192)   # note-on velocity 0 ends it
    with open(path, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, 1, 3, 96) + t0 + t1 + t2)


def _dll_add_off(code):
    # the DLL's Add entry is marked by a 0x90 0x90 0xEB 0x00 fence before it
    m = code.find(b"\x90\x90\xeb\x00")
    return m + 4 if m >= 0 else 0


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(HERE)),
                                                             "..", "build", "root", "INFINITY", "SYSTEM")
    out = os.path.abspath(out)
    made = build_all(out)
    print("built into %s:" % out)
    for m in made:
        print("  ", m, os.path.getsize(os.path.join(out, m)), "bytes")

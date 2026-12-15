#!/usr/bin/env python3
"""Draw SHELL32's numbered icons (index order as Windows 95 programs expect:
0 document, 1 text document, 2 application, 3 folder, 4 open folder, ...) and
write them as .ICO files plus icons.rc. Every pixel comes from the shapes
below: 4x supersampled vector drawing, 32x32 and 16x16, 32-bit with alpha.

    python3 win32/shell32/mkicons.py        (rewrites icons/*.ico and icons.rc)
"""
import math
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
SS = 4


class Canvas:
    def __init__(self, size):
        self.size = size
        self.n = size * SS
        self.px = [[(0, 0, 0, 0)] * self.n for _ in range(self.n)]

    def _put(self, x, y, c):
        if 0 <= x < self.n and 0 <= y < self.n:
            r, g, b, a = c
            if a >= 255:
                self.px[y][x] = c
                return
            R, G, B, A = self.px[y][x]
            fa = a / 255.0
            na = fa + (A / 255.0) * (1 - fa)
            if na <= 0:
                return
            mix = lambda s, d: int((s * fa + d * (A / 255.0) * (1 - fa)) / na)
            self.px[y][x] = (mix(r, R), mix(g, G), mix(b, B), int(na * 255))

    def poly(self, pts, c):
        """filled polygon, coordinates in 0..32 units"""
        s = self.n / 32.0
        P = [(x * s, y * s) for x, y in pts]
        ys = [p[1] for p in P]
        for y in range(max(0, int(min(ys))), min(self.n, int(max(ys)) + 1)):
            yc = y + 0.5
            xs = []
            for i in range(len(P)):
                x0, y0 = P[i]
                x1, y1 = P[(i + 1) % len(P)]
                if (y0 <= yc < y1) or (y1 <= yc < y0):
                    xs.append(x0 + (yc - y0) * (x1 - x0) / (y1 - y0))
            xs.sort()
            for i in range(0, len(xs) - 1, 2):
                for x in range(max(0, int(math.ceil(xs[i] - 0.5))), min(self.n, int(math.floor(xs[i + 1] - 0.5)) + 1)):
                    self._put(x, y, c)

    def rect(self, x0, y0, x1, y1, c):
        self.poly([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], c)

    def frame(self, x0, y0, x1, y1, c, w=1):
        self.rect(x0, y0, x1, y0 + w, c)
        self.rect(x0, y1 - w, x1, y1, c)
        self.rect(x0, y0, x0 + w, y1, c)
        self.rect(x1 - w, y0, x1, y1, c)

    def ellipse(self, cx, cy, rx, ry, c, seg=48):
        self.poly([(cx + rx * math.cos(2 * math.pi * i / seg), cy + ry * math.sin(2 * math.pi * i / seg))
                   for i in range(seg)], c)

    def ring(self, cx, cy, r, w, c, seg=48):
        for i in range(seg):
            a0, a1 = 2 * math.pi * i / seg, 2 * math.pi * (i + 1) / seg
            self.poly([(cx + r * math.cos(a0), cy + r * math.sin(a0)), (cx + r * math.cos(a1), cy + r * math.sin(a1)),
                       (cx + (r - w) * math.cos(a1), cy + (r - w) * math.sin(a1)),
                       (cx + (r - w) * math.cos(a0), cy + (r - w) * math.sin(a0))], c)

    def line(self, x0, y0, x1, y1, c, w=1.5):
        dx, dy = x1 - x0, y1 - y0
        l = math.hypot(dx, dy) or 1
        nx, ny = -dy / l * w / 2, dx / l * w / 2
        self.poly([(x0 + nx, y0 + ny), (x1 + nx, y1 + ny), (x1 - nx, y1 - ny), (x0 - nx, y0 - ny)], c)

    def pixels(self):
        """downsample to BGRA rows, top to bottom"""
        out = []
        for y in range(self.size):
            row = []
            for x in range(self.size):
                r = g = b = a = 0
                for sy in range(SS):
                    for sx in range(SS):
                        R, G, B, A = self.px[y * SS + sy][x * SS + sx]
                        r += R * A
                        g += G * A
                        b += B * A
                        a += A
                if a:
                    row.append((b // a, g // a, r // a, a // (SS * SS)))
                else:
                    row.append((0, 0, 0, 0))
            out.append(row)
        return out


K = (0, 0, 0, 255)
W = (255, 255, 255, 255)
GR = (128, 128, 128, 255)
LG = (192, 192, 192, 255)
DG = (64, 64, 64, 255)
NAVY = (0, 0, 128, 255)
BLUE = (0, 64, 200, 255)
TEAL = (0, 128, 128, 255)
YEL = (255, 216, 64, 255)
DYEL = (200, 150, 20, 255)
RED = (220, 20, 20, 255)
GRN = (0, 170, 0, 255)


# ------------------------------------------------------------------ building blocks
def page(c, lines=False, x0=7, y0=3, x1=25, y1=29):
    c.poly([(x0, y0), (x1 - 6, y0), (x1, y0 + 6), (x1, y1), (x0, y1)], DG)
    c.poly([(x0 + 1, y0 + 1), (x1 - 6.5, y0 + 1), (x1 - 1, y0 + 6.5), (x1 - 1, y1 - 1), (x0 + 1, y1 - 1)], W)
    c.poly([(x1 - 6, y0), (x1, y0 + 6), (x1 - 6, y0 + 6)], LG)
    if lines:
        for i in range(5):
            y = y0 + 9 + i * 3.2
            if y < y1 - 3:
                c.rect(x0 + 3, y, x1 - 3 - (4 if i == 4 else 0), y + 1.3, BLUE)


def folder(c, open_=False, x=2, y=6, w=28, h=22):
    c.poly([(x, y + 2), (x + 2, y), (x + 10, y), (x + 12, y + 3), (x + w, y + 3), (x + w, y + h), (x, y + h)], DYEL)
    c.rect(x + 1, y + 4, x + w - 1, y + h - 1, YEL)
    if open_:
        c.poly([(x + 5, y + 9), (x + w + 1, y + 9), (x + w - 4, y + h), (x, y + h)], DYEL)
        c.poly([(x + 5.8, y + 10), (x + w - 0.5, y + 10), (x + w - 4.6, y + h - 1), (x + 1.3, y + h - 1)],
               (255, 236, 140, 255))


def window(c, x0=3, y0=5, x1=29, y1=27, title=NAVY):
    c.rect(x0, y0, x1, y1, DG)
    c.rect(x0 + 1, y0 + 1, x1 - 1, y1 - 1, LG)
    c.rect(x0 + 2, y0 + 2, x1 - 2, y0 + 6, title)
    c.rect(x0 + 2, y0 + 7, x1 - 2, y1 - 2, W)


def monitor(c, x0=4, y0=3, x1=28, y1=22, screen=TEAL):
    c.rect(x0, y0, x1, y1, DG)
    c.rect(x0 + 1, y0 + 1, x1 - 1, y1 - 1, LG)
    c.rect(x0 + 3, y0 + 3, x1 - 3, y1 - 4, K)
    c.rect(x0 + 4, y0 + 4, x1 - 4, y1 - 5, screen)
    mx = (x0 + x1) / 2
    c.rect(mx - 3, y1, mx + 3, y1 + 3, GR)
    c.rect(mx - 9, y1 + 3, mx + 9, y1 + 6, LG)
    c.frame(mx - 9, y1 + 3, mx + 9, y1 + 6, DG, 0.8)


def drive(c, y0=11, y1=23, led=GRN):
    c.poly([(3, y0 + 3), (7, y0), (29, y0), (29, y1), (3, y1)], DG)
    c.poly([(4, y0 + 3.5), (7.5, y0 + 1), (28, y0 + 1), (28, y0 + 3.5)], (224, 224, 224, 255))
    c.rect(4, y0 + 4, 28, y1 - 1, LG)
    c.rect(23, y1 - 5, 26, y1 - 3, led)


def small_computer(c, x, y, s=0.5):
    c.rect(x, y, x + 20 * s, y + 15 * s, DG)
    c.rect(x + 2 * s, y + 2 * s, x + 18 * s, y + 12 * s, TEAL)
    c.rect(x + 4 * s, y + 16 * s, x + 16 * s, y + 19 * s, LG)


def shortcut_arrow(c):
    c.rect(1, 20, 12, 31, K)
    c.rect(2, 21, 11, 30, W)
    c.line(4, 28, 7.5, 24.5, K, 2)
    c.poly([(5.5, 22.5), (9.5, 22.5), (9.5, 26.5)], K)


def gear(c, cx, cy, r, col):
    for i in range(8):
        a = i * math.pi / 4
        ca, sa = math.cos(a), math.sin(a)
        pts = []
        for dx, dy in ((-1.6, r - 1), (1.6, r - 1), (1.6, r + 2.5), (-1.6, r + 2.5)):
            pts.append((cx + dx * ca - dy * sa, cy + dx * sa + dy * ca))
        c.poly(pts, col)
    c.ellipse(cx, cy, r, r, col)
    c.ellipse(cx, cy, r * 0.4, r * 0.4, (0, 0, 0, 0) if False else LG)


def question(c, cx, cy, s, col):
    for i in range(12):
        a0 = math.pi * (1.0 - i / 12.0 * 1.35)
        a1 = math.pi * (1.0 - (i + 1) / 12.0 * 1.35)
        c.line(cx + s * math.cos(a0), cy - s * 0.6 - s * math.sin(a0), cx + s * math.cos(a1),
               cy - s * 0.6 - s * math.sin(a1), col, s * 0.55)
    c.line(cx + s * 0.1, cy - s * 0.1, cx, cy + s * 0.7, col, s * 0.55)
    c.ellipse(cx, cy + s * 1.35, s * 0.35, s * 0.35, col)


def basket(c, full=False):
    c.poly([(6, 9), (26, 9), (23, 29), (9, 29)], DG)
    c.poly([(7.2, 10), (24.8, 10), (22.2, 28), (9.8, 28)], LG)
    for i in range(5):
        x = 9 + i * 3.5
        c.line(x, 11, x + (16 - x) * 0.12, 27, GR, 0.8)
    c.rect(5, 7, 27, 10, GR)
    if full:
        c.poly([(8, 7), (13, 2), (17, 6)], W)
        c.poly([(15, 7), (21, 1), (25, 6)], (240, 240, 200, 255))
        c.poly([(11, 8), (16, 4), (20, 8)], (255, 255, 230, 255))


# ------------------------------------------------------------------ the icons
def i_doc(c): page(c)
def i_text(c): page(c, True)
def i_app(c): window(c)
def i_folder(c): folder(c)
def i_folder_open(c): folder(c, True)


def i_floppy525(c):
    c.rect(4, 4, 28, 28, K)
    c.rect(5, 5, 27, 27, DG)
    c.ellipse(16, 16, 4, 4, LG)
    c.ellipse(16, 16, 2, 2, K)
    c.rect(14, 22, 18, 27, LG)
    c.rect(7, 6, 25, 11, W)


def i_floppy35(c):
    c.poly([(4, 3), (26, 3), (28, 5), (28, 29), (4, 29)], NAVY)
    c.rect(9, 3, 23, 12, LG)
    c.rect(18, 4, 21, 11, DG)
    c.rect(8, 16, 24, 29, W)
    for y in (19, 22, 25):
        c.rect(10, y, 22, y + 1, BLUE)


def i_removable(c):
    drive(c)
    c.rect(8, 16, 20, 18, K)


def i_drive(c): drive(c)


def i_netdrive(c):
    drive(c, 6, 18)
    c.rect(15, 18, 17, 26, GRN)
    c.rect(6, 26, 26, 28, GRN)


def i_netdrive_off(c):
    i_netdrive(c)
    c.line(9, 20, 23, 30, RED, 3)
    c.line(23, 20, 9, 30, RED, 3)


def i_cdrom(c):
    drive(c, 17, 28)
    c.ellipse(16, 11, 10, 10, (210, 210, 225, 255))
    c.ring(16, 11, 10, 1, GR)
    c.ellipse(16, 11, 3, 3, W)
    c.ring(16, 11, 3, 0.8, GR)
    c.poly([(10, 5), (14, 8), (12, 10)], (160, 200, 255, 200))


def i_ramdrive(c):
    c.rect(6, 8, 26, 24, (0, 110, 40, 255))
    for i in range(6):
        c.rect(7 + i * 3.2, 24, 9 + i * 3.2, 28, DYEL)
    c.rect(9, 11, 23, 20, K)


def i_network(c):
    c.ellipse(16, 16, 13, 13, (40, 110, 220, 255))
    c.ellipse(11, 12, 5, 4, GRN)
    c.ellipse(20, 20, 6, 4, GRN)
    small_computer(c, 1, 17, 0.6)
    small_computer(c, 18, 2, 0.6)


def i_globe(c):
    c.ellipse(16, 16, 13, 13, (40, 110, 220, 255))
    c.poly([(8, 8), (15, 6), (17, 12), (12, 17), (7, 14)], GRN)
    c.poly([(18, 16), (26, 15), (25, 23), (19, 26)], GRN)
    c.ring(16, 16, 13, 1, NAVY)


def i_computer(c): monitor(c)


def i_printer(c):
    c.rect(9, 3, 23, 14, W)
    c.frame(9, 3, 23, 14, DG, 0.8)
    c.poly([(3, 14), (29, 14), (29, 26), (3, 26)], DG)
    c.rect(4, 15, 28, 25, LG)
    c.rect(8, 19, 24, 21, K)
    c.rect(24, 16, 26, 18, GRN)


def i_nethood(c):
    small_computer(c, 2, 3, 0.7)
    small_computer(c, 16, 14, 0.7)
    c.line(9, 17, 9, 26, GRN, 1.5)
    c.line(9, 26, 23, 26, GRN, 1.5)


def i_workgroup(c):
    small_computer(c, 1, 2, 0.6)
    small_computer(c, 19, 2, 0.6)
    small_computer(c, 10, 17, 0.6)


def i_programs(c):
    folder(c)
    window(c, 11, 14, 25, 26)


def i_recent(c):
    folder(c)
    page(c, True, 12, 11, 24, 27)


def i_settings(c):
    folder(c)
    gear(c, 18, 19, 4.5, GR)


def i_find(c):
    page(c, True, 4, 2, 20, 26)
    c.ring(19, 18, 7, 2.2, DG)
    c.ellipse(19, 18, 4.8, 4.8, (200, 230, 255, 160))
    c.line(24, 23, 29.5, 29.5, DG, 3.2)


def i_help(c):
    c.poly([(5, 5), (16, 8), (27, 5), (27, 27), (16, 30), (5, 27)], NAVY)
    c.poly([(6.5, 6.5), (15.5, 9), (15.5, 28), (6.5, 25.5)], W)
    c.poly([(16.5, 9), (25.5, 6.5), (25.5, 25.5), (16.5, 28)], W)
    question(c, 21, 15, 3, BLUE)


def i_run(c):
    window(c, 2, 9, 22, 29)
    c.line(12, 20, 25, 7, GRN, 3)
    c.poly([(20, 4), (29, 3), (28, 12)], GRN)


def i_sleep(c):
    c.ellipse(16, 16, 12, 12, (250, 230, 120, 255))
    c.ellipse(21, 12, 10, 10, (0, 0, 0, 0) if False else (0, 0, 0, 0))
    c.px = [[(0, 0, 0, 0) if ((x / SS * 32 / c.size - 21) ** 2 + (y / SS * 32 / c.size - 12) ** 2) < 100 else p
             for x, p in enumerate(row)] for y, row in enumerate(c.px)]


def i_eject(c):
    c.poly([(16, 5), (28, 18), (4, 18)], DG)
    c.rect(4, 22, 28, 27, DG)


def i_shutdown(c):
    c.ellipse(16, 16, 13, 13, RED)
    c.ring(16, 17, 8, 2.4, W)
    c.rect(13, 5, 19, 12, RED)
    c.rect(14.8, 5, 17.2, 17, W)


def i_share(c):
    c.poly([(6, 18), (12, 14), (24, 14), (28, 17), (28, 22), (6, 22)], (60, 100, 200, 255))
    c.rect(6, 22, 28, 25, (40, 70, 160, 255))


def i_shortcut(c): shortcut_arrow(c)
def i_blank(c): pass
def i_recycle(c): basket(c)
def i_recycle_full(c): basket(c, True)


def i_dun(c):
    c.rect(5, 12, 27, 27, DG)
    c.rect(6, 13, 26, 26, LG)
    c.poly([(4, 8), (28, 8), (26, 13), (6, 13)], DG)
    for i in range(3):
        for j in range(3):
            c.rect(10 + i * 4.5, 16 + j * 3.3, 12.5 + i * 4.5, 18 + j * 3.3, K)


def i_desktop(c):
    monitor(c, screen=(0, 96, 160, 255))
    window(c, 10, 8, 22, 16)


def i_controls(c):
    folder(c)
    c.rect(10, 13, 26, 25, LG)
    c.frame(10, 13, 26, 25, DG, 0.8)
    c.rect(12, 16, 24, 17, K)
    c.rect(15, 14.5, 17, 18.5, BLUE)
    c.rect(12, 21, 24, 22, K)
    c.rect(19, 19.5, 21, 23.5, BLUE)


def i_group(c):
    window(c, 2, 2, 22, 18)
    window(c, 6, 7, 26, 23)
    window(c, 10, 12, 30, 29)


def i_printers(c):
    folder(c)
    c.rect(13, 12, 23, 18, W)
    c.rect(10, 18, 27, 25, DG)
    c.rect(11, 19, 26, 24, LG)


def i_fonts(c):
    folder(c)
    c.line(13, 26, 18, 12, NAVY, 2.4)
    c.line(18, 12, 23, 26, NAVY, 2.4)
    c.line(15, 21, 21, 21, NAVY, 2)


def i_taskbar(c):
    window(c, 3, 3, 29, 20)
    c.rect(1, 23, 31, 30, LG)
    c.frame(1, 23, 31, 30, DG, 0.8)
    c.rect(2.5, 24.5, 9, 28.5, (0, 128, 0, 255))


ICONS = [i_doc, i_text, i_app, i_folder, i_folder_open, i_floppy525, i_floppy35, i_removable, i_drive, i_netdrive,
         i_netdrive_off, i_cdrom, i_ramdrive, i_network, i_globe, i_computer, i_printer, i_nethood, i_workgroup,
         i_programs, i_recent, i_settings, i_find, i_help, i_run, i_sleep, i_eject, i_shutdown, i_share, i_shortcut,
         i_blank, i_recycle, i_recycle_full, i_dun, i_desktop, i_controls, i_group, i_printers, i_fonts, i_taskbar]


def i_sysfile(c):
    page(c)
    gear(c, 16, 19, 4.5, GR)


# resource ids outside the numbered sequence (registry DefaultIcon values use "SHELL32.DLL,-154")
EXTRA = {154: i_sysfile}


def image_bytes(rows):
    size = len(rows)
    hdr = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    xor = b"".join(bytes(v for p in rows[y] for v in p) for y in range(size - 1, -1, -1))
    stride = ((size + 31) // 32) * 4
    andm = b""
    for y in range(size - 1, -1, -1):
        bits = bytearray(stride)
        for x in range(size):
            if rows[y][x][3] == 0:
                bits[x >> 3] |= 0x80 >> (x & 7)
        andm += bytes(bits)
    return hdr + xor + andm


def ico_file(images):
    out = struct.pack("<HHH", 0, 1, len(images))
    off = 6 + 16 * len(images)
    data = b""
    for size, blob in images:
        out += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(blob), off + len(data))
        data += blob
    return out + data


def main():
    d = os.path.join(HERE, "icons")
    os.makedirs(d, exist_ok=True)
    rc = ["/* generated by mkicons.py: SHELL32's numbered icons */"]
    for i, fn in list(enumerate(ICONS)) + [(k - 1, v) for k, v in sorted(EXTRA.items())]:
        imgs = []
        for size in (32, 16):
            c = Canvas(size)
            fn(c)
            imgs.append((size, image_bytes(c.pixels())))
        name = "sh%02d.ico" % i
        with open(os.path.join(d, name), "wb") as f:
            f.write(ico_file(imgs))
        rc.append("%d ICON \"icons/%s\"" % (i + 1, name))
    with open(os.path.join(HERE, "icons.rc"), "w") as f:
        f.write("\n".join(rc) + "\n")
    print("%d icons" % len(ICONS))


if __name__ == "__main__":
    main()

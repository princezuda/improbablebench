#!/usr/bin/env python3
"""Generate the Infinity Shell's own artwork: the three default skins
(Classic, Midnight, Sunset: SKIN.INI, wallpaper, helper character, cursor)
and the Classic desktop logo in rootfs/INFINITY/MEDIA. Everything is drawn
here from shapes; nothing is copied from anywhere. Run it once and commit the
output (needs Pillow; the OS build itself does not).

    python3 apps/infshell/tools/make_assets.py
"""
import math
import os
import random
import struct

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(APP))
SKINS = os.path.join(APP, "skins")
MEDIA = os.path.join(ROOT, "rootfs", "INFINITY", "MEDIA")
SS = 4  # supersampling for anti-aliased shapes


def bmp32(img, path):
    """32-bpp BMP with straight alpha (BI_RGB, bottom-up)."""
    img = img.convert("RGBA")
    w, h = img.size
    px = img.load()
    rows = []
    for y in range(h - 1, -1, -1):
        row = bytearray()
        for x in range(w):
            r, g, b, a = px[x, y]
            row += bytes((b, g, r, a))
        rows.append(bytes(row))
    data = b"".join(rows)
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 32, 0, len(data), 2835, 2835, 0, 0)
    fh = struct.pack("<2sIHHI", b"BM", 14 + 40 + len(data), 0, 0, 14 + 40)
    open(path, "wb").write(fh + hdr + data)


def bmp8(img, path, colors=64):
    img.convert("RGB").quantize(colors=colors, method=Image.Quantize.MEDIANCUT).save(path, "BMP")


def cursor(path, fill, outline, shadow=True):
    """A 32x32 32-bpp arrow cursor, hotspot at the tip."""
    S = 32
    big = Image.new("RGBA", (S * SS, S * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    pts = [(1, 1), (1, 22), (6, 17.5), (10, 26), (13.5, 24.5), (9.6, 16.4), (16.5, 16.4)]
    sc = [(x * SS, y * SS) for x, y in pts]
    if shadow:
        d.polygon([(x + 2 * SS, y + 2 * SS) for x, y in sc], fill=(0, 0, 0, 90))
    d.polygon(sc, fill=outline)
    inner = [(1.9, 3.3), (1.9, 19.8), (6.3, 15.8), (10.4, 24.6), (12.3, 23.8), (8.3, 15.3), (14.2, 15.3)]
    d.polygon([(x * SS, y * SS) for x, y in inner], fill=fill)
    img = big.resize((S, S), Image.LANCZOS)
    px = img.load()
    xor = bytearray()
    for y in range(S - 1, -1, -1):
        for x in range(S):
            r, g, b, a = px[x, y]
            xor += bytes((b, g, r, a))
    andmask = bytearray()
    for y in range(S - 1, -1, -1):
        bits = 0
        row = bytearray()
        for x in range(S):
            bits = (bits << 1) | (1 if px[x, y][3] < 8 else 0)
            if x % 8 == 7:
                row.append(bits)
                bits = 0
        andmask += row
    bih = struct.pack("<IiiHHIIiiII", 40, S, S * 2, 1, 32, 0, len(xor) + len(andmask), 0, 0, 0, 0)
    image = bih + bytes(xor) + bytes(andmask)
    head = struct.pack("<HHH", 0, 2, 1) + struct.pack("<BBBBHHII", S, S, 0, 0, 1, 1, len(image), 22)
    open(path, "wb").write(head + image)


def canvas(w, h):
    img = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img)


def E(d, cx, cy, rx, ry, fill, outline=None, width=0):
    d.ellipse([(cx - rx) * SS, (cy - ry) * SS, (cx + rx) * SS, (cy + ry) * SS], fill=fill,
              outline=outline, width=int(width * SS))


def P(d, pts, fill, outline=None):
    d.polygon([(x * SS, y * SS) for x, y in pts], fill=fill, outline=outline)


def L(d, pts, fill, width):
    d.line([(x * SS, y * SS) for x, y in pts], fill=fill, width=int(width * SS), joint="curve")


def inf_curve(cx, cy, hw, hh, n=80):
    """points of a lemniscate of Bernoulli scaled to a half width / half height box"""
    pts = []
    for i in range(n + 1):
        t = 2 * math.pi * i / n
        s = math.sin(t)
        den = 1 + s * s
        x = math.cos(t) / den
        y = math.sin(t) * math.cos(t) / den
        pts.append((cx + x * hw, cy + y * hh / 0.3536))
    return pts + pts[1:4]


def finish(img, w, h):
    return img.resize((w, h), Image.LANCZOS)


# ---------------------------------------------------------------- characters
def loop_robot():
    """Classic: Loop, a round teal robot with the mark on its chest"""
    img, d = canvas(64, 64)
    L(d, [(32, 12), (32, 4)], (40, 40, 40, 255), 2)
    E(d, 32, 4, 3.2, 3.2, (250, 200, 40, 255), (40, 40, 40, 255), 1)
    E(d, 12, 50, 5, 3, (40, 40, 40, 255))
    E(d, 52, 50, 5, 3, (40, 40, 40, 255))
    E(d, 32, 34, 22, 21, (20, 150, 150, 255), (10, 60, 60, 255), 2)
    E(d, 32, 38, 15, 12, (200, 240, 240, 255))
    E(d, 24, 26, 5.5, 5.5, (255, 255, 255, 255), (10, 60, 60, 255), 1)
    E(d, 40, 26, 5.5, 5.5, (255, 255, 255, 255), (10, 60, 60, 255), 1)
    E(d, 25, 27, 2.4, 2.6, (20, 20, 20, 255))
    E(d, 41, 27, 2.4, 2.6, (20, 20, 20, 255))
    E(d, 26, 25.8, 0.8, 0.8, (255, 255, 255, 255))
    E(d, 42, 25.8, 0.8, 0.8, (255, 255, 255, 255))
    L(d, inf_curve(32, 42, 9, 2.8), (0, 110, 110, 255), 2.2)
    L(d, [(27, 34), (32, 36), (37, 34)], (10, 60, 60, 255), 1.4)
    E(d, 17, 34, 2.5, 1.5, (255, 150, 150, 160))
    E(d, 47, 34, 2.5, 1.5, (255, 150, 150, 160))
    return finish(img, 64, 64)


def hoot_owl():
    """Midnight: Hoot, a night owl"""
    img, d = canvas(64, 64)
    P(d, [(14, 16), (18, 2), (26, 12)], (70, 50, 120, 255))
    P(d, [(50, 16), (46, 2), (38, 12)], (70, 50, 120, 255))
    E(d, 32, 36, 20, 24, (80, 60, 140, 255), (30, 20, 60, 255), 1.5)
    E(d, 32, 44, 12, 14, (170, 150, 210, 255))
    for y in range(36, 56, 5):
        for x in (26, 32, 38):
            L(d, [(x - 2, y), (x, y + 2), (x + 2, y)], (120, 100, 170, 255), 1)
    E(d, 13, 40, 5, 12, (60, 40, 110, 255))
    E(d, 51, 40, 5, 12, (60, 40, 110, 255))
    E(d, 23, 24, 8, 8, (255, 220, 60, 255), (30, 20, 60, 255), 1.2)
    E(d, 41, 24, 8, 8, (255, 220, 60, 255), (30, 20, 60, 255), 1.2)
    E(d, 23, 24, 3.6, 3.6, (20, 10, 30, 255))
    E(d, 41, 24, 3.6, 3.6, (20, 10, 30, 255))
    E(d, 24.3, 22.6, 1.1, 1.1, (255, 255, 255, 255))
    E(d, 42.3, 22.6, 1.1, 1.1, (255, 255, 255, 255))
    P(d, [(29, 30), (35, 30), (32, 36)], (250, 150, 40, 255))
    L(d, [(26, 60), (26, 63)], (250, 150, 40, 255), 2)
    L(d, [(38, 60), (38, 63)], (250, 150, 40, 255), 2)
    return finish(img, 64, 64)


def pip_fox():
    """Sunset: Pip, a small fox"""
    img, d = canvas(64, 64)
    E(d, 50, 48, 12, 7, (230, 110, 30, 255), (110, 40, 10, 255), 1.2)
    E(d, 58, 46, 5, 4, (255, 250, 240, 255))
    E(d, 30, 48, 14, 13, (230, 110, 30, 255), (110, 40, 10, 255), 1.2)
    E(d, 30, 52, 8, 9, (255, 245, 230, 255))
    P(d, [(12, 20), (14, 2), (26, 14)], (230, 110, 30, 255), (110, 40, 10, 255))
    P(d, [(48, 20), (46, 2), (34, 14)], (230, 110, 30, 255), (110, 40, 10, 255))
    P(d, [(15, 16), (16, 7), (22, 13)], (60, 30, 20, 255))
    P(d, [(45, 16), (44, 7), (38, 13)], (60, 30, 20, 255))
    P(d, [(8, 22), (30, 12), (52, 22), (42, 36), (30, 42), (18, 36)], (240, 125, 40, 255), (110, 40, 10, 255))
    P(d, [(12, 26), (22, 30), (30, 42), (18, 36)], (255, 248, 238, 255))
    P(d, [(48, 26), (38, 30), (30, 42), (42, 36)], (255, 248, 238, 255))
    E(d, 22, 25, 2.6, 3, (30, 20, 20, 255))
    E(d, 38, 25, 2.6, 3, (30, 20, 20, 255))
    E(d, 22.8, 24, 0.8, 0.8, (255, 255, 255, 255))
    E(d, 38.8, 24, 0.8, 0.8, (255, 255, 255, 255))
    E(d, 30, 38, 2.6, 2, (30, 20, 20, 255))
    E(d, 24, 61, 3, 2, (60, 30, 20, 255))
    E(d, 36, 61, 3, 2, (60, 30, 20, 255))
    return finish(img, 64, 64)


# ---------------------------------------------------------------- wallpapers
def stars_tile():
    random.seed(95)
    W = 128
    img = Image.new("RGB", (W, W), (14, 14, 38))
    d = ImageDraw.Draw(img)
    for _ in range(70):
        x, y = random.randrange(W), random.randrange(W)
        b = random.choice([90, 120, 160, 200, 255])
        c = (b, b, min(255, b + 30))
        d.point((x, y), fill=c)
        if b == 255 and random.random() < 0.5:
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                d.point(((x + dx) % W, (y + dy) % W), fill=(110, 110, 150))
    return img


def sunset_scene():
    W, H = 200, 150
    img = Image.new("RGB", (W, H))
    top, mid, low = (60, 20, 80), (230, 90, 50), (255, 200, 90)
    for y in range(H):
        t = y / (H - 1)
        if t < 0.55:
            k = t / 0.55
            c = tuple(int(top[i] + (mid[i] - top[i]) * k) for i in range(3))
        else:
            k = (t - 0.55) / 0.45
            c = tuple(int(mid[i] + (low[i] - mid[i]) * k) for i in range(3))
        for x in range(W):
            img.putpixel((x, y), c)
    big = img.resize((W * SS, H * SS))
    d = ImageDraw.Draw(big)
    E(d, 120, 104, 20, 20, (255, 225, 120))
    P(d, [(0, 118), (30, 104), (60, 112), (95, 98), (130, 110), (165, 100), (200, 112), (200, 150), (0, 150)],
      (70, 30, 50))
    P(d, [(0, 132), (40, 122), (90, 130), (140, 120), (200, 128), (200, 150), (0, 150)], (40, 18, 36))
    return big.resize((W, H), Image.LANCZOS)


def classic_logo():
    W, H = 200, 100
    img, d = canvas(W, H)
    bg = (0, 128, 128, 255)
    d.rectangle([0, 0, W * SS, H * SS], fill=bg)
    L(d, inf_curve(W / 2 + 1.5, H / 2 + 1.5, 80, 26), (0, 90, 90, 255), 11)
    L(d, inf_curve(W / 2, H / 2, 80, 26), (40, 170, 170, 255), 10)
    L(d, inf_curve(W / 2 - 0.8, H / 2 - 0.8, 80, 26), (90, 200, 200, 255), 4)
    return img.resize((W, H), Image.LANCZOS)


# ---------------------------------------------------------------- skin files
COLOR_KEYS = ["Scrollbar", "Background", "ActiveTitle", "InactiveTitle", "Menu", "Window", "WindowFrame",
              "MenuText", "WindowText", "TitleText", "ActiveBorder", "InactiveBorder", "AppWorkspace", "Hilight",
              "HilightText", "ButtonFace", "ButtonShadow", "GrayText", "ButtonText", "InactiveTitleText",
              "ButtonHilight", "ButtonDkShadow", "ButtonLight", "InfoText", "InfoWindow", "ButtonAlternateFace",
              "HotTrackingColor", "GradientActiveTitle", "GradientInactiveTitle"]

CLASSIC = [(192, 192, 192), (0, 128, 128), (0, 0, 128), (128, 128, 128), (192, 192, 192), (255, 255, 255),
           (0, 0, 0), (0, 0, 0), (0, 0, 0), (255, 255, 255), (192, 192, 192), (192, 192, 192), (128, 128, 128),
           (0, 0, 128), (255, 255, 255), (192, 192, 192), (128, 128, 128), (128, 128, 128), (0, 0, 0),
           (192, 192, 192), (255, 255, 255), (0, 0, 0), (223, 223, 223), (0, 0, 0), (255, 255, 225),
           (180, 180, 180), (0, 0, 255), (16, 132, 208), (181, 181, 181)]

MIDNIGHT = [(40, 40, 52), (16, 16, 40), (60, 40, 140), (58, 58, 78), (48, 48, 64), (30, 30, 42), (0, 0, 0),
            (230, 230, 240), (230, 230, 240), (255, 255, 255), (56, 56, 72), (56, 56, 72), (26, 26, 36),
            (96, 76, 210), (255, 255, 255), (56, 56, 72), (28, 28, 38), (130, 130, 150), (230, 230, 240),
            (170, 170, 190), (104, 104, 134), (8, 8, 14), (74, 74, 94), (240, 240, 255), (44, 44, 76),
            (60, 60, 80), (120, 160, 255), (24, 120, 200), (78, 78, 100)]

SUNSET = [(236, 220, 196), (176, 86, 42), (150, 40, 20), (150, 120, 100), (240, 226, 204), (255, 250, 240),
          (60, 30, 10), (50, 25, 10), (40, 20, 10), (255, 255, 255), (236, 220, 196), (236, 220, 196),
          (170, 130, 100), (206, 84, 30), (255, 255, 255), (236, 220, 196), (160, 128, 98), (150, 120, 96),
          (50, 25, 10), (236, 220, 196), (255, 250, 242), (80, 48, 28), (246, 236, 220), (60, 30, 10),
          (255, 240, 200), (220, 200, 170), (220, 90, 20), (240, 150, 40), (200, 176, 150)]


def ini(path, name, author, colors, desktop, taskbar, character, cursors):
    rgb = lambda c: "%d %d %d" % c
    out = ["; Infinity Shell skin. Colours are \"red green blue\" (0-255).", "[Skin]", "Name=" + name,
           "Author=" + author, "", "[Colors]"]
    out += ["%s=%s" % (k, rgb(c)) for k, c in zip(COLOR_KEYS, colors)]
    out += ["", "[Desktop]"] + ["%s=%s" % kv for kv in desktop]
    out += ["", "[Taskbar]"] + ["%s=%s" % (k, rgb(v) if isinstance(v, tuple) else v) for k, v in taskbar]
    out += ["", "[Character]", "; Drop your own CHARACTER.PNG (or .WEBP/.GIF/.JPG/.BMP) here to replace the helper;",
            "; delete the Image= line so the dropped file is picked up."]
    out += ["%s=%s" % kv for kv in character]
    out += ["", "[Cursors]"] + ["%s=%s" % kv for kv in cursors]
    open(path, "w", newline="\r\n").write("\n".join(out) + "\n")


def main():
    for d in ("Classic", "Midnight", "Sunset"):
        os.makedirs(os.path.join(SKINS, d), exist_ok=True)
    os.makedirs(MEDIA, exist_ok=True)
    bmp8(classic_logo(), os.path.join(MEDIA, "INFINITY.BMP"), 48)

    bmp32(loop_robot(), os.path.join(SKINS, "Classic", "CHARACTER.BMP"))
    ini(os.path.join(SKINS, "Classic", "SKIN.INI"), "Classic Teal", "Infinity 95", CLASSIC,
        [("Wallpaper", "C:\\INFINITY\\MEDIA\\INFINITY.BMP"), ("WallpaperMode", "center")],
        [("Face", (192, 192, 192)), ("Text", (0, 0, 0)), ("StartMark", (0, 128, 128)), ("BannerTop", (0, 0, 0)),
         ("BannerBottom", (0, 128, 128)), ("BannerText", (255, 255, 255))],
        [("Image", "CHARACTER.BMP"), ("Name", "Loop"),
         ("Tips", "The teal is back. Classic never goes out of style.")], [])

    bmp8(stars_tile(), os.path.join(SKINS, "Midnight", "STARS.BMP"), 32)
    bmp32(hoot_owl(), os.path.join(SKINS, "Midnight", "CHARACTER.BMP"))
    cursor(os.path.join(SKINS, "Midnight", "ARROW.CUR"), (150, 220, 255, 255), (10, 10, 30, 255))
    ini(os.path.join(SKINS, "Midnight", "SKIN.INI"), "Midnight", "Infinity 95", MIDNIGHT,
        [("Wallpaper", "STARS.BMP"), ("WallpaperMode", "tile")],
        [("Face", (40, 40, 56)), ("Text", (230, 230, 240)), ("StartMark", (120, 200, 255)),
         ("BannerTop", (10, 10, 30)), ("BannerBottom", (90, 66, 190)), ("BannerText", (230, 230, 255))],
        [("Image", "CHARACTER.BMP"), ("Name", "Hoot"),
         ("Tips", "Working late? Midnight is easy on the eyes.|Hoo! Try the Start menu search: just type.")],
        [("Arrow", "ARROW.CUR")])

    bmp8(sunset_scene(), os.path.join(SKINS, "Sunset", "SUNSET.BMP"), 96)
    bmp32(pip_fox(), os.path.join(SKINS, "Sunset", "CHARACTER.BMP"))
    cursor(os.path.join(SKINS, "Sunset", "ARROW.CUR"), (255, 170, 60, 255), (70, 30, 10, 255))
    ini(os.path.join(SKINS, "Sunset", "SKIN.INI"), "Sunset", "Infinity 95", SUNSET,
        [("Wallpaper", "SUNSET.BMP"), ("WallpaperMode", "stretch")],
        [("Face", (236, 220, 196)), ("Text", (50, 25, 10)), ("StartMark", (220, 90, 20)),
         ("BannerTop", (120, 30, 20)), ("BannerBottom", (240, 160, 50)), ("BannerText", (255, 250, 230))],
        [("Image", "CHARACTER.BMP"), ("Name", "Pip"),
         ("Tips", "Golden hour, all day long.|Yip! Right-click the desktop to arrange your icons.")],
        [("Arrow", "ARROW.CUR")])
    for root, _, files in os.walk(SKINS):
        for f in files:
            p = os.path.join(root, f)
            print("%8d  %s" % (os.path.getsize(p), os.path.relpath(p, APP)))
    print("%8d  rootfs/INFINITY/MEDIA/INFINITY.BMP" % os.path.getsize(os.path.join(MEDIA, "INFINITY.BMP")))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Write a folder of sample pictures in every format INFIMG reads, for the
test image (C:\\PICS): make_samples.py <out_dir>"""
import os
import sys

from PIL import Image, ImageDraw


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    im = Image.new("RGB", (320, 200), (30, 120, 200))
    d = ImageDraw.Draw(im)
    for i in range(10):
        d.ellipse((10 + i * 28, 20 + (i % 3) * 40, 60 + i * 28, 70 + (i % 3) * 40), fill=(255, 25 * i, 0))
    d.rectangle((20, 150, 300, 190), fill=(250, 250, 240))
    d.text((30, 160), "Infinity 95 sample picture", fill=(0, 0, 0))
    im.save(os.path.join(out, "sample.png"))
    im.save(os.path.join(out, "sample.jpg"), quality=85)
    im.save(os.path.join(out, "progress.jpg"), quality=85, progressive=True)
    im.save(os.path.join(out, "sample.webp"), quality=80)
    im.save(os.path.join(out, "lossless.webp"), lossless=True)
    im.save(os.path.join(out, "sample.bmp"))
    im.convert("P", palette=Image.ADAPTIVE).save(os.path.join(out, "sample.gif"))
    a = im.convert("RGBA")
    a.putalpha(Image.linear_gradient("L").resize(im.size))
    a.save(os.path.join(out, "alpha.png"))
    open(os.path.join(out, "readme.txt"), "w").write("Sample pictures for the Infinity 95 test image.\r\n")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""The MPEG-1 video VLC tables, read out of win32/vidcore/mpeg1v.c so the
encoder in tools/mkvideo.py and the decoder share one copy. Run directly to
check every table is a prefix code and to print its Kraft sum."""
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "win32", "vidcore", "mpeg1v.c")

FLAGS = {"MB_QUANT": 1, "MB_FWD": 2, "MB_BWD": 4, "MB_PAT": 8, "MB_INTRA": 16}


def _value(expr):
    expr = expr.strip()
    m = re.match(r"RL\((\d+),\s*(\d+)\)", expr)
    if m:
        return (int(m.group(1)), int(m.group(2)))
    if expr == "DCT_ESC":
        return "ESC"
    if expr == "DCT_EOB":
        return "EOB"
    if expr[0].isdigit():
        return int(expr)
    v = 0
    for part in expr.split("|"):
        v |= FLAGS[part.strip()]
    return v


def load():
    text = open(SRC).read()
    tabs = {}
    for m in re.finditer(r"static const vlc_def (\w+)\[\] = \{(.*?)\{ 0, 0 \}", text, re.S):
        entries = []
        for e in re.finditer(r'\{\s*"([01]+)",\s*([^}]+?)\s*\}', m.group(2)):
            entries.append((e.group(1), _value(e.group(2))))
        tabs[m.group(1)] = entries
    return tabs


def encoder(entries):
    """value -> code string"""
    return {v: c for c, v in entries}


if __name__ == "__main__":
    for name, entries in load().items():
        codes = [c for c, v in entries]
        bad = [(a, b) for a in codes for b in codes if a != b and b.startswith(a)]
        kraft = sum(2.0 ** -len(c) for c in codes)
        # a sign bit follows nonzero dct / motion codes, so each string weighs 2^-len either way
        print("%-10s %3d codes  prefix conflicts %d  kraft %.6f" % (name, len(codes), len(bad), kraft))

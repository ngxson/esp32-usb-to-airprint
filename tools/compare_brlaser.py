#!/usr/bin/env python3
"""Checks that our Brother encoder (components/printers/brother_hbp.c, through
host/bjl_host hbp) writes the same bytes as brlaser's (tools/brlaser_ref) for
the same 1-bit pages.

    tools/brlaser_ref/build_ref.sh       # once
    python3 tools/compare_brlaser.py     # every case below; exit 1 on a difference

Cases: a document-like A4 page (text-like marks, halftoned gradients, lines),
noise that hits the 254-edit limit and full blocks, a blank page, Letter,
two pages in one job, and 1200 dpi.
"""
import os
import subprocess
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF = os.path.join(ROOT, "tools", "brlaser_ref", "build", "brl_ref")
OURS = os.path.join(ROOT, "host", "bjl_host")
OUT = os.path.join(ROOT, "host", "out", "brlaser")

# paper at 600 dpi, as the driver computes it (1/100 mm * 600 / 2540)
PAPER = {name: (w * 600 // 2540, h * 600 // 2540) for name, (w, h) in
         {"A4": (21000, 29700), "LETTER": (21590, 27940)}.items()}
CLUSTER = np.array([
    [24, 10, 12, 26, 35, 47, 49, 37], [8, 0, 2, 14, 45, 59, 61, 51], [22, 6, 4, 16, 43, 57, 63, 53],
    [30, 20, 18, 28, 33, 41, 55, 39], [34, 46, 48, 36, 25, 11, 13, 27], [44, 58, 60, 50, 9, 1, 3, 15],
    [42, 56, 62, 52, 23, 7, 5, 17], [32, 40, 54, 38, 31, 21, 19, 29]])


def document(w, h, seed):
    rng = np.random.default_rng(seed)
    img = np.zeros((h, w), dtype=bool)
    m = w // 20
    # lines of "text": little random glyph boxes with gaps
    y = m
    while y < h * 2 // 3:
        x = m
        while x < w - m:
            gw = int(rng.integers(20, 60))
            if rng.random() < 0.85:
                glyph = rng.random((70, gw)) < 0.35
                img[y:y + 70, x:x + gw] |= glyph[:min(70, h - y), :min(gw, w - x)]
            x += gw + int(rng.integers(5, 40))
        y += 110
    # halftoned gradients (darkness across, as the driver's screen)
    gy0, gy1 = h * 2 // 3 + 50, h * 2 // 3 + 600
    dark = np.tile(np.linspace(0, 255, w - 2 * m), (gy1 - gy0, 1))
    yy, xx = np.mgrid[gy0:gy1, m:w - m]
    thresh = (2 * CLUSTER[yy % 8, xx % 8] + 1) * 255 // 128
    img[gy0:gy1, m:w - m] = dark > thresh
    # rules of different thickness, a solid box
    for i, t in enumerate((1, 2, 5, 12)):
        img[gy1 + 100 + 60 * i: gy1 + 100 + 60 * i + t, m:w - m] = True
    img[h - 900:h - 400, w // 2:w - m] = True
    return img


def noise(w, h, seed):
    rng = np.random.default_rng(seed)
    img = rng.random((h, w)) < 0.5
    img[: h // 3] = rng.random((h // 3, w)) < 0.03        # sparse: many small edits
    return img


def write_pbm(path, img):
    h, w = img.shape
    with open(path, "wb") as f:
        f.write(b"P4\n%d %d\n" % (w, h))
        f.write(np.packbits(img, axis=1).tobytes())


def case(name, dpi, paper, pages):
    paths = []
    for i, img in enumerate(pages):
        p = os.path.join(OUT, "%s-%d.pbm" % (name, i))
        write_pbm(p, img)
        paths.append(p)
    ours, ref = os.path.join(OUT, name + ".prn"), os.path.join(OUT, name + "-ref.prn")
    subprocess.run([OURS, "hbp", str(dpi), paper.lower(), ours] + paths, check=True)
    subprocess.run([REF, str(dpi), paper, ref] + paths, check=True)
    a, b = open(ours, "rb").read(), open(ref, "rb").read()
    if a == b:
        print("%-12s %4d dpi %-6s %d page(s): identical, %d bytes" % (name, dpi, paper, len(pages), len(a)))
        return True
    at = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
    print("%-12s DIFFERENT: %d vs %d bytes, first difference at %d: ours %r ref %r"
          % (name, len(a), len(b), at, a[at:at + 16], b[at:at + 16]))
    return False


def main():
    if not os.path.exists(REF):
        sys.exit("missing %s: run tools/brlaser_ref/build_ref.sh" % REF)
    os.makedirs(OUT, exist_ok=True)
    w, h = PAPER["A4"]
    lw, lh = PAPER["LETTER"]
    ok = all([
        case("document", 600, "A4", [document(w, h, 1)]),
        case("noise", 600, "A4", [noise(w, h, 2)]),
        case("blank", 600, "A4", [np.zeros((h, w), dtype=bool)]),
        case("letter", 600, "LETTER", [document(lw, lh, 3)]),
        case("two-pages", 600, "A4", [document(w, h, 4), noise(w, h, 5)]),
        case("hq1200", 1200, "A4", [document(2 * w, 2 * h, 6)]),
    ])
    sys.exit(0 if ok else 1)


main()

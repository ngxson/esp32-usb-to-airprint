#!/usr/bin/env python3
"""Checks that our PCL3GUI encoder (components/printers/hp_pcl3gui.c, through
host/bjl_host pcl3gui) writes the same bytes as HPLIP's hpcups (Pcl3Gui2 +
Mode10 without ErnieFilter, tools/hplip_ref) for the same printable-area RGB
pages.

    tools/hplip_ref/build_ref.sh         # once
    python3 tools/compare_hplip.py       # every case below; exit 1 on a difference

Our job header has two PJL lines more than the reference's (built with
-DUNITTESTING: only ENTER LANGUAGE): "@PJL SET STRINGCODESET=UTF8" and
"@PJL JOBNAME=...", which are dropped before comparing. Both streams are also
decoded by tools/pcl3gui_decode.py. With --ernie, hpcups' default (lossy)
ErnieFilter output (hp_ref_ernie) is decoded and compared with the pages
pixel by pixel: same rows, and the largest difference is reported.

Cases: a document-like A4 page at 600 dpi (text-like marks, colour gradients,
noise, rules), Letter at 300 dpi, two pages with a white one between them,
and synthetic rows for every mode 10 path (runs over 263 pixels, seed copies
of 3, 258 and 513, literals of 8, 263, 264 and 518 pixels, west, north-east
and cached sources, small and large deltas, rows equal to the one above,
white rows at the top, in the middle and at the end). Left out: rows where
hpcups' sentinel search overflows into the colour of the pixel before the
last or of the seed's last pixel (e.g. a white last pixel on a white seed
with pure blue 0000FE before it): its scans then read past the row, while
hp_pcl3gui.c stops at the last pixel. no_overflow() changes those rows'
last pixel.
"""
import argparse
import os
import re
import subprocess
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "tools", "hplip_ref", "build")
OURS = os.path.join(ROOT, "host", "bjl_host")
DECODE = os.path.join(ROOT, "tools", "pcl3gui_decode.py")
OUT = os.path.join(ROOT, "host", "out", "hplip")

# the printable area in pixels (PPD ImageableArea), as hp_deskjet.c
AREA = {("A4", 600): (4812, 6636), ("A4", 300): (2406, 3318),
        ("LETTER", 600): (4950, 6222), ("LETTER", 300): (2475, 3111)}


def document(w, h, seed):
    rng = np.random.default_rng(seed)
    img = np.full((h, w, 3), 255, np.uint8)
    m = w // 20
    y = m
    while y < h // 2:       # lines of "text" in a few colours
        x = m
        colour = rng.choice([[0, 0, 0], [0, 0, 160], [180, 0, 0]])
        while x < w - m:
            gw = int(rng.integers(20, 60))
            if rng.random() < 0.85:
                glyph = rng.random((min(70, h - y), min(gw, w - x))) < 0.35
                img[y:y + glyph.shape[0], x:x + glyph.shape[1]][glyph] = colour
            x += gw + int(rng.integers(5, 40))
        y += 110
    gy0, gy1 = h // 2 + 50, h // 2 + 650       # gradients: small deltas row to row and across
    yy, xx = np.mgrid[gy0:gy1, m:w - m]
    img[gy0:gy1, m:w - m, 0] = (xx * 255 // w).astype(np.uint8)
    img[gy0:gy1, m:w - m, 1] = ((yy - gy0) * 255 // (gy1 - gy0)).astype(np.uint8)
    img[gy0:gy1, m:w - m, 2] = ((xx + yy) % 256).astype(np.uint8)
    ny0 = gy1 + 100     # a photo-like noisy block
    img[ny0:ny0 + 300, m:w // 2] = rng.integers(0, 256, (300, w // 2 - m, 3), dtype=np.uint8)
    for i, t in enumerate((1, 2, 5, 12)):       # rules
        img[ny0 + 400 + 60 * i: ny0 + 400 + 60 * i + t, m:w - m] = 0
    return img


def synthetic(w, h, seed):
    """Rows for every mode 10 path, each kind repeated over a few rows."""
    rng = np.random.default_rng(seed)
    img = np.full((h, w, 3), 255, np.uint8)
    pal = np.array([[255, 255, 255], [255, 255, 254], [0, 0, 0], [255, 0, 0], [0, 0, 254], [255, 255, 0],
                    [128, 128, 128], [0, 128, 255]], np.uint8)
    y = 20                                  # white rows at the top
    kinds = 0
    while y < h - 40:
        k = kinds % 10
        n = 3 + kinds % 4
        rows = img[y:y + n]
        x = np.arange(w)
        if k == 0:      # long runs (> 263 px) and short ones
            rows[:] = pal[(x // (300 + kinds)) % 8]
        elif k == 1:    # random palette pixels: short runs, cached / west colours
            rows[:] = pal[rng.integers(0, 8, (n, w))]
        elif k == 2:    # noise: long literals of large deltas
            rows[:] = rng.integers(0, 256, (n, w, 3), dtype=np.uint8)
        elif k == 3:    # small deltas against the row above
            base = rng.integers(40, 200, (w, 3))
            for i in range(n):
                rows[i] = np.clip(base + rng.integers(-15, 16, (w, 3)), 0, 255)
        elif k == 4:    # seed copies of 3, 258, 513 between changes
            rows[:] = img[y - 1]
            for i, gap in enumerate((3, 258, 513)):
                if i < n:
                    rows[i:, ::gap + 1] = (255 - rows[i:, ::gap + 1]) // 2
        elif k == 5:    # literals of 8, 263, 264, 518 pixels between runs of 3
            for length in (8, 263, 264, 518):
                period = length + 3
                lit = (x % period) < length
                vals = ((x * 2654435761) & 0xFFFFFF)
                c = np.stack([vals >> 16, (vals >> 8) & 255, vals & 255], 1).astype(np.uint8)
                rows[:, lit] = c[lit]
                rows[:, ~lit] = [18, 52, 86]
        elif k == 6:    # north-east copies: the row above shifted left by one
            for i in range(n):
                prev = img[y + i - 1]
                rows[i, :-1] = prev[1:]
                rows[i, -1] = pal[i % 8]
        elif k == 7:    # rows equal to the one above (W0), blue LSB only differences
            rows[:] = img[y - 1]
            rows[1:, :, 2] ^= 1
        elif k == 8:    # the last pixels: runs up to the end, a different last pixel
            rows[:, : w // 2] = [0, 255, 0]
            rows[:, w // 2:] = [0, 0, 254]
            rows[0, -2:] = [[10, 20, 30], [255, 255, 255]]     # (not pure blue: see above)
            rows[1, -2:] = [[0, 0, 0], [255, 0, 0]]
        else:           # gradients in one channel
            rows[:, :, kinds % 3] = (x * 255 // w)[None, :]
        y += n
        if kinds % 3 == 2:
            y += 2      # white rows in the middle (ESC *b#Y)
        kinds += 1
    return img      # white rows at the end


def no_overflow(img):
    """Changes the last pixel of the rows where hpcups' sentinel search
    overflows into a colour its scans do not stop at (see above), so that
    hp_ref never reads past a row."""
    def px(p):
        return (int(p[0]) << 16 | int(p[1]) << 8 | int(p[2])) & 0xFFFFFE
    seed = 0xFFFFFE         # the seed's last pixel: white after a white row
    for row in img:
        if (row == 255).all():
            seed = 0xFFFFFE
            continue
        while True:
            real, before, new = px(row[-1]), px(row[-2]), px(row[-1])
            while new in (before, seed):
                new += 0x100
            if new <= 0xFFFFFF or (new & 0xFFFFFE) not in (before, seed):
                break
            row[-1] = [1, 2, 3] if real != 0x010202 else [4, 5, 6]
        seed = px(row[-1])
    return img


def write_ppm(path, img):
    h, w = img.shape[:2]
    with open(path, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h))
        f.write(np.ascontiguousarray(img).tobytes())


def strip_pjl(data):
    # our extra job header lines (hpcups sends them too, but not when built with -DUNITTESTING)
    return re.sub(rb"@PJL SET STRINGCODESET=UTF8\n@PJL JOBNAME=\"[^\"\n]*\"\n", b"", data, count=1)


def decoded(path):
    sys.path.insert(0, os.path.dirname(DECODE))
    import pcl3gui_decode
    return pcl3gui_decode.decode(open(path, "rb").read())


def case(name, dpi, paper, pages, ernie):
    paths = []
    for i, img in enumerate(pages):
        no_overflow(img)
        p = os.path.join(OUT, "%s-%d.ppm" % (name, i))
        write_ppm(p, img)
        paths.append(p)
    ours, ref = os.path.join(OUT, name + ".prn"), os.path.join(OUT, name + "-ref.prn")
    subprocess.run([OURS, "pcl3gui", str(dpi), paper.lower(), ours] + paths, check=True)
    subprocess.run([os.path.join(BUILD, "hp_ref"), str(dpi), paper, ref] + paths, check=True)
    for p in (ours, ref):
        subprocess.run([sys.executable, DECODE, p], check=True, stdout=subprocess.DEVNULL)
    a, b = strip_pjl(open(ours, "rb").read()), open(ref, "rb").read()
    ok = a == b
    if ok:
        print("%-10s %4d dpi %-6s %d page(s): identical, %d bytes" % (name, dpi, paper, len(pages), len(a)))
    else:
        at = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
        print("%-10s DIFFERENT: %d vs %d bytes, first difference at %d: ours %r ref %r"
              % (name, len(a), len(b), at, a[at:at + 16], b[at:at + 16]))
    if ernie:
        er = os.path.join(OUT, name + "-ernie.prn")
        subprocess.run([os.path.join(BUILD, "hp_ref_ernie"), str(dpi), paper, er] + paths, check=True)
        for k, ((_, got), img) in enumerate(zip(decoded(er), pages)):
            src = img[: got.shape[0]].astype(int)
            src[..., 2] &= 0xFE
            diff = np.abs(got.astype(int) - src)
            print("   ernie page %d: %d rows, largest difference %d, %.3f %% of the pixels changed"
                  % (k + 1, got.shape[0], diff.max(), 100.0 * (diff.max(axis=2) > 0).mean()))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ernie", action="store_true", help="also decode hpcups' ErnieFilter output and compare pixels")
    a = ap.parse_args()
    for exe in ("hp_ref",) + (("hp_ref_ernie",) if a.ernie else ()):
        if not os.path.exists(os.path.join(BUILD, exe)):
            sys.exit("missing %s: run tools/hplip_ref/build_ref.sh" % os.path.join(BUILD, exe))
    os.makedirs(OUT, exist_ok=True)
    w6, h6 = AREA[("A4", 600)]
    w3, h3 = AREA[("A4", 300)]
    lw, lh = AREA[("LETTER", 300)]
    white = np.full((h3, w3, 3), 255, np.uint8)
    ok = all([
        case("document", 600, "A4", [document(w6, h6, 1)], a.ernie),
        case("synthetic", 600, "A4", [synthetic(w6, 1500, 2)], a.ernie),
        case("draft", 300, "A4", [document(w3, h3, 3)], a.ernie),
        case("letter", 300, "LETTER", [synthetic(lw, lh, 4)], a.ernie),
        case("pages", 300, "A4", [document(w3, h3, 5), white, synthetic(w3, 800, 6)], a.ernie),
    ])
    sys.exit(0 if ok else 1)


main()

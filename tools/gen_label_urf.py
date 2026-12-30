#!/usr/bin/env python3
"""Writes a URF document of labels as an AirPrint client would send them to a
203 dpi label printer, and the 1-bit pictures the label driver should make of
them (for tools/run_tests.sh).

    python3 tools/gen_label_urf.py out.urf out-ref.npy [--dpi 300]

Two pages of 8-bit gray: a 4 x 6 in label (812 x 1218) and a 4 x 3 in one
(812 x 609), black and white only (a frame, bars, blocks), so the expected
dots do not depend on the driver's dither. The reference is a list of
boolean arrays (True = black).
"""
import struct
import sys

import numpy as np

DPI = 203


def label(w, h, seed):
    img = np.full((h, w), 255, np.uint8)
    img[4:8, 4:w - 4] = 0
    img[h - 8:h - 4, 4:w - 4] = 0
    img[4:h - 4, 4:8] = 0
    img[4:h - 4, w - 8:w - 4] = 0
    rng = np.random.default_rng(seed)
    # a bar code: bars 2 to 8 dots wide
    x = 60
    while x < w - 80:
        bar = int(rng.integers(2, 9))
        img[60:220, x:x + bar] = 0
        x += bar + int(rng.integers(2, 9))
    # address lines: blocks with gaps
    for row in range(5):
        y = 280 + row * 44
        if y + 24 > h - 20:
            break
        x = 60
        while x < w - 200:
            word = int(rng.integers(20, 90))
            img[y:y + 24, x:x + word] = 0
            x += word + 14
    return img


def encode_line(line):
    """one URF line: runs and literals, the white rest as 0x80"""
    out = bytearray()
    n = len(line)
    end = n
    while end and line[end - 1] == 255:
        end -= 1
    x = 0
    while x < end:
        run = 1
        while x + run < end and run < 128 and line[x + run] == line[x]:
            run += 1
        if run > 1:
            out += bytes([run - 1, line[x]])
            x += run
            continue
        lit = 1
        while x + lit < end and lit < 128 and (x + lit + 1 >= end or line[x + lit] != line[x + lit + 1]):
            lit += 1
        if lit == 1:
            out += bytes([0, line[x]])
        else:
            out += bytes([257 - lit]) + bytes(line[x:x + lit])
        x += lit
    if end < n:
        out.append(0x80)
    return bytes(out)


def encode_page(img):
    h, w = img.shape
    # 8 bits, colour space 0 (gray), no duplex, normal quality
    out = bytearray(struct.pack(">BBBB8xIII8x", 8, 0, 0, 4, w, h, DPI))
    y = 0
    while y < h:
        rep = 0
        while y + rep + 1 < h and rep < 255 and np.array_equal(img[y + rep + 1], img[y]):
            rep += 1
        out.append(rep)
        out += encode_line(img[y])
        y += rep + 1
    return bytes(out)


def main():
    global DPI
    if "--dpi" in sys.argv:
        DPI = int(sys.argv[sys.argv.index("--dpi") + 1])
    pages = [label(812, 1218, 1), label(812, 609, 2)]
    with open(sys.argv[1], "wb") as f:
        f.write(b"UNIRAST\0" + struct.pack(">I", len(pages)))
        for p in pages:
            f.write(encode_page(p))
    np.save(sys.argv[2], np.array([p == 0 for p in pages], dtype=object), allow_pickle=True)


if __name__ == "__main__":
    main()

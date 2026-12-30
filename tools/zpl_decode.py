#!/usr/bin/env python3
"""Decodes a ZPL label stream (components/printers/zpl_label.c) the way the
printer reads it, checks it, and renders the labels.

    python3 tools/zpl_decode.py job.prn [--png out.png] [--scale 2]

Prints each label's size, its graphic fields and where the ink is; exits 1
on a malformed stream (anything but the driver's commands, a field outside
the label or over another one, a format never closed). --png writes the
labels side by side, reduced by --scale. --ref compares the labels dot for
dot with the pictures gen_label_urf.py saved.
"""
import argparse
import re
import sys

import numpy as np

DOTS_PER_MM = 8         # 203 dpi
HEAD_DOTS = 832


def fail(msg):
    sys.exit("zpl_decode: " + msg)


def parse(data):
    """-> list of labels: dict(w, h, img (h x w bool, True = black), bitmaps, bytes)
    from ^XA^PW..^LL..^LH0,0, ^FO0,y^GFA,n,n,rowbytes,hex^FS ..., ^XZ"""
    labels = []
    pos = 0
    n = len(data)
    while pos < n:
        m = re.match(rb"\^XA\^PW(\d+)\^LL(\d+)\^LH0,0\r\n", data[pos:pos + 64])
        if not m:
            fail("no ^XA^PW^LL^LH header at offset %d" % pos)
        w, h = int(m.group(1)), int(m.group(2))
        if w > HEAD_DOTS or w < 8 or h < 8:
            fail("^PW%d^LL%d: not a label this printer takes" % (w, h))
        pos += m.end()
        cur = {"w10": round(w * 254 / 203), "h10": round(h * 254 / 203), "w": w, "h": h,
               "img": np.zeros((h, w), bool), "bitmaps": 0, "bytes": 0, "next_y": 0}
        while not data.startswith(b"^XZ\r\n", pos):
            m = re.match(rb"\^FO0,(\d+)\^GFA,(\d+),(\d+),(\d+),", data[pos:pos + 64])
            if not m:
                fail("no ^FO^GFA or ^XZ at offset %d" % pos)
            y, total, total2, rb = (int(v) for v in m.groups())
            start = pos + m.end()
            end = start + 2 * total
            if total != total2 or total % rb or rb != (w + 7) // 8 or data[end:end + 5] != b"^FS\r\n":
                fail("^GFA at offset %d: sizes %d,%d,%d" % (pos, total, total2, rb))
            hexd = data[start:end]
            if re.search(rb"[^0-9A-F]", hexd):
                fail("^GFA at offset %d: not hex" % pos)
            rows = total // rb
            bits = np.unpackbits(np.frombuffer(bytes.fromhex(hexd.decode()), np.uint8).reshape(rows, rb), axis=1) == 1
            if y < cur["next_y"] or y + rows > h:
                fail("^GFA at y %d (%d rows): overlaps or leaves the label" % (y, rows))
            if bits[:, w:].any():
                fail("^GFA at y %d: ink beyond the label's right edge" % y)
            if not bits[0].any() or not bits[-1].any():
                fail("^GFA at y %d: a white first or last row (not trimmed)" % y)
            cur["img"][y:y + rows] = bits[:, :w]
            cur["next_y"] = y + rows
            cur["bitmaps"] += 1
            cur["bytes"] += 2 * total
            pos = end + 5
        pos += 5
        labels.append(cur)
    return labels


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--png")
    ap.add_argument("--scale", type=int, default=2)
    ap.add_argument("--ref", help="expected labels (gen_label_urf.py): must be the same dots")
    a = ap.parse_args()
    data = open(a.file, "rb").read()
    labels = parse(data)
    if not labels:
        fail("no label in the stream")
    if a.ref:
        ref = np.load(a.ref, allow_pickle=True)
        if len(ref) != len(labels):
            fail("%d labels, %d expected" % (len(labels), len(ref)))
        for i, (lb, want) in enumerate(zip(labels, ref)):
            if lb["img"].shape != want.shape or not np.array_equal(lb["img"], want):
                fail("label %d differs from the reference" % (i + 1))
        print("%d labels identical to the reference" % len(labels))
    for i, lb in enumerate(labels):
        img = lb["img"]
        rows = np.flatnonzero(img.any(axis=1))
        cols = np.flatnonzero(img.any(axis=0))
        ink = ("ink rows %d..%d, columns %d..%d, %.1f %% black" %
               (rows[0], rows[-1], cols[0], cols[-1], 100.0 * img.mean())) if len(rows) else "blank"
        print("page %d: %.1f x %.1f mm (%d x %d dots), %d fields, %d bytes, %s" %
              (i + 1, lb["w10"] / 10, lb["h10"] / 10, lb["w"], lb["h"], lb["bitmaps"], lb["bytes"], ink))
    if a.png:
        from PIL import Image
        s = max(1, a.scale)
        gap = 16
        W = sum(lb["w"] for lb in labels) + gap * (len(labels) + 1)
        H = max(lb["h"] for lb in labels) + 2 * gap
        sheet = np.full((H, W), 200, np.uint8)
        x = gap
        for lb in labels:
            sheet[gap:gap + lb["h"], x:x + lb["w"]] = np.where(lb["img"], 0, 255)
            x += lb["w"] + gap
        im = Image.fromarray(sheet)
        if s > 1:
            im = im.resize((W // s, H // s), Image.BOX)
        im.save(a.png)


if __name__ == "__main__":
    main()

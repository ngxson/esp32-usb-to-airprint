#!/usr/bin/env python3
"""Decodes a Brother host-based laser stream (components/printers/brother_hbp.h)
the way the printer reads it, checks its framing, and renders the pages.

    python3 tools/hbp_decode.py job.prn [--png out.png] [--scale 4]

Prints the PJL settings, each page's size and toner coverage; exits 1 on a
malformed stream. --png writes the pages side by side, reduced by --scale.
"""
import argparse
import re
import sys

import numpy as np


def fail(msg):
    sys.exit("hbp_decode: " + msg)


def extra(data, i, v):
    while True:
        b = data[i]
        i += 1
        v += b
        if b != 255:
            return i, v


def decode_line(data, i, end, ref, fresh):
    """One line from data[i:end] onto ref (bytearray); returns the next i."""
    n = len(ref)
    if data[i] == 0xFF:
        ref[:] = bytes(n)
        return i + 1
    if fresh:
        ref[:] = bytes(n)
    edits = data[i]
    i += 1
    pos = 0
    for _ in range(edits):
        c = data[i]
        i += 1
        if c & 0x80:
            off, cnt = (c >> 5) & 3, c & 31
            if off == 3:
                i, off = extra(data, i, off)
            if cnt == 31:
                i, cnt = extra(data, i, cnt)
            pos += off
            cnt += 2
            if pos + cnt > n:
                fail("repeat past the line end")
            ref[pos:pos + cnt] = bytes([data[i]]) * cnt
            i += 1
        else:
            off, cnt = (c >> 3) & 15, c & 7
            if off == 15:
                i, off = extra(data, i, off)
            if cnt == 7:
                i, cnt = extra(data, i, cnt)
            pos += off
            cnt += 1
            if pos + cnt > n:
                fail("replace past the line end")
            ref[pos:pos + cnt] = data[i:i + cnt]
            i += cnt
        pos += cnt
        if i > end:
            fail("line runs past its block")
    return i


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("prn")
    ap.add_argument("--png")
    ap.add_argument("--scale", type=int, default=4)
    ap.add_argument("--width", type=int, help="pixels per line (default: from the PJL paper)")
    a = ap.parse_args()
    data = open(a.prn, "rb").read()

    if data[:128] != bytes(128):
        fail("no 128 NUL bytes at the start")
    m = re.search(rb"@PJL ENTER LANGUAGE = PCL\n\x1bE\x1b&l(\d+)X", data)
    if not m:
        fail("no PJL header ending in ENTER LANGUAGE = PCL, ESC E, ESC &l<n>X")
    pjl = dict(re.findall(rb"@PJL SET (\w+) = (\w+)\n", data[:m.start()]))
    settings = {k.decode(): v.decode() for k, v in pjl.items()}
    print("PJL:", ", ".join("%s=%s" % kv for kv in settings.items()), "copies", m.group(1).decode())
    dpi = 1200 if settings.get("RAS1200MODE") == "TRUE" else int(settings.get("RESOLUTION", 600))
    # as the driver: paper width in 1/100 mm at 600 dpi (doubled for 1200)
    mm100 = {"A4": 21000, "LETTER": 21590}.get(settings.get("PAPER"), 21590)
    width = a.width or mm100 * min(dpi, 600) // 2540 * max(1, dpi // 600)
    # lines at most A4's width (the HL-2140 dropped longer whole lines on Letter)
    if not a.width:
        width = min(width, 4960 * max(1, dpi // 600))
    nbytes = (width + 7) // 8
    try:
        pages = decode_pages(data, m.end(), width, nbytes, dpi)
    except IndexError:
        fail("truncated stream")
    if a.png:
        write_png(pages, a.png, a.scale)


def decode_pages(data, i, width, nbytes, dpi):

    pages = []
    while data.startswith(b"\x1b*b1030m", i):
        i += 8
        ref = bytearray(nbytes)
        rows = []
        while True:
            bm = re.match(rb"(\d+)w\x00", data[i:i + 12])
            if not bm:
                break
            size = int(bm.group(1))
            i += bm.end()
            count = data[i]
            i += 1
            end = i + size - 2
            if not 1 <= count <= 64 or len(rows) % 64 + count > 64:
                fail("block of %d lines at line %d crosses a 64-line band" % (count, len(rows)))
            if size - 2 >= 16350:
                fail("block of %d bytes (limit 16350)" % (size - 2))
            for k in range(count):
                # a line starts a band every 64 lines, and every block starts fresh
                fresh = k == 0
                i = decode_line(data, i, end, ref, fresh)
                rows.append(bytes(ref))
            if i != end:
                fail("block of %d bytes holds %d" % (size - 2, size - 2 - (end - i)))
        if not data.startswith(b"1030M\x0c", i):
            fail("page %d: no 1030M FF at %d" % (len(pages) + 1, i))
        i += 6
        bits = np.unpackbits(np.frombuffer(b"".join(rows), np.uint8).reshape(len(rows), nbytes), axis=1)[:, :width]
        pages.append(bits)
        print("page %d: %d x %d at %d dpi, toner on %.2f %% of the pixels"
              % (len(pages), width, len(rows), dpi, 100.0 * bits.mean()))
    tail = b"\x1b%-12345X@PJL\n@PJL EOJ NAME="
    if not data.startswith(tail, i) or not data.endswith(b"\x1b%-12345X\n"):
        fail("no PJL end of job after the pages")
    if not pages:
        fail("no pages")
    return pages


def write_png(pages, path, s):
    if True:
        from PIL import Image
        imgs = []
        for p in pages:
            h, w = p.shape
            small = p[: h // s * s, : w // s * s].reshape(h // s, s, w // s, s).mean(axis=(1, 3))
            imgs.append(Image.fromarray((255 - small * 255).astype(np.uint8)))
        sheet = Image.new("L", (sum(im.width for im in imgs) + 10 * (len(imgs) - 1), max(im.height for im in imgs)), 128)
        x = 0
        for im in imgs:
            sheet.paste(im, (x, 0))
            x += im.width + 10
        sheet.save(path)
        print("wrote", path)


main()

#!/usr/bin/env python3
"""Decodes an HP PCL3GUI stream (components/printers/hp_pcl3gui.h) the way the
printer reads it, checks its framing, and renders the pages.

    python3 tools/pcl3gui_decode.py job.prn [--png out.png] [--scale 4] [--raw]

Prints the PJL lines, each page's header settings, rows sent / skipped and
where the ink is on the paper; exits 1 on a malformed stream. --png writes
the pages side by side on their paper (A4 or Letter; the raster placed 1/8 in
from the left edge and 60/1000 in + ESC *p#Y from the top, as the Deskjet
2540's PPD has it), reduced by --scale, with the rows that were sent outlined in
gray (white rows at the end of a page are not sent). --raw renders the
raster alone instead.
"""
import argparse
import re
import sys

import numpy as np

UEL = b"\x1b%-12345X"
PAPERS = {26: ("A4", 210.0 / 25.4, 297.0 / 25.4), 2: ("Letter", 8.5, 11.0)}
MECH_OFFSET = 0.060     # in: the first row at ESC *p0Y
LEFT = 0.125            # in: raster column 0


def fail(msg):
    sys.exit("pcl3gui_decode: " + msg)


class Mode10:
    """PCL mode 10 rows against a seed row (pixels as 24-bit ints, blue LSB 0)."""

    def __init__(self, width):
        self.width = width
        self.reset()

    def reset(self):
        self.seed = [0xFFFFFE] * self.width

    def decode(self, data):
        w = self.width
        seed = self.seed
        row = list(seed)
        cache = 0xFFFFFE
        pos = 0
        i = 0
        n = len(data)

        def vli(i):
            total = 0
            while True:
                if i >= n:
                    fail("row data ends inside a count")
                b = data[i]
                i += 1
                total += b
                if b != 255:
                    return i, total

        def pixel(i, x):
            if i >= n:
                fail("row data ends inside a pixel")
            b0 = data[i]
            if b0 & 0x80:
                if i + 2 > n:
                    fail("row data ends inside a pixel")
                d = b0 << 8 | data[i + 1]
                dr = (d >> 10) & 0x1F
                dg = (d >> 5) & 0x1F
                db = d & 0x1F
                dr -= 32 if dr & 0x10 else 0
                dg -= 32 if dg & 0x10 else 0
                db -= 32 if db & 0x10 else 0
                up = seed[x]
                r = ((up >> 16) & 0xFF) + dr
                g = ((up >> 8) & 0xFF) + dg
                b = (up & 0xFF) + 2 * db
                if not (0 <= r <= 255 and 0 <= g <= 255 and 0 <= b <= 255):
                    fail("delta pixel out of range at x=%d" % x)
                return i + 2, r << 16 | g << 8 | b
            if i + 3 > n:
                fail("row data ends inside a pixel")
            v = b0 << 16 | data[i + 1] << 8 | data[i + 2]
            return i + 3, (v << 1) & 0xFFFFFE

        def first(i, src, x):
            nonlocal cache
            if src == 0:
                i, px = pixel(i, x)
                cache = px
                return i, px
            if src == 1:
                if x == 0:
                    fail("west pixel at x=0")
                return i, row[x - 1]
            if src == 2:
                if x + 1 >= w:
                    fail("north-east pixel past the row end")
                return i, seed[x + 1]
            return i, cache

        while i < n:
            cmd = data[i]
            i += 1
            src = (cmd >> 5) & 3
            off = (cmd >> 3) & 3
            cnt = cmd & 7
            if off == 3:
                i, extra = vli(i)
                off += extra
            pos += off
            if cmd & 0x80:      # run
                if pos >= w:
                    fail("run starts past the row end")
                i, px = first(i, src, pos)
                count = cnt + 2
                if cnt == 7:
                    i, extra = vli(i)
                    count += extra
                if pos + count > w:
                    fail("run of %d past the row end at x=%d" % (count, pos))
                row[pos:pos + count] = [px] * count
                pos += count
            else:               # literal
                total = cnt + 1
                k = 1
                while k <= total:
                    if pos >= w:
                        fail("literal past the row end")
                    if k == 1:
                        i, px = first(i, src, pos)
                    else:
                        i, px = pixel(i, pos)
                    row[pos] = px
                    pos += 1
                    # the count goes on after the 8th pixel, then every 255
                    # (each time the count so far is reached: total == k)
                    if k >= 8 and (k - 8) % 255 == 0:
                        if i >= n:
                            fail("row data ends inside a literal count")
                        total += data[i]
                        i += 1
                    k += 1
        self.seed = row
        return row


def parse(data):
    """Splits the stream into tokens: ("pjl", line), ("esc", cmd, value, payload),
    ("ff",)."""
    if not data.startswith(b"\x1bE" + UEL):
        fail("does not start with ESC E, UEL")
    i = 2 + len(UEL)
    pjl = []
    while True:
        e = data.find(b"\n", i)
        if e < 0 or not data.startswith(b"@PJL", i):
            fail("PJL header not ended by @PJL ENTER LANGUAGE=PCL3GUI")
        line = data[i:e].decode("ascii", "replace")
        pjl.append(line)
        i = e + 1
        if line.startswith("@PJL ENTER LANGUAGE"):
            if line != "@PJL ENTER LANGUAGE=PCL3GUI":
                fail("language %r" % line)
            break
    return pjl, i


ESC_RE = re.compile(rb"\x1b([!-/])([`-~])([+-]?\d*)([@-^`-~])")


def tokens(data, i):
    """PCL commands from data[i:]: yields (offset, key, value, payload) with key
    such as "*bW", or (offset, "FF") / (offset, "E") / (offset, "UEL")."""
    n = len(data)
    while i < n:
        if data[i] == 0x0C:
            yield i, "FF", None, None
            i += 1
            continue
        if data.startswith(UEL, i):
            yield i, "UEL", None, None
            i += len(UEL)
            continue
        if data.startswith(b"\x1bE", i):
            yield i, "E", None, None
            i += 2
            continue
        m = ESC_RE.match(data, i)
        if not m:
            if data[i] == 0x1B and n - i < 16:
                fail("truncated stream (a command cut at %d)" % i)
            fail("unknown bytes at %d: %r" % (i, data[i:i + 16]))
        par, group, val, term = m.groups()
        i = m.end()
        # combined commands (lowercase terminator) are not used by hpcups
        if term.islower():
            fail("combined PCL command at %d" % m.start())
        key = (par + group + term).decode()
        v = int(val) if val not in (b"", b"+", b"-") else 0
        payload = None
        if term == b"W":
            payload = data[i:i + v]
            if len(payload) != v:
                fail("truncated %s data at %d" % (key, m.start()))
            i += v
        yield m.start(), key, v, payload


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("prn")
    ap.add_argument("--png")
    ap.add_argument("--scale", type=int, default=4)
    ap.add_argument("--raw", action="store_true", help="render the raster only, not on the paper")
    a = ap.parse_args()
    pages = decode(open(a.prn, "rb").read())
    if a.png:
        write_png(pages, a.png, a.scale, a.raw)


def decode(data):
    """The pages of a stream: [(header settings, RGB image of the rows sent)];
    exits on a malformed stream."""
    pjl, i = parse(data)
    print("PJL:", "; ".join(pjl))

    pages = []
    hdr = {}
    raster = None
    mode10 = None
    rows = []
    stats = {}
    ended = False
    expect = ["&lH", "&lM", "&lA", "*oM", "*oW", "*gW", "&uD", "*tR", "*rS", "&lH", "*rA", "*pY"]
    seen = []
    for at, key, v, payload in tokens(data, i):
        if ended:
            fail("data after the end of the job at %d" % at)
        if key == "E":
            if raster is not None or seen:
                fail("ESC E inside a page at %d" % at)
            continue
        if key == "UEL":
            if raster is not None or seen:
                fail("UEL inside a page at %d" % at)
            ended = True
            continue
        if raster is None:
            # the page header, in hpcups' order
            if key == "FF":
                fail("FF outside a page at %d" % at)
            if len(seen) >= len(expect) or key != expect[len(seen)]:
                fail("page %d header: %s at %d, expected %s" % (len(pages) + 1, key, at,
                                                                expect[len(seen)] if len(seen) < len(expect) else "rows"))
            seen.append(key)
            if key == "&lH" and len(seen) == 1:
                hdr["source"] = v
            elif key == "&lH":
                if v != -2:
                    fail("ESC &l%dH where the media preload ESC &l-2H belongs" % v)
            elif key == "&lM":
                hdr["media"] = v
            elif key == "&lA":
                hdr["paper"] = v
            elif key == "*oM":
                hdr["quality"] = v
            elif key == "*oW":
                if len(payload) != 5 or payload[:3] != b"\x0d\x03\x00":
                    fail("media subtype %r" % payload)
                hdr["subtype"] = payload[3] << 8 | payload[4]
            elif key == "*gW":
                p = payload
                if len(p) != 12 or p[:4] != b"\x06\x07\x00\x01" or p[8:] != b"\x0a\x01\x20\x01":
                    fail("configure raster data %r (expected format 6, RGB, mode 10, 32 bits)" % p)
                hdr["dpi"] = (p[4] << 8 | p[5], p[6] << 8 | p[7])
            elif key == "&uD":
                hdr["unit"] = v
            elif key == "*tR":
                hdr["res"] = v
            elif key == "*rS":
                hdr["width"] = v
            elif key == "*rA":
                if v != 1:
                    fail("ESC *r%dA" % v)
            elif key == "*pY":
                hdr["top"] = v
                if hdr["dpi"][0] != hdr["dpi"][1] or hdr["unit"] != min(hdr["dpi"]) or hdr["res"] != hdr["dpi"][1]:
                    fail("resolutions disagree: %r" % hdr)
                raster = hdr
                mode10 = Mode10(hdr["width"])
                rows = []
                stats = {"sent": 0, "skips": 0, "skipped": 0, "same": 0, "bytes": 0}
                print("page %d: source %d, media %d/%d, paper %d (%s), quality %d, %d x %d dpi, width %d, top %d"
                      % (len(pages) + 1, hdr["source"], hdr["media"], hdr["subtype"], hdr["paper"],
                         PAPERS.get(hdr["paper"], ("?",))[0], hdr["quality"], hdr["dpi"][0], hdr["dpi"][1],
                         hdr["width"], hdr["top"]))
            continue
        # inside the raster
        if key == "*bW":
            rows.append(mode10.decode(payload))
            stats["sent"] += 1
            stats["same"] += v == 0
            stats["bytes"] += v
        elif key == "*bY":
            if v <= 0:
                fail("ESC *b%dY" % v)
            mode10.reset()
            rows.extend([None] * v)
            stats["skips"] += 1
            stats["skipped"] += v
        elif key == "*rC":
            mode10.reset()
            raster["ended"] = True
        elif key == "FF":
            if not raster.get("ended"):
                fail("FF without ESC *rC at %d" % at)
            pages.append(finish_page(raster, rows, stats))
            raster = None
            seen = []
            hdr = {}
        else:
            fail("unexpected %s inside the raster at %d" % (key, at))
    if raster is not None or seen:
        fail("stream ends inside a page")
    if not ended:
        fail("no ESC E, UEL at the end")
    if not data.endswith(b"\x1bE" + UEL):
        fail("does not end with ESC E, UEL")
    if not pages:
        fail("no pages")
    return pages


def finish_page(hdr, rows, stats):
    w = hdr["width"]
    img = np.full((len(rows), w, 3), 255, np.uint8)
    for y, r in enumerate(rows):
        if r is not None:
            px = np.array(r, np.uint32)
            img[y, :, 0] = px >> 16
            img[y, :, 1] = (px >> 8) & 0xFF
            img[y, :, 2] = px & 0xFF
    dpi = hdr["dpi"][1]
    ink = (img < 254).any(axis=2)       # blue's LSB is not sent
    print("  %d rows: %d sent (%d equal to the seed, %d bytes of mode 10), %d white in %d skips"
          % (len(rows), stats["sent"], stats["same"], stats["bytes"], stats["skipped"], stats["skips"]))
    if ink.any():
        ys, xs = np.nonzero(ink)
        x0 = LEFT * 25.4 + xs.min() * 25.4 / dpi
        x1 = LEFT * 25.4 + (xs.max() + 1) * 25.4 / dpi
        y0 = (MECH_OFFSET + hdr["top"] / dpi) * 25.4 + ys.min() * 25.4 / dpi
        y1 = (MECH_OFFSET + hdr["top"] / dpi) * 25.4 + (ys.max() + 1) * 25.4 / dpi
        print("  ink on %.2f %% of the raster, from %.1f to %.1f mm across, %.1f to %.1f mm down the paper"
              % (100.0 * ink.mean(), x0, x1, y0, y1))
    else:
        print("  no ink")
    return hdr, img


def write_png(pages, path, s, raw):
    from PIL import Image, ImageDraw
    imgs = []
    for hdr, img in pages:
        dpi = hdr["dpi"][1]
        if raw:
            sheet = img
        else:
            name, pw, ph = PAPERS.get(hdr["paper"], ("?", 8.5, 11.0))
            W, H = int(round(pw * dpi)), int(round(ph * dpi))
            sheet = np.full((H, W, 3), 255, np.uint8)
            x0 = int(round(LEFT * dpi))
            y0 = int(round(MECH_OFFSET * dpi)) + hdr["top"]
            h, w = img.shape[:2]
            h, w = min(h, H - y0), min(w, W - x0)
            sheet[y0:y0 + h, x0:x0 + w] = img[:h, :w]
        h, w = sheet.shape[:2]
        small = sheet[: h // s * s, : w // s * s].reshape(h // s, s, w // s, s, 3).mean(axis=(1, 3))
        im = Image.fromarray(small.astype(np.uint8))
        if not raw:
            d = ImageDraw.Draw(im)
            x0 = LEFT * dpi / s
            y0 = (MECH_OFFSET * dpi + hdr["top"]) / s
            d.rectangle([x0 - 1, y0 - 1, x0 + img.shape[1] / s, y0 + img.shape[0] / s], outline=(160, 160, 160))
        imgs.append(im)
    sheet = Image.new("RGB", (sum(im.width for im in imgs) + 10 * (len(imgs) - 1), max(im.height for im in imgs)),
                      (128, 128, 128))
    x = 0
    for im in imgs:
        sheet.paste(im, (x, 0))
        x += im.width + 10
    sheet.save(path)
    print("wrote", path)


if __name__ == "__main__":
    main()

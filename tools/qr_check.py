#!/usr/bin/env python3
"""Checks the status screen's QR codes (components/oled/qr.c).

    python3 tools/qr_check.py host/oled_host [screen.pbm ...]

Every test text is encoded by `oled_host qr` and must be, module for
module, the code the Python `qrcode` package makes of it with one of the
eight masks (the same version, level L). With OpenCV installed, each code
and each screen (a P4 file from `oled_host render`, a 1 bit = a lit pixel)
is also read back by its QR detector. Skips what it has no package for.
"""
import subprocess
import sys

TEXTS = ["a", "http://10.0.0.5/", "http://192.168.2.173/", "http://192.168.100.100/", "http://espairprint.local/",
         "x" * 17, "y" * 18, "z" * 32, "Z" * 33, "0" * 53, "http://espairprint-office-2.local/",
         "caf\u00e9 \u20ac", "HTTP://EXAMPLE.COM/A?B=C&D=E", "12345678901234567", "HELLO WORLD", "\x7f\x01 mixed \\ bytes ~"]


def ours(host, text):
    out = subprocess.run([host, "qr", text], capture_output=True, text=True, check=True).stdout.split()
    return [[c == "1" for c in row] for row in out]


def main():
    host, screens = sys.argv[1], sys.argv[2:]
    try:
        import qrcode
    except ImportError:
        qrcode = None
    try:
        import cv2
        import numpy as np
    except ImportError:
        cv2 = None
    if not qrcode and not cv2:
        print("qr_check: neither qrcode nor OpenCV installed, skipped")
        return
    same = read = 0
    for text in TEXTS:
        m = ours(host, text)
        if any(len(r) != len(m) for r in m):
            sys.exit("qr_check: %r: not square" % text)
        if qrcode:
            hit = None
            for mask in range(8):
                q = qrcode.QRCode(version=(len(m) - 17) // 4, error_correction=qrcode.constants.ERROR_CORRECT_L,
                                  mask_pattern=mask, border=0)
                q.add_data(qrcode.util.QRData(text.encode(), mode=qrcode.util.MODE_8BIT_BYTE), optimize=0)
                q.make(fit=False)
                if q.get_matrix() == m:
                    hit = mask
            if hit is None:
                sys.exit("qr_check: %r differs from the reference encoder with every mask" % text)
            same += 1
        if cv2:
            img = np.where(np.array(m), 0, 255).astype(np.uint8)
            img = np.pad(np.kron(img, np.ones((8, 8), np.uint8)), 32, constant_values=255)
            got = cv2.QRCodeDetector().detectAndDecode(img)[0]
            if got.encode() != text.encode():
                sys.exit("qr_check: %r read back as %r" % (text, got))
            read += 1
    shown = []
    for path in screens if cv2 else []:
        with open(path, "rb") as f:
            magic, dims, data = f.readline(), f.readline().split(), f.read()
        w, h = int(dims[0]), int(dims[1])
        if magic.strip() != b"P4":
            sys.exit("qr_check: %s is not a P4 file" % path)
        bits = np.unpackbits(np.frombuffer(data, np.uint8).reshape(h, (w + 7) // 8), axis=1)[:, :w]
        # as a camera sees the screen: lit pixels bright, 6 times larger, a dark bezel around
        img = np.pad(np.kron(bits * 255, np.ones((6, 6), np.uint8)).astype(np.uint8), 24, constant_values=0)
        got = cv2.QRCodeDetector().detectAndDecode(img)[0]
        if not got:
            sys.exit("qr_check: no QR code read from %s" % path)
        shown.append(got)
    print("qr: %d codes identical to the reference encoder, %d read back by OpenCV%s" %
          (same, read, "; screens: " + ", ".join(shown) if shown else ""))


if __name__ == "__main__":
    main()

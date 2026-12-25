"""Run after make -C host. Optionally pass the Epson 1.8.10 filter executable."""

from pathlib import Path
from struct import pack, pack_into
import subprocess as sp
import sys, random, os, hashlib, socket, time, tempfile, http.client
from contextlib import contextmanager

host = Path(__file__).resolve().parents[1] / "host/rastertoprinter"
ref = str(Path(sys.argv[1]).resolve()) if len(sys.argv) > 1 else None
u32 = lambda n: pack(">I", n)
# SHA-256 of Epson ESC/P-R 1.8.10 output, indexed by media, bytes/pixel, input dpi.
GOLDEN = {
    (
        "Letter",
        1,
        300,
    ): "2f1913f679a95aeb3b926bdca2c1727df47d38606d99df72976948ac4fba70a2",
    (
        "Letter",
        1,
        600,
    ): "91bca45d661b8396c7bb91364561b7961818b73e0eb634216e2ce9d4cb1eaf6e",
    (
        "Letter",
        3,
        300,
    ): "24a2d157d7173a595f7a81a06b3878fd74f8098b30c6c51aa9e8342ecc234b44",
    (
        "Letter",
        3,
        600,
    ): "8d7b198611cf03cb2c93161b88b8038d255c6f127133f5458bfa7ebd3f060b20",
    ("A4", 1, 300): "1314547756c8c9ef58438408bbb6323a2dc81baecca5030f7d40b04c1663924d",
    ("A4", 1, 600): "f3375834bbe338522a430a6037e23a07da03797c96ad039c4e610b363c2b4785",
    ("A4", 3, 300): "0c6125fa4fbae7604f244a55a18ff4af1cb7db4f87b531739bcc6b6bca04bb95",
    ("A4", 3, 600): "af104cde31cec51e91c1badf6d15d3c522246d4937356c5fd8462c69f53c80fe",
}


def literal(line, bpp):
    s = bytearray()
    for i in range(0, len(line), 128 * bpp):
        p = line[i : i + 128 * bpp]
        n = len(p) // bpp
        s.append(257 - n if n > 1 else 0)
        s.extend(p)
    return bytes(s)


def case(letter, bpp, dpi, pwg=False):
    media = "Letter" if letter else "A4"
    W, H = (2976, 3876) if letter else (2892, 4125)
    w, h = (2550, 3300) if letter else (2480, 3508)
    w *= dpi // 300
    h *= dpi // 300
    if pwg:
        head = bytearray(1796)
        for i, n in [
            (276, dpi),
            (280, dpi),
            (372, w),
            (376, h),
            (384, 8),
            (388, bpp * 8),
            (392, w * bpp),
            (400, 19 if bpp == 3 else 18),
            (420, bpp),
        ]:
            pack_into(">I", head, i, n)
        doc = b"RaS2" + head
    else:
        head = bytearray(32)
        head[:4] = bytes([8 * bpp, int(bpp == 3), 1, 4])
        pack_into(">III", head, 12, w, h, dpi)
        doc = b"UNIRAST\0" + u32(1) + head
    raw = bytearray(b"\xff" * (W * H * bpp))
    rng = random.Random(4827)
    photo = bytes(rng.randrange(256) for _ in range(w * bpp))
    bars = b"\xff" * bpp * 300 + b"\x01\x80\x33"[:bpp] * 105 + b"\xff" * bpp * (w - 405)
    y = 0
    for count, pixels in [
        (100, None),
        (8, bars),
        (4, photo),
        (h - 212, None),
        (100, bars),
    ]:
        if pixels:
            target = b"".join(
                pixels[x * bpp : (x + 1) * bpp]
                for x in (int((i + 42.5) * dpi / 360) for i in range(W))
            )
            for i in range(H):
                if y <= int((i + 42.5) * dpi / 360) < y + count:
                    raw[i * W * bpp : (i + 1) * W * bpp] = target
            line = literal(pixels, bpp)
        else:
            line = (bytes([127]) + b"\xff" * bpp) * (w // 128)
            if w % 128:
                line += bytes([w % 128 - 1]) + b"\xff" * bpp
        y += count
        while count:
            n = min(count, 256)
            doc += bytes([n - 1]) + line
            count -= n
    out = (
        sp.check_output(
            [
                ref,
                "ET-2400",
                str(W),
                str(H),
                "360",
                "COLOR" if bpp == 3 else "MONO",
                media,
                "PLAIN_NORMAL",
                "None",
                "Auto",
                "0",
                "0",
                "0",
                "Off",
            ],
            input=b"\1\1" + raw,
        )
        if ref
        else None
    )
    fmt = b"image/pwg-raster" if pwg else b"image/urf"
    got = convert(doc)
    if ref and got != out:
        idx = next(
            (i for i, (x, y) in enumerate(zip(got, out)) if x != y),
            min(len(got), len(out)),
        )
        raise AssertionError(
            (idx, len(got), len(out), got[idx : idx + 40], out[idx : idx + 40])
        )
    assert hashlib.sha256(got).hexdigest() == GOLDEN[media, bpp, dpi]
    print("PASS", media, bpp, dpi, fmt.decode(), len(got))
    return doc, got


def convert(doc):
    return sp.check_output(
        [host, "1", "test", "sheet", "1", ""],
        input=doc,
        env=dict(os.environ, PRINTER_DRIVER="epson-et2400"),
    )


@contextmanager
def server():
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "out"
        out.mkdir()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = {k: v for k, v in os.environ.items() if not k.startswith("WEBDAV_")}
        with sp.Popen(
            [host.with_name("airprint_host"), str(port)],
            cwd=tmp,
            env=dict(env, PRINTER_DRIVER="epson-et2400"),
        ) as p:
            try:
                for _ in range(100):
                    if p.poll() is not None:
                        raise RuntimeError("server exited")
                    try:
                        with socket.create_connection(("127.0.0.1", port), timeout=1):
                            break
                    except OSError:
                        time.sleep(0.05)
                yield port, out
            finally:
                p.terminate()


def attr(tag, name, data):
    name = name.encode()
    return bytes([tag]) + pack(">H", len(name)) + name + pack(">H", len(data)) + data


def request(port, op, doc=b"", chunked=False):
    body = (
        pack(">BBHI", 2, 0, op, 11)
        + b"\1"
        + attr(71, "attributes-charset", b"utf-8")
        + attr(72, "attributes-natural-language", b"en")
        + attr(69, "printer-uri", f"ipp://127.0.0.1:{port}/ipp/print".encode())
    )
    if doc:
        body += attr(
            73,
            "document-format",
            b"image/urf" if doc[:4] == b"UNIR" else b"image/pwg-raster",
        )
    body += b"\3" + doc
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=15)
    try:
        payload = (
            (body[i : i + 711] for i in range(0, len(body), 711)) if chunked else body
        )
        conn.request(
            "POST",
            "/ipp/print",
            payload,
            {"Content-Type": "application/ipp"},
            encode_chunked=chunked,
        )
        response = conn.getresponse()
        data = response.read()
        assert response.status == 200 and data[2:8] == b"\0\0" + u32(11), (
            response.status,
            data[:120],
        )
        return data
    finally:
        conn.close()


if __name__ == "__main__":
    with server() as (port, output):
        attrs = request(port, 11)
        for field in [
            b"Epson ET-2400",
            b"RS300-600",
            b"SRGB24",
            b"na_letter_8.5x11in",
            b"iso_a4_210x297mm",
            b"image/urf",
        ]:
            assert field in attrs, field
        print("PASS Get-Printer-Attributes")
        count = 0
        for letter in [True, False]:
            for bpp in [1, 3]:
                for dpi in [300, 600]:
                    for pwg in [True, False]:
                        doc, out = case(letter, bpp, dpi, pwg)
                        request(port, 2, doc, pwg)
                        count += 1
                        assert (output / f"job-{count}.prn").read_bytes() == out
        both = doc[:8] + u32(2) + doc[12:] * 2
        assert convert(both) == out * 2
        request(port, 2, both, True)
        assert (output / f"job-{count+1}.prn").read_bytes() == out * 2
        print("PASS 16 IPP Print-Job comparisons and one two-page job")

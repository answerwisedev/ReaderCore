"""Pixel probes for the reference renderer. Only the Python standard library is required."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib


def read_png(path):
    """Return pixel(x, y) -> (R, G, B, A) for an 8-bit non-interlaced RGB or RGBA PNG."""
    data = Path(path).read_bytes()
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("Invalid PNG header")
    at = 8
    image = bytearray()
    while at < len(data):
        size, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + size]
        at += size + 12
        if kind == b"IHDR":
            w, h, depth, color, compression, method, interlace = struct.unpack(">IIBBBBB", body)
            if (depth, compression, method, interlace) != (8, 0, 0, 0) or color not in (2, 6):
                raise ValueError("Unsupported PNG format")
            channels = 4 if color == 6 else 3
        elif kind == b"IDAT":
            image.extend(body)
        elif kind == b"IEND":
            break
    raw = zlib.decompress(image)
    stride = w * channels
    if len(raw) != h * (stride + 1):
        raise ValueError("Unexpected PNG scanline length")
    rows = []
    previous = bytes(stride)
    for start in range(0, len(raw), stride + 1):
        mode = raw[start]
        row = bytearray(raw[start + 1:start + 1 + stride])
        if mode > 4:
            raise ValueError("Invalid PNG filter")
        if mode:
            for i, delta in enumerate(row):
                left = row[i - channels] if i >= channels else 0
                up = previous[i]
                if mode == 1:
                    prediction = left
                elif mode == 2:
                    prediction = up
                elif mode == 3:
                    prediction = (left + up) // 2
                else:
                    corner = previous[i - channels] if i >= channels else 0
                    pa, pb, pc = abs(up - corner), abs(left - corner), abs(left + up - 2 * corner)
                    prediction = left if pa <= pb and pa <= pc else up if pb <= pc else corner
                row[i] = (delta + prediction) & 255
        rows.append(row)
        previous = row

    def pixel(x, y):
        if not (0 <= x < w and 0 <= y < h):
            raise IndexError((x, y))
        i = int(x) * channels
        row = rows[int(y)]
        return row[i], row[i + 1], row[i + 2], row[i + 3] if channels == 4 else 255
    return pixel


DOCUMENT = """<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><meta charset="utf-8" /><title>Paint</title>
<style>
body { margin: 0; padding: 20px; }
div { width: 100px; height: 100px; }
#quad { background-image: conic-gradient(from 90deg at 30px 60px,
        red 0deg, red 90deg, blue 90deg, blue 180deg, lime 180deg, lime 270deg, yellow 270deg); }
#fade { background-image: conic-gradient(red 0deg, rgba(0,0,255,0) 180deg, red 360deg); }
#repeat { background-image: repeating-conic-gradient(red 0deg, red 45deg, blue 45deg, blue 90deg);
          border-radius: 50%; }
#box { width: 60px; height: 60px; margin-top: 20px; box-shadow: 90px 0 12px rgba(0,0,255,.5); }
#inner { width: 80px; height: 60px; margin-top: 20px; box-shadow: inset 0 0 12px red; }
#ink { font: 28px/1.4 "Source Serif 4"; text-decoration: underline solid #000 2px;
       text-shadow: 100px 0 6px blue; }
</style></head>
<body><div id="quad"></div><div id="fade"></div><div id="repeat"></div><div id="box"></div>
<div id="inner"></div><div id="ink">HHHH</div></body>
</html>"""


def render(exe, directory, html, width, height):
    source = directory / "input.xhtml"
    source.write_text(html, encoding="utf-8")
    for mode in ("direct", "cache"):
        output = directory / (mode + ".png")
        report = directory / (mode + ".json")
        flags = ["--cache-replay"] if mode == "cache" else []
        subprocess.run([exe, source, "--width", str(width), "--height", str(height),
                        "--output", output, "--json", report, *flags], check=True)
        scene = json.loads(report.read_bytes())
        if scene["warnings"] or scene["missingGlyphs"]:
            raise AssertionError((scene["warnings"], scene["missingGlyphs"]))
    if (directory / "direct.png").read_bytes() != output.read_bytes():
        raise AssertionError("Paint changed after cache replay")
    return read_png(output), scene


def check_hard_stops(exe, directory):
    # Equal offsets are a discontinuity. The last color there must start
    # the next interval, including when it is completely transparent.
    html = """<!DOCTYPE html><html><head><style>
    body { margin: 0; }
    div { width: 120px; height: 72px; }
    #grid { color: blue; background-size: 20px 24px;
      background-image: linear-gradient(currentColor 1px, transparent 1px),
                        linear-gradient(to right, currentColor 1px, transparent 1px); }
    #ring { background-image: radial-gradient(circle 30px at center,
            red 40%, lime 40%, blue 40%, blue 80%, white 80%); }
    </style></head><body><div id="grid"></div><div id="ring"></div></body></html>"""
    pixel, _ = render(exe, directory, html, 144, 160)
    red, blue, white = (255, 0, 0, 255), (0, 0, 255, 255), (255, 255, 255, 255)
    for y in range(72):
        for x in range(120):
            expected = blue if x % 20 == 0 or y % 24 == 0 else white
            if pixel(x, y) != expected:
                raise AssertionError(f"Hard-stop grid at ({x}, {y}): {pixel(x, y)} != {expected}")
    for radius, expected in ((8, red), (16, blue), (26, white)):
        actual = pixel(60 + radius, 108)
        if any(abs(a - b) > 1 for a, b in zip(actual, expected)):
            raise AssertionError(f"Hard-stop ring at radius {radius}: {actual} != {expected}")


def check_glyph_batches(exe, directory):
    # Negative letter spacing deliberately overlaps adjacent outlines. Painting
    # each independently would composite their antialiasing twice. The second
    # line has separated glyphs and a mark. Keep a fractional clipped origin.
    html = """<!DOCTYPE html><html lang="en"><head><style>
    body { margin:0; padding:0; }
    div { font:60px/1.25 serif; margin-left:-3.3px; color:black; }
    #joined { letter-spacing:-24px; }
    </style></head><body>
    <div id="joined">HHHHHHHHH</div><div>AVAWAYf&#x301;ffi</div>
    </body></html>"""
    width, height = 440, 160
    opaque, scene = render(exe, directory, html, width, height)
    # The near-opaque command keeps the original single-path winding and
    # should differ from opaque black by at most alpha rounding.
    reference, other = render(exe, directory,
                              html.replace("color:black", "color:rgba(0,0,0,.996)"), width, height)
    if scene["text"] != other["text"]:
        raise AssertionError("Glyph positions or source ranges changed with opacity")
    if not any(t["text"] == "HHHHHHHHH" and t["originX"] < 0 and
               len(t["runs"]) == 1 and len(t["runs"][0]["glyphs"]) == 9
               for t in scene["text"]):
        raise AssertionError("Expected a single overlapping run with a clipped origin")
    for y in range(height):
        for x in range(width):
            if abs(opaque(x, y)[0] - reference(x, y)[0]) > 2:
                raise AssertionError(f"Unexpected glyph coverage at ({x}, {y})")


def check_svg_text(exe, directory):
    # No paths or HTML text. A missing SVG font loader leaves a white page.
    fonts = Path(__file__).resolve().parents[2] / "conformance/multilingual/fonts"
    (directory / "sea.otf").write_bytes((fonts / "ReaderTestJP-Regular.otf").read_bytes())
    label = """<svg xmlns="http://www.w3.org/2000/svg" width="200" height="48" viewBox="0 0 200 48">
    <text x="4" y="36" font-family="Missing, Sea" font-size="32" fill="blue">海辺</text>
    </svg>"""
    nested = """<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
        width="200" height="48" viewBox="0 0 200 48">
    <image xlink:href="label.svg" width="200" height="48"/>
    </svg>"""
    (directory / "label.svg").write_text(label, encoding="utf-8")
    (directory / "nested.svg").write_text(nested, encoding="utf-8")
    html = """<!DOCTYPE html>
    <html xmlns="http://www.w3.org/1999/xhtml">
    <head><meta charset="utf-8"/><title>SVG text</title><style>
    @font-face { font-family: Sea; src: url('sea.otf'); }
    body { margin: 0; }
    img, svg { display: block; width: 200px; height: 48px; }
    </style></head><body>
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="48" viewBox="0 0 200 48">
        <text x="4" y="36" font-size="32" fill="red">Notes</text>
    </svg>
    <img src="label.svg" alt="Station"/><img src="nested.svg" alt="Nested"/></body></html>"""
    pixel, _ = render(exe, directory, html, 240, 160)
    if sum(pixel(x, y)[1] < 128 and pixel(x, y)[0] == 255 for y in range(48) for x in range(200)) < 250:
        raise AssertionError("Inline SVG lost default-font text")
    # These two full-width ideographs would be identical .notdef boxes if
    # the loader used the Latin fallback before trying the second family.
    if sum(pixel(x, y) != pixel(x + 32, y) for y in range(48, 96) for x in range(4, 36)) < 200:
        raise AssertionError("External SVG lost its @font-face family")
    if any(pixel(x, y) != pixel(x, y + 48) for y in range(48, 96) for x in range(200)):
        raise AssertionError("Nested SVG text differs from the linked SVG")


def check(exe, directory):
    pixel, scene = render(exe, directory, DOCUMENT, 256, 640)
    red, blue, white = (255, 0, 0), (0, 0, 255), (255, 255, 255)

    def expect(x, y, rgb, tolerance=0):
        actual = pixel(x, y)
        if actual[3] != 255 or any(abs(a - b) > tolerance for a, b in zip(actual, rgb)):
            raise AssertionError(f"pixel ({x}, {y}) was {actual}, expected {rgb} ± {tolerance}")

    # Off-center origin, clockwise rotation and duplicate stops.
    expect(49, 79, (0, 255, 0))
    expect(50, 79, (255, 255, 0))
    expect(49, 80, blue)
    expect(50, 80, red)
    # A transparent blue end stop must not introduce blue or black into the fade.
    expect(70, 130, red, 3)
    expect(110, 170, (255, 128, 128), 3)
    expect(70, 210, white, 3)
    expect(21, 221, white)
    expect(80, 230, red)
    expect(110, 260, blue)
    expect(110, 280, red)
    # A half-transparent blue shadow fades outwards. Check the gradient
    # and channel relationships without prescribing a particular blur kernel.
    shadow = [pixel(x, 370) for x in (140, 110, 104, 80)]
    if not (shadow[0][0] < shadow[1][0] < shadow[2][0] < shadow[3][0] and
            all(r == g and b == a == 255 for r, g, b, a in shadow)):
        raise AssertionError(f"Unexpected shadow falloff: {shadow}")
    expect(19, 450, white)
    edge, inner, center = (pixel(x, 450) for x in (20, 26, 60))
    if not (edge[1] < inner[1] < center[1] and edge[0] == inner[0] == 255):
        raise AssertionError("Inset shadow did not fade towards the center")

    # Compare the shadow under the text with and without the underline.
    # Use the glyph bounds from this run, allowing the font metrics to vary.
    run = scene["text"][0]
    other, _ = render(exe, directory, DOCUMENT.replace("underline solid #000 2px", "none"), 256, 640)
    start_x = int(run["x"] + 100)  # author text-shadow offset
    end_x = int(start_x + run["width"])
    baseline = int(run["baseline"])
    ink = [pixel(x, y) for x in range(start_x, end_x)
           for y in range(int(run["y"]), baseline)]
    if not any(0 < r == g < b == 255 for r, g, b, _ in ink):
        raise AssertionError("Missing blue glyph shadow")
    if not any(pixel(x, y)[0] < other(x, y)[0] for x in range(start_x, end_x)
               for y in range(baseline, int(run["y"] + run["height"]))):
        raise AssertionError("Missing decoration shadow")

    # Span multiple effect tiles. Clipping the mask before blurring would
    # lighten a seam at each tile boundary. Opacity applies to the whole group.
    wide = """<!DOCTYPE html>
    <html xmlns="http://www.w3.org/1999/xhtml"><head><title>Seams</title><style>
    body { margin:0; padding:20px; }
    div { opacity:.5; width:1100px; height:40px; box-shadow:0 60px 16px red;
          background-image:conic-gradient(at 1024px 20px, red 0deg, red 180deg,
                                          blue 180deg, blue 360deg); }
    </style></head><body><div></div></body></html>"""
    pixel, _ = render(exe, directory, wide, 1160, 160)
    expect(1043, 39, (127, 127, 255), 1)
    expect(1044, 39, (255, 127, 127), 1)
    if not pixel(500, 100)[1] < pixel(500, 80)[1] < pixel(500, 70)[1]:
        raise AssertionError("Missing blur across the shadow boundary")
    for x in range(1000, 1060):
        for y in (77, 80, 88, 100, 119):
            if pixel(x, y) != pixel(500, y):
                raise AssertionError(f"Unexpected blur seam at ({x}, {y})")
    check_hard_stops(exe, directory)
    check_glyph_batches(exe, directory)
    check_svg_text(exe, directory)
    print("Verified gradients, shadows, clipping, opacity, tile boundaries, glyphs and SVG text.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: test_paint.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(sys.argv[1]).resolve(), Path(tmp))

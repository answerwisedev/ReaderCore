"""Render pinned W3C EPUB books and check individual fixed-layout observations."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
import time
from urllib.request import urlopen
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED, ZIP_STORED

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "examples/render"))
from test_paint import read_png


COMMIT = "41a08f90ec71ae3d57bce69f1c69949f884bdca5"
DIGEST = "7b3825117bd095f347a11d49e82046d6582a0fc1ae41da76dcdef3e91d054a37"
BASE = f"https://raw.githubusercontent.com/w3c/epub-tests/{COMMIT}/tests"
ICB = "lay-pp-xhtml-icb"
SVG = "lay-pp-svg-icb_multi"
OVERRIDE = "lay-pp-spine-overrides_behave-as-global"
# OPF belongs-to-collection=deprecated at this revision. Kept for EPUB 3.3.
HISTORICAL = ("fxl-page-spread-break", "fxl-page-spread-center", "lay-fxl-orientation-landscape",
              "lay-fxl-spread-both", "lay-fxl-spread-landscape")
SPREADS = ("lay-pp-page-spread-left", "lay-pp-page-spread-right", "lay-pp-page-spread-combined",
           "lay-pp-layout-pre-paginated-spreads", "lay-pp-spread-none", *HISTORICAL)
BOOKS = sorted([ICB + tail for tail in ("", "_invalid_meta", "_multi", "_multi_declarations",
                                        "_repeated-in-meta", "_units")] +
               [SVG, OVERRIDE, OVERRIDE + "-bis", *SPREADS])
WIDE, TALL = (1200, 800), (800, 1200)
RED, WHITE = (255, 0, 0), (255, 255, 255)


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def files(name):
    yield "mimetype"
    yield "META-INF/container.xml"
    for leaf in ("package.opf", "nav.xhtml", "fixed.css", "fonts/STIXTwoText-Regular.otf"):
        yield "EPUB/" + leaf
    if name in SPREADS:
        yield "EPUB/fonts/le-murmure.otf"
    count = 4 if name in SPREADS or name == ICB else 3 if name in (SVG, OVERRIDE + "-bis") else 2
    for i in range(1, count + 1):
        ext = "svg" if name == SVG and i > 1 else "xhtml"
        yield f"EPUB/page_{i:03}.{ext}"


def download(relative):
    for attempt in range(3):
        try:
            with urlopen(f"{BASE}/{relative}", timeout=25) as response:
                data = response.read(1024 * 1024)
                require(0 < len(data) < 1024 * 1024, f"Unexpected download size for {relative}")
                return data
        except OSError:
            if attempt == 2:
                raise
            time.sleep(attempt + 1)


def prepare(out, fixtures):
    root = fixtures if fixtures else out / "fixtures"
    if not fixtures or (root / "tests").is_dir():
        root = root / "tests"
    paths = [f"{name}/{rel}" for name in BOOKS for rel in sorted(files(name))]
    content, uncached = {}, []
    for path in paths:
        source = root / path
        if fixtures or source.exists():
            require(source.stat().st_size < 1024 * 1024, f"Oversized fixture {path}")
            content[path] = source.read_bytes()
        else:
            uncached.append(path)
    if not fixtures:
        # The bundled font binaries are identical across these publications.
        shared = {}
        for path in uncached:
            key = Path(path).name if path.endswith(".otf") else path
            shared.setdefault(key, []).append(path)
        with ThreadPoolExecutor(5) as pool:
            jobs = pool.map(download, [group[0] for group in shared.values()])
            for group, data in zip(shared.values(), jobs):
                content.update(dict.fromkeys(group, data))

    # Authenticate the entire allowlist before caching downloads or loading any book.
    digest = sha256()
    for path in paths:
        digest.update(path.encode() + b"\0" + sha256(content[path]).digest())
    require(digest.hexdigest() == DIGEST, f"Fixture mismatch for {COMMIT}: {digest.hexdigest()}")
    for path in uncached:
        dest = root / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(content[path])
    books = out / "books"
    books.mkdir(exist_ok=True)
    for name in BOOKS:
        with ZipFile(books / f"{name}.epub", "w") as book:
            for path in files(name):
                mode = ZIP_STORED if path == "mimetype" else ZIP_DEFLATED
                book.writestr(ZipInfo(path), content[f"{name}/{path}"], compress_type=mode)


def check(exe, out, name, evidence):
    def render(spine, size=WIDE, single=False, reflow=False):
        w, h = size
        stem = f"{name}-{spine}-{w}x{h}"
        output = out / f"{stem}.png"
        report = out / f"{stem}.json"
        cmd = [exe, out / "books" / f"{name}.epub", "--spine", str(spine),
               "--width", str(w), "--height", str(h), "--cache-replay",
               "--json", report, "--output", output]
        if single:
            cmd += ["--fixed-spread", "single"]
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        require(result.returncode == 0, result.stderr or f"renderer exited {result.returncode}")
        doc = json.loads(report.read_bytes())
        raw = output.read_bytes()
        require(struct.unpack_from(">II", raw, 16) == size, "PNG dimensions")
        pixel = read_png(output)
        pages = doc["pages"]
        evidence.append(dict(report=report.name, png=output.name, sha256=sha256(raw).hexdigest(),
                             warnings=doc["warnings"], engine=doc["layoutEngine"]))
        require(not doc["warnings"] and not doc["missingGlyphs"], "renderer warnings or missing glyphs")
        require(doc["spine"] == spine and doc["cacheBytes"] > 0, "incorrect item or missing replay")
        if reflow:
            require(doc["layoutEngine"] in ("litehtml", "flow") and len(pages) > 1 and doc["text"],
                    "item did not reflow")
            require(any(pixel(x, y)[:3] != WHITE for y in range(10, h, 5) for x in range(10, w, 5)),
                    "blank reflow")
            return
        require(doc["layoutEngine"] == "fixed" and doc["page"] == 1, "expected a fixed page")
        require(spine in [p["spine"] for p in pages], "missing requested spine")
        for p in pages:
            d, s = p["destination"], p["scale"]
            require(p["cacheBytes"] > 0 and s > 0, "invalid page replay or scale")
            require(abs(d["width"] - s * p["width"]) < .01 and abs(d["height"] - s * p["height"]) < .01,
                    "distorted author space")
            require(d["x"] >= -.01 and d["y"] >= -.01 and d["x"] + d["width"] <= w + .01 and
                    d["y"] + d["height"] <= h + .01, "page outside viewport")
        return pages, pixel

    def leaf(spine, width):
        pages, pixel = render(spine, single=True)
        page, = pages
        require((page["width"], page["height"]) == (width, 600), "unexpected initial containing block")
        d, s = page["destination"], page["scale"]
        require(abs(s - min(WIDE[0] / width, WIDE[1] / 600)) < .0001, "wrong page fit")
        # Look for paint escaping the page into letterboxing.
        for x, y in ((d["x"] + d["width"] + 2, 400), (600, d["y"] + d["height"] + 2)):
            if x < WIDE[0] and y < WIDE[1]:
                require(pixel(x, y)[:3] == WHITE, "overflow escaped the fixed page")
        return lambda x, y: pixel(d["x"] + x * s, d["y"] + y * s)[:3]

    if name.startswith(ICB):
        twins = name in (ICB + "_multi_declarations", ICB + "_units")
        for i in ((1,) if name == ICB else (1, 2)):
            wider = name == ICB + "_multi" and i == 2
            color = leaf(i, 1400 if wider else 1000 if twins else 900)
            # Two superimposed 1px hard stops repeat every 50 author pixels.
            # Probe both axes away from text and allow subpixel edge coverage.
            for line in (50, 200, 250):
                for sample in (lambda t: color(t, 265), lambda t: color(425, t)):
                    require(any(max(sample(line + dx)) < 225 for dx in (-1, 0, 1)),
                            f"missing grid rule at {line}")
                    require(all(min(sample(line + dx)) > 245 for dx in (-5, 5, 25)),
                            f"grid rule at {line} bleeds into white cell")
            if twins or wider:
                require(color(950, 275) == RED, "missing exposed red band")
            else:
                require(color(875, 575) == WHITE, "red overflow at grid edge")
        if twins:
            require(evidence[0]["sha256"] == evidence[1]["sha256"], "control and test paints differ")
    elif name == SVG:
        first, last = leaf(2, 900), leaf(3, 1200)
        require(all(first(x, y) == RED for x in (1, 450, 898) for y in (2, 300, 598)), "SVG red fill")
        require(last(895, 315) == RED and last(1005, 315) == WHITE, "SVG band edges")
        for x in (925, 975):
            for y in (15, 165, 315, 465):
                r, g, b = last(x, y)
                require(g > max(r, b) + 30 and last(x + 22, y) == WHITE, "missing green star pattern")
    elif name.startswith(OVERRIDE):
        reverse = name.endswith("-bis")
        color = leaf(2 if reverse else 1, 1000)
        require(color(20, 20) == (0, 128, 0) and color(610, 250) == color(300, 310) == RED,
                "incorrect fixed override paint order")
        for index in ((1, 3) if reverse else (2,)):
            render(index, reflow=True)
    else:
        def slots(spine, expected, size=WIDE):
            pages, pixel = render(spine, size)
            got = [(p["spine"], p["side"]) for p in pages]
            require(got == expected, f"expected {expected}, got {got}")
            seam = size[0] // 2
            for page in pages:
                d, side = page["destination"], page["side"]
                require((page["width"], page["height"]) == (900, 600), "spread page dimensions")
                edge = d["x"] + {"left": 1, "right": 0, "center": .5}[side] * d["width"]
                require(abs(edge - seam) < .01, f"wrong {side} placement")
                ink = (152, 251, 152) if page["spine"] % 2 else (255, 182, 193)
                for x in (d["x"] + 2, d["x"] + d["width"] / 2, d["x"] + d["width"] - 2):
                    require(pixel(x, size[1] // 2)[:3] == ink, f"wrong painted face on {side}")
                if side != "center":
                    inner = seam - 1 if side == "left" else seam
                    require(pixel(inner, size[1] // 2)[:3] == ink, "visible gutter")
                    if len(pages) == 1:
                        empty = seam + 30 if side == "left" else seam - 30
                        require(pixel(empty, size[1] // 2)[:3] == WHITE, "blank slot painted")
            return pages

        if name.endswith("spread-right"):
            page, = slots(1, [(1, "right")])
            require(page["requestedSide"] == "right", "ignored right request")
        elif name.endswith(("spread-left", "spread-combined")):
            left, right = slots(2, [(2, "left"), (3, "right")])
            require(left["requestedSide"] == "left", "ignored left request")
            if name.endswith("combined"):
                require(right["requestedSide"] == "right", "ignored right request")
                slots(3, [(2, "left"), (3, "right")])
                require(evidence[0]["sha256"] == evidence[1]["sha256"], "different paints for one spread")
        elif name.endswith("spread-center"):
            page, = slots(1, [(1, "center")])
            require(page["requestedSide"] == "center", "ignored center request")
        elif name.endswith("orientation-landscape"):
            page, = slots(1, [(1, "center")], TALL)
            require(page["orientation"] == "landscape", "lost orientation hint")
        elif name.endswith("spread-none"):
            for i in range(1, 5):
                slots(i, [(i, "center")])
        else:
            for i in (1, 3):
                slots(i, [(i, "left"), (i + 1, "right")])
                if name.endswith("spread-both"):
                    slots(i, [(i, "left"), (i + 1, "right")], TALL)
                elif name.endswith("spread-landscape"):
                    slots(i, [(i, "center")], TALL)
                    slots(i + 1, [(i + 1, "center")], TALL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--fixtures", type=Path, help="Read the pinned checkout or tests/ directory offline")
    args = parser.parse_args()
    binary = sha256(args.exe.read_bytes()).hexdigest()
    args.out.mkdir(parents=True, exist_ok=True)
    prepare(args.out, args.fixtures)
    results = []
    for name in BOOKS:
        entry = dict(book=name, historical=name in HISTORICAL, renders=[])
        try:
            check(args.exe.resolve(), args.out, name, entry["renders"])
            entry["observation"] = "pass"
        except (AssertionError, OSError, ValueError, KeyError, IndexError, subprocess.TimeoutExpired) as error:
            entry.update(observation="fail", reason=str(error))
        print(entry["observation"], name, entry.get("reason", ""), flush=True)
        results.append(entry)
    require(binary == sha256(args.exe.read_bytes()).hexdigest(), "Executable changed during tests")
    summary = dict(source=BASE, sha256=DIGEST, rendererSHA256=binary, observations=results)
    (args.out / "results.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return int(any(r["observation"] == "fail" for r in results))


if __name__ == "__main__":
    sys.exit(main())

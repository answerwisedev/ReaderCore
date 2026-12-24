"""Check source fidelity, pagination, composition, reader CSS, and quote relocation."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT.parents[1] / "examples" / "render"))
from test_paint import read_png

PROFILES = ((360, 420, []), (720, 640, []), (480, 540, ["--mode", "reader", "--font-size", "26"]))
CASES = ("paragraph", "table", "notes", "plate", "fraction", "repeated")
QUOTE = "The water is rising."


def check(value, label):
    if not value:
        raise AssertionError(label)


def near(value, expected, label):
    check(abs(value - expected) < 0.5, f"{label} expected {expected}, got {value}")


def verify(source, profile, scene):
    label = f"{source.name} {scene['width']}px"
    body = ET.parse(source).find("{http://www.w3.org/1999/xhtml}body")
    expected = "".join("".join(body.itertext()).split())
    logical = sorted(scene["text"], key=lambda t: (t["node"], t["begin"]))
    actual = "".join("".join(t["text"] for t in logical).split())
    if expected != actual:
        offset = next((i for i, (a, b) in enumerate(zip(expected, actual)) if a != b),
                      min(len(expected), len(actual)))
        raise AssertionError(f"{label} source offset {offset}: expected {expected[offset:offset+30]!r}, "
                             f"got {actual[offset:offset+30]!r}")
    check(scene["glyphs"] and not scene["missingGlyphs"], f"{label} missing glyphs")
    check(scene["mode"] == ("reader" if profile == 2 else "publisher"), f"{label} style mode")
    # Devices can reflow to any number of pages. Validate coverage and legal
    # breaks against the actual line and object boxes of this layout.
    top = 0
    for n, page in enumerate(scene["pages"], 1):
        near(page["top"], top, f"{label} page {n} top")
        check(0 < page["bottom"] - top <= scene["height"] + .01, f"{label} page {n} extent")
        check(not page["forced"] and not page["blank"], f"{label} unexpected fallback on page {n}")
        top = page["bottom"]
        for item in scene["text"] + scene["images"]:
            check(not item["y"] + .01 < top < item["y"] + item["height"] - .01,
                  f"{label} page {n} cuts {item.get('text', item.get('src'))!r} at {top}")
    near(top, scene["sceneHeight"], f"{label} missing end of chapter")
    anchors = {a["id"]: a for a in scene["anchors"]}
    pages, text = scene["pages"], scene["text"]
    check(not scene["warnings"], f"{label} {scene['warnings']}")
    if source.stem == "paragraph":
        for name in ("opening", "closing"):
            a = anchors[name]
            lines = {}
            for t in text:
                if a["y"] <= t["baseline"] < a["y"] + a["height"] and t["text"].strip():
                    lines.setdefault(t["baseline"], []).append(t)
                    near(t["size"], 26 if profile == 2 else 18, f"{label} body size")
            check(len(lines) >= 2, f"{label} paragraph lines")
            for line, words in list(lines.items())[:-1]:
                near(words[0]["x"], a["x"], f"{label} {name} left edge y={line}")
                near(words[-1]["x"] + words[-1]["width"], a["x"] + a["width"],
                     f"{label} {name} justified edge y={line}")
    if source.stem == "table":
        check(len(pages) > 1, f"{label} no continuation exercised")
    if source.stem == "notes":
        check([a["href"] for a in scene["links"]] == ["#note"], f"{label} noteref")
    if source.stem == "plate":
        check([p["required"] for p in pages] == [True, True, False], f"{label} author breaks")
        image, = scene["images"]
        near(image["x"] * 2 + image["width"], scene["width"], f"{label} horizontal alignment")
        near(image["width"] / image["height"] * 240, 216, f"{label} aspect ratio")
        check(pages[1]["top"] - .01 <= image["y"] and
              image["y"] + image["height"] <= anchors["caption"]["y"] + .01 and
              anchors["caption"]["y"] + anchors["caption"]["height"] <= pages[1]["bottom"] + .01,
              f"{label} figure and caption separated")


def check_fractions(scene, pixel):
    """Use the actual operand positions to locate the rule and surrounding text."""
    anchors = {a["id"]: a for a in scene["anchors"]}
    words = sorted((t for t in scene["text"] if t["text"].strip()),
                   key=lambda t: (t["node"], t["begin"]))
    for name, top, bottom in (("sample", "3", "7"), ("remainder", "2", "15")):
        num, = (t for t in words if t["text"] == top)
        den, = (t for t in words if t["text"] == bottom)
        before, after = words[words.index(num)-1], words[words.index(den)+1]
        area = anchors[name]
        check(0 < num["node"] < den["node"], f"{name} lost DOM anchors")
        check(num["y"] + num["height"] < den["y"], f"{name} operands not stacked")
        for item in (num, den):
            near(item["x"] + item["width"]/2, area["x"] + area["width"]/2,
                 f"{name} operand center")
            check(item["y"] >= area["y"] - .01 and
                  item["y"] + item["height"] <= area["y"] + area["height"] + .01,
                  f"{name} clipped operand")
        check(before["x"] + before["width"] <= area["x"] and
              after["x"] >= area["x"] + area["width"], f"{name} overlaps prose")
        near(before["baseline"], after["baseline"], f"{name} surrounding baseline")
        check(num["baseline"] < before["baseline"] < den["baseline"],
              f"{name} formula detached from baseline")
        # Search the gap for a horizontal mark spanning the wider operand.
        # The sample uses a warm rule on a white background. The vertical
        # position can vary with the font, device scale and author's CSS.
        wide = max((num, den), key=lambda t: t["width"])
        samples = [int(wide["x"] + wide["width"] * x) for x in (.1, .5, .9)]
        def ink(x, y):
            r, g, b, _ = pixel(x, y)
            return r > g > b
        check(any(all(ink(x, y) for x in samples)
                  for y in range(int(num["y"] + num["height"]), int(den["y"]) + 1)),
              f"{name} missing fraction rule")


def verify_quote(scene):
    a = next(a for a in scene["anchors"] if a["id"] == "south")
    check(scene["selection"]["text"] == QUOTE and scene["highlights"], "lost selected text")
    for box in scene["highlights"]:
        check(a["y"] <= box["y"] + box["height"]/2 <= a["y"] + a["height"],
              f"quote outside #south: {box}")


def expect_defect(reason, validate, *args):
    try:
        validate(*args)
    except AssertionError as error:
        if reason not in str(error):
            raise
        print(f"Negative control detected: {error}")
        return
    raise AssertionError(f"Did not detect {reason}")


def check_page_controls(source, scene):
    # Inject defects into independent copies of a real layout. Use its own
    # text baseline, never a hard-coded page coordinate or external screenshot.
    line = next(t for t in scene["text"] if t["text"] == "Out")
    remaining = [t for t in scene["text"] if t["baseline"] != line["baseline"]]
    expect_defect("source offset", verify, source, 0, dict(scene, text=remaining))
    pages = [dict(page) for page in scene["pages"]]
    check(len(pages) > 1, "negative control needs a multipage paragraph")
    pages[0]["bottom"] = pages[1]["top"] = line["baseline"]
    expect_defect("page 1 cuts", verify, source, 0, dict(scene, pages=pages))


def run(exe, tmp):
    png, report, preview = (tmp / f for f in ("page.png", "scene.json", "first.png"))
    def render(source, profile, *args, error=None):
        width, height, mode = PROFILES[profile]
        for f in (png, report, preview):
            if f.exists():
                f.unlink()
        result = subprocess.run([exe, source, "--width", str(width), "--height", str(height),
                                 "--output", png, "--json", report, *mode, *args],
                                cwd=tmp, capture_output=True, text=True, timeout=30)
        if error:
            check(result.returncode > 0 and error in result.stderr, f"expected {error}, got {result}")
            return
        check(result.returncode == 0, f"{source.name} {width} {args}: {result.stderr}")
        return json.loads(report.read_text(encoding="utf-8")), png.read_bytes()

    for name in CASES:
        source = ROOT / (name + ".xhtml")
        for profile in range(len(PROFILES)):
            scene, image = render(source, profile, "--continuous")
            verify(source, profile, scene)
            if name == "fraction":
                check_fractions(scene, read_png(png))
                if profile == 0:
                    expect_defect("missing fraction rule", check_fractions, scene,
                                  lambda *_: (255, 255, 255, 255))
            if name == "paragraph" and profile == 0:
                check_page_controls(source, scene)
            for flags in (["--preview", preview], ["--cache-replay"]):
                other, output = render(source, profile, "--continuous", *flags)
                for key in scene.keys() - {"milestonesMs", "timingsMs", "earlyPreview", "previewCommands", "cacheBytes"}:
                    check(scene[key] == other[key], f"{name} {profile} {flags[0]} changed {key}")
                check(image == output, f"{name} {profile} {flags[0]} changed pixels")
                if flags[0] == "--preview":
                    check(preview.read_bytes() == image, f"{name} {profile} unstable preview")
                    check(other["milestonesMs"], f"{name} missing preview instrumentation")
                else:
                    check(other["cacheBytes"] > 0, f"{name} missing cache data")
            if name == "table":
                paged, _ = render(source, profile)
                heading = min((t for t in paged["text"] if t["node"]), key=lambda t: t["node"])
                for page in range(1, 1 + len(paged["pages"])):
                    paged, _ = render(source, profile, "--page", str(page), "--cache-replay")
                    top = paged["pages"][page - 1]["top"]
                    anchor = next(a for a in paged["anchors"] if a["id"] == "log")
                    if page > 1:
                        # The repeated heading is generated paint above the rows.
                        row = [t for t in paged["text"] if top <= t["y"] < top + paged["height"]]
                        first = min(row, key=lambda t: t["y"])
                        check(not first["node"], f"{name} heading not repeated on page {page}")
                    x = int(anchor["x"]) + 3
                    y = int(anchor["y"] if page == 1 else first["y"] - top) + 3
                    # Check for the author's dark teal behind white text, allowing
                    # color variation. The probe is inside the cell's own padding.
                    r, g, b, _ = read_png(png)(x, y)
                    check(r < min(g, b) and max(g, b) < 128,
                          f"table header missing at {scene['width']}px page {page}")
            if name == "notes" and profile == 0:
                paged, _ = render(source, profile, "--cache-replay")
                note = next(a for a in paged["anchors"] if a["id"] == "note")
                call, = (link for link in paged["links"] if link["href"] == "#note")
                check(note["y"] // paged["height"] == call["y"] // paged["height"], "note away from its call")
                body = [t for t in paged["text"] if t["y"] < paged["height"] and t["y"] < note["y"]]
                check(max(t["y"] + t["height"] for t in body) <= note["y"] + .01, "note overlaps the text")
                check(sorted((t["node"], t["begin"], t["end"]) for t in paged["text"]) ==
                      sorted((t["node"], t["begin"], t["end"]) for t in scene["text"]) or
                      len({(t["node"], t["begin"]) for t in paged["text"]}) == len(paged["text"]),
                      "note painted twice")
            if name == "plate":
                plate, _ = render(source, profile, "--page", "2")
                svg, = plate["images"]
                top = svg["y"] - plate["pages"][1]["top"]
                pixel = read_png(png)
                x = int(svg["x"] + svg["width"] * .4)
                sun = pixel(x, int(top + svg["height"] / 3))
                sea = pixel(x, int(top + svg["height"] * .8))
                check(sun[0] > sun[1] > sun[2] and sea[1] > sea[0],
                      "inline SVG was not painted on the second page")
            if name == "fraction":
                for value in ("3", "7", "15"):
                    selected, _ = render(source, profile, "--highlight", value, "--cache-replay")
                    original, = (t for t in selected["text"] if t["text"] == value)
                    check(selected["selection"]["text"] == value and
                          selected["selection"]["start"] == [original["node"], original["begin"]],
                          f"{name} selected wrong operand")
                    highlight, = selected["highlights"]
                    check(highlight["y"] <= original["baseline"] < highlight["y"] + highlight["height"] + .5,
                          f"{name} highlight misses operand")
        print(f"{name}: 3 profiles, full/staged/restored")

    source = ROOT / "repeated.xhtml"
    saved = tmp / "quote.bin"
    second, highlighted = render(source, 0, "--highlight", QUOTE, "--occurrence", "2", "--save-quote", saved)
    verify_quote(second)
    first, _ = render(source, 0, "--highlight", QUOTE)
    expect_defect("quote outside #south", verify_quote, first)
    check(first["selection"]["start"] < second["selection"]["start"], "occurrence ignored")
    check(highlighted != render(source, 0)[1], "selection overlay missing")
    for profile in (1, 2):
        restored, _ = render(source, profile, "--load-quote", saved, "--cache-replay")
        verify_quote(restored)
        check(restored["selection"] == second["selection"], "reflow moved DOM anchor")
    edited = tmp / "edited.xhtml"
    edited.write_text(source.read_text().replace("<body>", "<body><p>Updated edition</p>"))
    css = tmp / "reader.css"
    css.write_text("p { font-size: 24px !important; }")
    moved, _ = render(edited, 0, "--mode", "custom", "--styles", css, "--load-quote", saved)
    verify_quote(moved)
    check(moved["selection"]["start"] != second["selection"]["start"], "unchanged node in edited DOM")
    check(moved["mode"] == "custom" and any(t["size"] == 24 for t in moved["text"]), "user CSS")
    render(source, 0, "--highlight", QUOTE, "--occurrence", "3", error="Highlight text not found")
    render(source, 0, "--mode", "custom", error="--styles")
    render(source, 0, "--page", "2", error="Page outside")
    saved.write_bytes(b"invalid")
    render(source, 0, "--load-quote", saved, error="Invalid quote")
    print("quote: hidden title skipped, second occurrence retained across reflow and DOM edit")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        run(Path(sys.argv[1]).resolve(), Path(work))

"""Measure Arabic/Latin reading order, contextual forms and real highlights in ReaderCore."""

from collections import defaultdict
from itertools import groupby
from pathlib import Path
import sys
import tempfile
import unicodedata

sys.dont_write_bytecode = True
from metrics import render
from source_map import mapped, require

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "examples/render"))
from test_paint import read_png

CHAPTER = ROOT / "conformance/multilingual/ar-numbers.xhtml"
ARABIC = CHAPTER.parent / "fonts/ReaderTestArabic-Regular.ttf"
QUOTE = "123 إلى الرصيف ٤٥٦ عند الساعة 07:30"
GREETING = "مَرْحَبًا"
EPS = 1 / 64  # One HarfBuzz subpixel for comparisons within a single layout.


def draw(exe, path, output, strategy, *flags, width=480, height=640):
    scene = render(exe, path, output, width, strategy, "--font", str(ARABIC), *flags, height=height)
    require(scene["writingMode"] == "horizontal-tb" and all(not p["forced"] for p in scene["pages"]),
            "Expected horizontal layout without emergency page cuts")
    return scene


def inspect(path, scene):
    # Each display command retains its DOM address even when glyphs are emitted
    # right to left. Map by address, not by the height of a first-line anchor.
    mapping = mapped(scene, path.read_bytes())
    blocks = defaultdict(list)
    previous = (0, 0)
    for item in scene["text"]:
        node = item["node"]
        require(previous <= (node, item["begin"]), f"Reversed logical source {item['text']!r}")
        previous = node, item["end"]
        blocks[mapping[node][0]].append(item)
    anchors = {a["id"]: a for a in scene["anchors"]}
    require(len(scene["paragraphStats"]) == len(blocks), "Paragraph counters missing")
    for (key, items), stat in zip(blocks.items(), scene["paragraphStats"]):
        # Every face on one line shares its baseline. The tops of the em boxes
        # differ when the primary fonts of two spans have other ascents.
        rows = [list(row) for _, row in groupby(items, lambda item: round(item["baseline"], 2))]
        require(stat["lines"] == len(rows) and not stat["fallback"], f"Unexpected {key} layout {stat}")
        anchor = anchors[key]
        for row in rows:
            ordered = sorted(row, key=lambda item: item["x"])
            left = ordered[0]["x"]
            right = ordered[-1]["x"] + ordered[-1]["width"]
            require(left >= anchor["x"] - EPS and right <= anchor["x"] + anchor["width"] + EPS,
                    f"Outside #{key}: {left}..{right}")
            for a, b in zip(ordered, ordered[1:]):
                require(a["x"] + a["width"] <= b["x"] + EPS,
                        f"Overlapping advance boxes {a['text']!r} and {b['text']!r}")
            if key in ("joining", "across") and path != CHAPTER:
                require(abs((left + right) / 2 - scene["width"] / 2) <= EPS, "Lost centered alignment")
            elif key == "ltr":
                require(abs(left - anchor["x"]) <= EPS, "LTR paragraph did not align left")
            else:
                require(abs(right - anchor["x"] - anchor["width"]) <= EPS, f"#{key} did not align right")
        if key not in ("ltr", "isolated"):
            # In the station chapter, numbers and the booking code each form
            # a single LTR unit within right-to-left prose.
            actual = " ".join("".join(t["text"] for t in sorted(row, key=lambda t: -t["x"]))
                              for row in rows)
            expected = "".join(raw.decode() for k, raw in mapping.values() if k == key)
            require(actual.split() == expected.split(), f"RTL reading order in #{key}: {actual!r}")
    return blocks, mapping


def token(items, label):
    matches = [item for item in items if item["text"] == label]
    require(len(matches) == 1, f"Expected one {label!r} in {[t['text'] for t in items]}")
    return matches[0]


def check_station(path, scene):
    blocks, mapping = inspect(path, scene)
    marks = token(blocks["joining"], GREETING)
    run, = marks["runs"]
    glyphs = run["glyphs"]
    offsets = [g[1] for g in glyphs]
    require(run["rtl"] and run["face"] == "font:1" and offsets == sorted(offsets, reverse=True),
            "Expected the Arabic face and decreasing logical clusters")
    bases = {(g[1], g[2]) for g in glyphs if g[5] > 0}
    positioned = {(g[1], g[2]) for g in glyphs if g[5] == 0 and g[4] != 0}
    require(positioned and positioned <= bases, "Arabic marks lost their bases or vertical offsets")
    for a, b in bases:
        cluster = GREETING.encode()[a:b].decode()
        require(not unicodedata.combining(cluster[0]), f"Detached Arabic mark {cluster!r}")
        if any(map(unicodedata.combining, cluster)):
            require((a, b) in positioned, f"Missing positioned mark in {cluster!r}")
    digits = blocks["digits"]
    for label in ("123", "٤٥٦", "07:30", "RC-27"):
        item = token(blocks["isolate"] if label == "RC-27" else digits, label)
        glyphs = [g for r in item["runs"] if not r["rtl"] for g in r["glyphs"]]
        require(len(glyphs) == len(label) and all(a[1] < b[1] and a[3] < b[3]
                for a, b in zip(glyphs, glyphs[1:])), f"Lost LTR sequence {label}")
    # The final period belongs to the RTL sentence, not to the LTR time.
    stop, time = token(digits, "."), token(digits, "07:30")
    require(stop["y"] == time["y"] and stop["x"] < time["x"] and stop["runs"][0]["rtl"],
            "Period displaced from Arabic sentence")
    node = time["node"]
    start = mapping[node][1].index(QUOTE.encode())
    require(scene["selection"] == {"text": QUOTE, "start": [node, start],
                                   "end": [node, start + len(QUOTE.encode())]},
            f"Logical quotation changed: {scene['selection']}")
    return marks["size"]


def selected(scene, item):
    selection = scene["selection"]
    return ([item["node"], item["end"]] > selection["start"] and
            [item["node"], item["begin"]] < selection["end"])


def check_highlights(exe, tmp, path, strategy, scene, options, query, width, height):
    # Repaint each selected page with and without the annotation. Compare
    # actual text-cell interiors on that page, never reference screenshots.
    pages = set()
    for item in scene["text"]:
        if not item["text"].strip():
            continue
        x = item["x"] + item["width"] / 2
        y = item["y"] + item["height"] / 2
        covered = any(b["x"] <= x < b["x"] + b["width"] and b["y"] <= y < b["y"] + b["height"]
                      for b in scene["highlights"])
        require(covered == selected(scene, item), f"Wrong highlight geometry for {item['text']!r}")
        if covered:
            pages.add(next(i for i, p in enumerate(scene["pages"], 1) if p["top"] <= y < p["bottom"]))
    require(pages, "No selected pages")
    for number in sorted(pages):
        def paint(name, *extra):
            dest = tmp / name
            result = draw(exe, path, dest, strategy, *options, "--page", str(number), *extra,
                          width=width, height=height)
            require(result["text"] == scene["text"], "Repaint changed source or geometry")
            return read_png(dest.with_suffix(".png")), result

        plain, _ = paint("plain")
        marked, page = paint("marked", *query)
        require(page["selection"] == scene["selection"], "Page-local selection drift")
        frag, = page["fragments"]
        src, dst = frag["source"], frag["destination"]
        for item in scene["text"]:
            if not item["text"].strip():
                continue
            x = item["x"] + item["width"] / 2 - src["x"] + dst["x"]
            y = item["y"] + item["height"] / 2 - src["y"] + dst["y"]
            if 0 <= y < height:
                require((plain(x, y) != marked(x, y)) == selected(scene, item),
                        f"Page {number} highlight paint missed or leaked onto {item['text']!r}")
    return pages


def station(exe, tmp, strategy, quote):
    wide = draw(exe, CHAPTER, tmp / "wide", strategy, "--highlight", QUOTE, "--save-quote", str(quote))
    publisher_size = check_station(CHAPTER, wide)
    options = ["--mode", "reader", "--font-size", "31", "--resume", "--cache-replay"]
    query = ["--load-quote", str(quote)]
    # Keep testing smaller devices when widow control moves the whole
    # passage to the following page. The cross-page case must still occur.
    for height in (216, 180, 144):
        small = draw(exe, CHAPTER, tmp / "small", strategy, *options, *query, width=320, height=height)
        require(check_station(CHAPTER, small) == 31 > publisher_size, "Reader size did not reflow")
        require(small["resumes"] == len(small["pages"]) > 1 and small.get("checkpointBytes") and
                small["cacheBytes"], "Missing Checkpoint or scene replay")
        pages = check_highlights(exe, tmp, CHAPTER, strategy, small, options, query, 320, height)
        if len(pages) > 1:
            break
    require(len(pages) > 1, "Expected the same quote to cross a page after reflow")
    first, second = sorted(pages)[:2]
    spread = draw(exe, CHAPTER, tmp / "spread", strategy, *options, *query, "--page", str(first),
                  "--spread", "rtl", width=320, height=height)
    a, b = spread["fragments"]
    require(spread["selection"] == small["selection"] and
            a["source"]["y"] == small["pages"][first - 1]["top"] and
            b["source"]["y"] == small["pages"][second - 1]["top"] and
            a["destination"]["x"] >= b["destination"]["x"] + b["destination"]["width"],
            "Right-to-left spread reversed the source pages or the quotation")


def controls(exe, tmp, strategy):
    # Use the same font in both halves. The span changes paint only; it must
    # not break the connection between the Arabic letters on either side.
    path = tmp / "boundaries.xhtml"
    head = CHAPTER.read_text(encoding="utf-8").split("<body>")[0]
    path.write_text(head + """<body>
<p id="joining" style="text-align:center">مَرْحَبًا بِكُمْ فِي المَحَطَّةِ.</p>
<p id="across" style="text-align:center">مَرْحَ<span style="font-family:inherit">بًا</span> بِكُمْ فِي المَحَطَّةِ.</p>
<p id="isolated">رقم <span dir="ltr" lang="en">123 RC-27</span>، تفضل.</p>
<p id="ltr" dir="ltr" lang="en" style="text-align:left;direction:ltr">RC-27 رقم الحجز 123.</p>
</body></html>""", encoding="utf-8")
    query = ["--highlight", GREETING, "--occurrence", "2"]
    scene = draw(exe, path, tmp / "controls", strategy, *query, width=420, height=360)
    blocks, _ = inspect(path, scene)
    require(scene["selection"]["text"] == GREETING and
            scene["selection"]["start"][0] < scene["selection"]["end"][0],
            "The joined word must still address two DOM text nodes")
    check_highlights(exe, tmp, path, strategy, scene, [], query, 420, 360)
    word = token(blocks["joining"], GREETING)
    parts = [t for t in blocks["across"] if selected(scene, t)]
    require(len(parts) == 2 and "".join(t["text"] for t in parts) == GREETING, "Lost split text")

    def glyphs(items):
        left = min(t["originX"] for t in items)
        return [(r["face"], g[0], item["originX"] - left + g[3], g[4], g[5])
                for item in sorted(items, key=lambda t: t["x"])
                for r in item["runs"] for g in r["glyphs"]]

    # Compare the same word with and without paint markup, including each
    # attached mark's position relative to its base, without hard-coded IDs.
    split, whole = glyphs(parts), glyphs([word])
    require(len(split) == len(whole) and all(
        a[:2] == b[:2] and all(abs(x - y) <= EPS for x, y in zip(a[2:], b[2:]))
        for a, b in zip(split, whole)), f"Arabic joining or mark placement changed: {split} vs {whole}")
    for key, labels in (("isolated", ["،", "123", "RC-27", "رقم"]),
                        ("ltr", ["RC-27", "123", "الحجز", "رقم", "."])):
        items = [token(blocks[key], label) for label in labels]
        require(all(abs(a["baseline"] - b["baseline"]) <= EPS and a["x"] < b["x"] for a, b in zip(items, items[1:])),
                f"Wrong visual direction in #{key}: {[(t['text'], t['x']) for t in items]}")

    # Exercise line boundaries inside the isolate. Source and visual byte
    # positions differ because bidi controls have no authored text offsets.
    path = tmp / "wrapped.xhtml"
    path.write_text(head + """<body><p id="isolated">رقم <span dir="ltr" lang="en">123 RC-27 ٤٥٦ RC-27 123 RC-27</span>، تفضل.</p></body></html>""",
                    encoding="utf-8")
    scene = draw(exe, path, tmp / "wrapped", strategy, "--cache-replay", "--resume",
                 "--highlight", "123 RC-27", width=216, height=180)
    words = [t for t in inspect(path, scene)[0]["isolated"] if t["text"] in ("RC-27", "123", "٤٥٦")]
    require(len(words) == 6 and words[0]["y"] < words[-1]["y"], "Expected a wrapping isolate")
    for a, b in zip(words, words[1:]):
        require(a["y"] < b["y"] or (a["y"] == b["y"] and a["x"] < b["x"]),
                "Wrapped isolate lost left-to-right order")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_bidi.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        exe = Path(sys.argv[1]).resolve()
        for strategy in ("greedy", "optimized"):
            station(exe, tmp, strategy, tmp / "station.quote")
            controls(exe, tmp, strategy)
            print(f"{strategy}: Arabic marks, joining, isolation, mixed digits and cross-page quote passed.")

"""Exercise fixed-font multilingual layout and cache replay using only Python's standard library."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT.parent / "typography"))
from source_map import mapped, original_text

FONTS = [ROOT.parent / "fonts/SourceSerif4-Regular.otf",
         ROOT / "fonts/ReaderTestSC-Regular.otf",
         ROOT / "fonts/ReaderTestJP-Regular.otf",
         ROOT / "fonts/ReaderTestArabic-Regular.ttf"]
# Japanese and German also contain the query in an unpainted <title>.
CASES = [("zh-punctuation", "巴黎", "mixed", 1), ("ar-numbers", "٤٥٦", "digits", 1),
         ("ja-vertical-ruby", "海辺", "title", 1), ("ja-vertical-ruby", "海辺", "horizontal", 2),
         ("de-language", "Grüße", "title", 1)]
LAYOUTS = [("publisher", 480, 640), ("publisher", 360, 540), ("reader", 480, 640)]


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def verify(name, scene, query, block_id):
    require(scene["glyphs"] > 0 and scene["missingGlyphs"] == 0, f"{name} has missing glyphs")
    require(scene["pages"] and all(not p["forced"] for p in scene["pages"]), f"{name} pagination")
    require(scene["highlights"] and all(box["width"] > 0 and box["height"] > 0
                                      for box in scene["highlights"]), f"{name} highlight")
    text = [t for t in scene["text"] if t["text"].strip()]
    anchors = {a["id"]: a for a in scene["anchors"]}
    if name != "ja-vertical-ruby":
        require(not scene["warnings"], scene["warnings"])
    # Unlike the other fixtures, German words may be divided into several
    # commands and end in a generated mark. Verify their original byte ranges.
    mapping = None
    if name == "de-language":
        mapping = mapped(scene, (ROOT / "de-language.xhtml").read_bytes())
    else:
        for t in text:
            word = t["text"]
            boundaries = {t["begin"] + len(word[:i].encode()) for i in range(len(word) + 1)}
            require(t["node"] and t["end"] == max(boundaries) and t["runs"], f"bad source for {word}")
            for run in t["runs"]:
                require(run["glyphs"], f"no glyphs for {word}")
                for glyph in run["glyphs"]:
                    start, end = glyph[1:3]
                    require(start in boundaries and end in boundaries and start < end, f"UTF-8 split in {word}")

    def block(key):
        a = anchors[key]
        items = [t for t in text if a["y"] <= t["baseline"] < a["y"] + a["height"]]
        require(items, f"empty block {key}")
        return items

    def word(value, items=text):
        # Characters without a space between them share one command.
        match, = [t for t in items if value in t["text"]]
        begin = match["begin"] + len(match["text"][:match["text"].index(value)].encode())
        end = begin + len(value.encode())
        runs = [dict(run, glyphs=[g for g in run["glyphs"] if begin <= g[1] and g[2] <= end]) for run in match["runs"]]
        runs = [run for run in runs if run["glyphs"]]
        glyphs = [g for run in runs for g in run["glyphs"]]
        left = min(g[3] for g in glyphs)
        right = max(g[3] + g[5] for g in glyphs)
        return dict(match, text=value, runs=runs, x=match["x"] + left, width=right - left)

    selection = scene["selection"]
    node, begin = selection["start"]
    last_node, end = selection["end"]
    # A range ending immediately before <rt> can use offset zero of the next node.
    if last_node != node:
        require(last_node == node + 1 and end == 0, f"{name} unexpected end {selection}")
        end = max(t["end"] for t in text if t["node"] == node)
    require(selection["text"] == query and end - begin == len(query.encode()),
            f"{name} unexpected selection {selection}")
    selected = [t for t in block(block_id) if t["node"] == node and t["begin"] < end and t["end"] > begin]
    # One selection may cut through a run or span multiple painted text commands.
    def source(item):
        return original_text(mapping, item) if mapping is not None else item["text"]

    actual = b"".join(source(t).encode()[max(0, begin - t["begin"]):end - t["begin"]]
                       for t in sorted(selected, key=lambda t: t["begin"]))
    require(actual == query.encode(), f"{name} selected text outside #{block_id}")
    for item in selected:
        require(any(box["x"] < item["x"] + item["width"] and box["x"] + box["width"] > item["x"]
                    and box["y"] <= item["baseline"] <= box["y"] + box["height"]
                    for box in scene["highlights"]), f"{name} highlight missed {item['text']}")

    if name == "zh-punctuation":
        lines = {}
        for item in block("punctuation"):
            lines.setdefault(item["baseline"], []).append(item)
        require(len(lines) >= 2, "punctuation test did not wrap")
        for line in lines.values():
            row = "".join(t["text"] for t in sorted(line, key=lambda t: t["x"]))
            require(row[0] not in "，。？）》”" and row[-1] not in "（《“", f"bad punctuation break in {row}")
        mixed = block("mixed")
        require(word("第", mixed)["x"] < word("42", mixed)["x"] < word("页。", mixed)["x"],
                "mixed numeral moved outside its context")
        require(word("第", mixed)["runs"][0]["face"] == "font:1" and
                word("April", mixed)["runs"][0]["face"] == "font:0", "mixed font selection")
        require("——" in "".join(t["text"] for t in block("paired")), "lost dash pair")

    elif name == "ar-numbers":
        marks = word("مَرْحَبًا", block("joining"))["runs"][0]
        offsets = [g[1] for g in marks["glyphs"]]
        require(marks["rtl"] and marks["face"] == "font:3" and offsets[0] > offsets[-1],
                "Arabic did not shape right to left")
        require(len(set(offsets)) < len(offsets) and any(g[4] for g in marks["glyphs"]),
                "Arabic marks lost their base or vertical positioning")
        digits = block("digits")
        # Left-to-right numbers stay in logical order in an RTL paragraph, even over a line break.
        ordered = sorted(digits, key=lambda t: (t["baseline"], -t["x"]))
        expected = ["يصل", "القطار", "123", "إلى", "الرصيف", "٤٥٦", "عند", "الساعة", "07:30", "."]
        require([t["text"] for t in ordered] == expected, "RTL word order")
        for label in ("123", "٤٥٦", "07:30", "RC-27"):
            item = word(label, block("isolate") if label == "RC-27" else digits)
            glyphs = [g for run in item["runs"] if not run["rtl"] for g in run["glyphs"]]
            require(len(glyphs) == len(label) and
                    all(a[1] < b[1] and a[3] < b[3] for a, b in zip(glyphs, glyphs[1:])),
                    f"reversed or incomplete LTR sequence {label}")

    elif name == "ja-vertical-ruby":
        horizontal = block("horizontal")
        base = word("海", horizontal)
        require(base["runs"][0]["face"] == "font:2", "wrong Japanese font")
        for kana in "うみべ":
            reading = word(kana, horizontal)
            require(reading["baseline"] < base["baseline"] and reading["width"] < base["width"],
                    "ruby annotation missing above horizontal base")
        vertical = block("vertical")
        first, second = vertical[:2]
        if scene["warnings"]:
            require(all(w.startswith("Unsupported CSS value: ") and w.endswith("writing-mode: vertical-rl")
                        for w in scene["warnings"]), scene["warnings"])
            require(first["baseline"] == second["baseline"] and first["x"] < second["x"],
                    "vertical fallback changed, review this known limitation")
        else:
            require(first["baseline"] < second["baseline"] and
                    any(t["x"] + t["width"] <= first["x"] for t in vertical), "silent vertical-rl fallback")
    else:
        require(word("Grüße")["end"] - word("Grüße")["begin"] == 7, "German UTF-8 offsets")
        require(word("Über", block("marks"))["runs"][0]["face"] == "font:0", "German font")
        nested = {}
        for item in block("nested"):
            node = item["node"]
            if not node:  # a hyphen at a line end
                continue
            nested[node] = nested.get(node, "") + source(item)
        ids = []
        for value in ("We", "café", "Danach"):
            match, = [node for node, raw in nested.items() if value in raw]
            ids.append(match)
        require(len(set(ids)) == 3, "lost nested-language DOM boundaries")
        require("Schifffahrtsgesellschaft" in "".join(source(t) for t in block("hyphenation") if t["node"]),
                "German compound changed")


def check(exe, root, name, query, block_id, occurrence, mode, width, height):
    label = f"{name}-{occurrence}-{mode}-{width}x{height}"

    def render(*flags):
        stem = root / (label + ("-replay" if flags else ""))
        png, report = stem.with_suffix(".png"), stem.with_suffix(".json")
        fonts = [arg for path in FONTS for arg in ("--font", path)]
        sizing = ["--font-size", "26"] if mode == "reader" else []
        index = ["--occurrence", str(occurrence)] if occurrence > 1 else []
        subprocess.run([exe, ROOT / (name + ".xhtml"), *fonts, "--width", str(width), "--height", str(height),
                        "--mode", mode, *sizing, "--output", png, "--json", report,
                        "--highlight", query, *index, *flags], check=True)
        return json.loads(report.read_bytes()), png.read_bytes()

    scene, pixels = render()
    require((scene["mode"], scene["width"], scene["height"]) == (mode, width, height), label)
    verify(name, scene, query, block_id)
    replay, repainted = render("--cache-replay")
    require(replay["cacheBytes"] > 0, f"{label} empty scene cache")
    for field in ("text", "anchors", "selection", "highlights", "pages", "fragments", "warnings",
                  "glyphs", "missingGlyphs", "sceneWidth", "sceneHeight"):
        require(scene[field] == replay[field], f"{label} cache replay changed {field}")
    require(pixels.startswith(b"\x89PNG\r\n\x1a\n") and pixels == repainted, f"{label} PNG replay changed")
    return scene


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check.py /path/to/reader-render")
    for line in (ROOT / "SHA256SUMS").read_text().splitlines():
        digest, filename = line.split()
        require(hashlib.sha256((ROOT / filename).read_bytes()).hexdigest() == digest, filename)
    with tempfile.TemporaryDirectory() as tmp:
        vertical_fallback = False
        for case in CASES:
            scenes = [check(Path(sys.argv[1]).resolve(), Path(tmp), *case, *layout) for layout in LAYOUTS]
            require(all(scene["selection"] == scenes[0]["selection"] for scene in scenes),
                    f"{case} changed source range across layouts")
            vertical_fallback |= any(scene["warnings"] for scene in scenes)
        if vertical_fallback:
            print("KNOWN LIMITATION: vertical-rl is unsupported and renders horizontally.")
    print("Verified four multilingual fixtures in three layouts, including visible matches and cache replay.")

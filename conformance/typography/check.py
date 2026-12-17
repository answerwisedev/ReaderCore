"""Offline typography checks for the reference renderer and the original EPUB."""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import sys
import tempfile
from unicodedata import combining
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from build import CHAPTERS, FONT, NAME, TAGS, build, control, source
from metrics import MARGIN, benchmark, generated, lines, render
from source_map import SHY, mapped, require
from streaks import benchmark as multilingual_benchmark


STRATEGIES = ("rich", "greedy", "optimized")
QUOTE = "weight of its reputation.\nAt four o’clock the telephone"
COMPOUND = "Donaudampfschifffahrtsgesellschaft"


def inspect(scene, html):
    """Compare reported paragraph counters with actual line ends in the scene."""
    mapping = mapped(scene, html)
    counts, breaks = defaultdict(int), defaultdict(list)
    for row in lines(scene):
        item = row[-1] if row[-1]["node"] else row[-2]
        node, end = item["node"], item["end"]
        key, raw = mapping[node]
        counts[key] += 1
        tail = raw[end:].decode()
        require(not tail or not combining(tail[0]), f"Detached combining mark in {key}")
        require(all(c["node"] for c in row[:-1]), f"Mid-line generated mark in {key}")
        if generated(row, mapping):
            require(row[-1]["text"].endswith("‐"), "Expected U+2010 in Source Serif 4")
            breaks[key].append(end)
            if key == "manual":
                require(raw[:end].decode().endswith(SHY), "Manual mode added an automatic break")
            require(key != "literal", "Hyphenation disabled in #literal")
    if scene["layoutEngine"] == "flow":
        stats = scene["paragraphStats"]
        require(len(stats) == len(counts), "Missing paragraph counters")
        for (key, count), stat in zip(counts.items(), stats):
            require(stat["lines"] == count and stat["hyphens"] == len(breaks[key]),
                    f"Inconsistent counters for {key}, {stat}")
            require(stat["candidates"] > 0 and not stat["fallback"], f"Unexpected fallback {key}, {stat}")
    return mapping, {key: values for key, values in breaks.items() if values}


def chapter(exe, book, strategy, key, width, *flags):
    index = (*CHAPTERS, *TAGS).index(key) + 1
    resume = ["--resume"] if strategy != "rich" and key in CHAPTERS else []
    scene = render(exe, book, book.parent / "chapter", width, strategy,
                   "--spine", str(index), "--cache-replay", *resume, *flags)
    require(scene["chapter"] == f"EPUB/{key}.xhtml" and scene["cacheBytes"], "Spine or cache error")
    if resume:
        require(scene["resumes"] == len(scene["pages"]) > 1, "Skipped page checkpoint")
    faces = {run["face"] for cmd in scene["text"] for run in cmd["runs"]}
    require(faces == {"book:EPUB/" + FONT.name}, f"Unexpected embedded fonts {faces}")
    return scene


def check_quote(exe, book, strategy):
    quote = str(book.parent / "press.quote")
    if strategy == "rich":
        flags = ["--highlight", QUOTE.replace("\n", " "), "--save-quote", quote]
    else:
        flags = ["--load-quote", quote]
    width = {"rich": 320, "greedy": 360, "optimized": 480}[strategy]
    scene = chapter(exe, book, strategy, "press", width, *flags)
    mapping, _ = inspect(scene, source("press"))
    first, second = QUOTE.split("\n")
    start, = [(node, raw.index(first.encode())) for node, (key, raw) in mapping.items() if key == "arrival"]
    end, = [(node, len(second.encode())) for node, (key, raw) in mapping.items() if key == "phone"]
    require(scene["selection"] == {"text": QUOTE, "start": list(start), "end": list(end)},
            f"Cross-paragraph quote changed {scene['selection']}")
    require(len({round(box["y"]) for box in scene["highlights"]}) > 1, "Only one highlighted line")


def variants():
    """Expose root fallback, parent overrides and inheritance through another inline."""
    tagged = source("languages")
    yield "lang", re.sub(r' xml:lang="[^"]+"', "", tagged)
    yield "xml", re.sub(r' lang="[^"]+"', "", tagged)
    plain = re.sub(r' (?:xml:)?lang="[^"]+"', "", tagged)
    yield "untagged", plain
    yield "english", plain.replace("<html ", '<html lang="en-US" ', 1)
    body = []
    for key, lang in TAGS.items():
        parent = "de-DE" if key == "english" else "en-US"
        text = ET.fromstring(control(key)).findtext("{*}body/{*}p")
        body.append(f'<p id="{key}" lang="{parent}"><span xml:lang="{lang}"><em>{text}</em></span></p>')
    yield "nested", tagged.split("<body>")[0] + "<body>" + "".join(body) + "</body></html>"


def check_languages(exe, book, strategy):
    # Untagged controls are standalone files to exclude any dc:language fallback.
    width = 360
    mixed = chapter(exe, book, strategy, "languages", width)
    _, tagged = inspect(mixed, source("languages"))
    require(tagged.get("nested"), "The mixed-language passage did not exercise hyphenation")
    positive = {key: tagged[key] for key in TAGS}
    for key, lang in TAGS.items():
        standalone = chapter(exe, book, strategy, key, width)
        _, root = inspect(standalone, control(key))
        require(positive[key] and positive[key] == root.get(key), f"Root language differs for {lang}")
    for name, html in variants():
        fixture = book.parent / "language-control.xhtml"
        fixture.write_text(html, encoding="utf-8")
        scene = render(exe, fixture, book.parent / "control", width, strategy)
        _, actual = inspect(scene, html)
        if name == "untagged":
            require(not actual, f"Untagged text got discretionary marks {actual}")
        elif name == "english":
            for key in TAGS:
                same = positive[key] == actual.get(key)
                require(same == (key == "english"), f"{key} did not distinguish its dictionary from en-US")
        else:
            expected = positive if name == "nested" else tagged
            require(expected == actual, f"Wrong cut offsets for {name}, {actual} vs {expected}")
    return {lang: positive[key] for key, lang in TAGS.items()}


def check_compound(scene, mapping, width):
    """Every internal line end in this word must be a real dictionary cut."""
    selected = scene["selection"]
    node, start = selected["start"]
    end = start + len(COMPOUND.encode())
    require(selected["text"] == COMPOUND and selected["end"] == [node, end] and
            mapping[node][1][start:end] == COMPOUND.encode(), "Compound source range changed")
    parts = ("Do", "nau", "dampf", "schiff", "fahrts", "ge", "sell", "schaft")
    legal = {len("".join(parts[:i])) for i in range(1, len(parts))}
    offsets = []
    for row in lines(scene):
        words = [c for c in row if c["node"] == node and c["end"] > start and c["begin"] < end]
        if not words:
            continue
        require(max(c["originX"] + g[3] + g[5] for c in row for run in c["runs"]
                    for g in run["glyphs"]) <= width - MARGIN + 1 / 64, "Wide word overflows")
        pos = words[-1]["end"]
        if pos < end:
            require(generated(row, mapping) and pos - start in legal,
                    f"Illegal or unmarked cut after {COMPOUND[:pos - start]}")
            offsets.append(pos - start)
    require(len(offsets) >= (2 if width <= 200 else 1), f"Missing internal cuts at {width}")
    return offsets


def check_hyphens(exe, book, strategy):
    results = {}
    for width in (144, 200, 320):
        scene = chapter(exe, book, strategy, "hyphens", width, "--highlight", COMPOUND)
        mapping, _ = inspect(scene, source("hyphens"))
        results[str(width)] = check_compound(scene, mapping, width)
    for query in ("photo" + SHY + "graph", "café and cafe\u0301"):
        scene = chapter(exe, book, strategy, "hyphens", 260, "--highlight", query)
        mapping, cuts = inspect(scene, source("hyphens"))
        require(cuts.get("manual"), "No discretionary break at a soft hyphen")
        selection = scene["selection"]
        node, start = selection["start"]
        wanted = query.encode()
        require(selection["text"] == query and selection["end"] == [node, start + len(wanted)] and
                mapping[node][1][start:start + len(wanted)] == wanted, "Accent or soft hyphen changed")
    # At 320 px the greedy and optimized plans can disagree on displaying
    # this hyphen. Both the plain search and the restored quote must still
    # select the same original bytes, including U+00AD.
    quote = str(book.parent / "unexpected.quote")
    save = ["--save-quote", quote] if strategy == "rich" else []
    direct = chapter(exe, book, strategy, "hyphens", 320, "--highlight", "unexpected", *save)
    mapping, _ = inspect(direct, source("hyphens"))
    text = "un" + SHY + "expected"
    node, offset = next((n, raw.index(text.encode())) for n, (key, raw) in mapping.items()
                        if key == "manual")
    wanted = {"text": text, "start": [node, offset], "end": [node, offset + len(text.encode())]}
    require(direct["selection"] == wanted and direct["highlights"], "Plain search lost the soft hyphen")
    loaded = chapter(exe, book, strategy, "hyphens", 480, "--load-quote", quote)
    require(loaded["selection"] == wanted and loaded["highlights"], "Restored soft hyphen changed")
    return results


def check_emergency(exe, directory, strategy):
    # One unbreakable syllable exceeds the 25 px measure. Flow can break
    # between graphemes only. The combining diaeresis stays with its base.
    path = directory / "emergency.xhtml"
    unit = "a\u0308"
    html = source("hyphens").split("<body>")[0] + (
        f'<body><p id="compound" lang="de-DE" xml:lang="de-DE">{unit * 8}</p></body></html>')
    path.write_text(html, encoding="utf-8")
    scene = render(exe, path, directory / "emergency-page", 73, strategy, "--cache-replay")
    _, cuts = inspect(scene, html)
    rows = list(lines(scene))
    require(len(rows) > 1 and not cuts, "Expected a break without a generated mark")
    for row in rows:
        text = "".join(c["text"] for c in row)
        require(text == unit * (len(text) // len(unit)), "Emergency break split a combining sequence")
        require(max(c["x"] + c["width"] for c in row) <= 73 - MARGIN, "Emergency break overflow")


def check(exe, directory, out):
    book = directory / NAME
    book.write_bytes(build())
    require(book.read_bytes() == build(), "EPUB differs across builds")
    evidence = {}
    for mode in STRATEGIES:
        check_quote(exe, book, mode)
        languages = check_languages(exe, book, mode)
        cuts = check_hyphens(exe, book, mode)
        if mode != "rich":
            check_emergency(exe, directory, mode)
        evidence[mode] = {"languageCuts360": languages, "compoundCuts": cuts}
        print(mode, evidence[mode])
    results = benchmark(exe, out or directory, STRATEGIES)
    for mode in STRATEGIES:
        total = results[mode]["aggregate"]
        print(mode, total)
        require(not total["overflowLines"] and not total["overlapGaps"], f"Overflow or overlap in {mode}")
    before, after = (results[mode]["aggregate"] for mode in ("greedy", "optimized"))
    require(after["stddevEm"] < before["stddevEm"] and after["p95Em"] <= before["p95Em"],
            "The optimizer did not reduce aggregate gap dispersion")
    require(after["consecutiveHyphens"] <= before["consecutiveHyphens"], "Longer hyphen streaks")
    require(after["hyphens"] <= before["hyphens"], "More discretionary marks in the English story")
    # A spacing statistic alone cannot see a line containing just the
    # prefix of a word. Compare the independent language samples as a
    # group, without imposing any particular break on a specific device.
    multilingual = multilingual_benchmark(exe, directory)
    baseline, refined = (multilingual[mode]["aggregate"] for mode in ("greedy", "optimized"))
    for metric in ("stddevEm", "p95Em", "maxEm", "hyphens", "isolatedNonFinalLines"):
        require(refined[metric] <= baseline[metric], f"Multilingual paragraph regression: {metric}")
    require(refined["runsAtLeast3"] < baseline["runsAtLeast3"] and
            refined["consecutiveHyphens"] < baseline["consecutiveHyphens"],
            "The multilingual optimizer did not reduce consecutive hyphenation")
    # Establish the natural space advance with the same font and size.
    path = directory / "space.xhtml"
    html = source("press").split("<body>")[0] + '<body><p id="space">A B</p></body></html>'
    path.write_text(html, encoding="utf-8")
    scene = render(exe, path, directory / "space-measure", 320, "optimized")
    space, = [item for item in scene["text"] if item["text"] == " "]
    natural = space["width"] / space["size"]
    require(after["minEm"] >= .8 * natural - 1e-5, "Optimized spacing contracted by over 20%")
    if out:
        for name, data in (("metrics", results), ("breaks", evidence), ("multilingual", multilingual)):
            (out / (name + ".json")).write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Retain English scenes, metrics and multilingual cuts")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        check(args.exe.resolve(), Path(tmp), args.out)
